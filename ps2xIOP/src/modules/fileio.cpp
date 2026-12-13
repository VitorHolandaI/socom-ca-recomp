#include "../iop_service.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps2x::iop::detail
{
    namespace
    {
        // Sid 0x80000001 speaks the retail iomanX/fileXio protocol the game's
        // own EE wrapper builds (see decisions/ps2recomp-fileio-rpc-abi):
        // a 0x418 send with a semaphore and a receive-buffer pointer ahead of
        // the path. The module writes the result into that receive buffer and
        // signals the semaphore; the reply-to-receive carries the status only.
        constexpr uint32_t kIomanXSid = 0x80000001u;

        // Command numbers trace-matched against the game's caller
        // (0-based, unlike ps2sdk's 1-based FILEXIO enum).
        constexpr uint32_t kOpen = 0u;
        constexpr uint32_t kClose = 1u;
        constexpr uint32_t kRead = 2u;
        constexpr uint32_t kLseek = 4u;
        // The version gate: the game's iomanX init calls rpc 0xFF and compares
        // the 4-byte reply against "3000"; any mismatch makes every later
        // fileio call fail with -0x10004 (see decisions/ps2recomp-fileio-rpc-abi).
        constexpr uint32_t kGetVersion = 0xFFu;
        constexpr std::array<char, 4> kVersion{'3', '0', '0', '0'};

        constexpr size_t kFieldSemId = 0x00u;
        constexpr size_t kFieldRecvBuf = 0x04u;
        constexpr size_t kFieldRecvLen = 0x08u;
        constexpr size_t kFieldArg1 = 0x0Cu; // open: flags; read: fd; close: 0
        constexpr size_t kFieldArg2 = 0x10u; // open: unused; read: buffer; close: fd
        constexpr size_t kFieldArg3 = 0x14u; // open: path; read: size
        constexpr size_t kFieldPath = 0x14u;
        constexpr size_t kPathMax = 0x400u;
        constexpr size_t kOpenPacketSize = 0x418u; // header + path + 4 extra

        constexpr size_t kReadChunk = 64u * 1024u;
        constexpr int32_t kSuccess = 0;
        constexpr int32_t kFailure = -1;

        constexpr size_t kReplyMax = kOpenPacketSize;

        uint32_t readU32(const uint8_t *buffer, size_t offset)
        {
            uint32_t value = 0u;
            std::memcpy(&value, buffer + offset, sizeof(value));
            return value;
        }

        std::string readName(const uint8_t *buffer, size_t offset)
        {
            const char *start = reinterpret_cast<const char *>(buffer + offset);
            size_t length = 0u;
            while (length < kPathMax && start[length] != '\0')
            {
                ++length;
            }
            return std::string(start, length);
        }

        struct HostFile
        {
            uint64_t handle = 0u;
            uint64_t offset = 0u;
            uint64_t size = 0u;
        };

        class FileioService final : public IopService
        {
        public:
            explicit FileioService(IopHost &host) : m_host(host) {}

            [[nodiscard]] std::string_view name() const override { return "fileio"; }
            [[nodiscard]] std::span<const uint32_t> sids() const override
            {
                static constexpr std::array<uint32_t, 1> all{kIomanXSid};
                return all;
            }

            void reset() override
            {
                m_files.clear();
                m_nextFd = 1;
            }

            [[nodiscard]] RpcResult handleRpc(const RpcRequest &request) override
            {
                RpcResult response{};
                response.handled = true;
                response.resultAddress = request.receive.address;

                // The version call arrives with no send payload and expects a
                // string payload in the receive buffer, not a status word.
                if (request.function == kGetVersion)
                {
                    if (request.receive.address != 0u)
                    {
                        (void)m_host.writeGuest(request.receive.address,
                                                kVersion.data(),
                                                kVersion.size());
                    }
                    m_host.log(LogLevel::Debug, "fileio: version '3000'");
                    return response;
                }

                std::array<uint8_t, kReplyMax> packet{};
                if (request.send.address == 0u || request.send.size == 0u ||
                    request.send.size > packet.size() ||
                    !m_host.readGuest(request.send.address, packet.data(), request.send.size))
                {
                    m_host.log(LogLevel::Debug,
                               "fileio: unreadable packet fn=" +
                                   std::to_string(request.function));
                    writeStatus(request, kFailure);
                    return response;
                }

                const uint32_t recvBuf = readU32(packet.data(), kFieldRecvBuf);
                if (std::getenv("PS2X_ZAR_TRACE") != nullptr)
                {
                    std::fprintf(stderr, "[fileiorpc] fn=%u send=%zu recvbuf=0x%08x\n",
                                 request.function,
                                 static_cast<size_t>(request.send.size), recvBuf);
                }
                int32_t status = kSuccess;
                switch (request.function)
                {
                case kOpen:
                    status = openFile(packet, recvBuf);
                    break;
                case kClose:
                    status = closeFile(packet);
                    break;
                case kRead:
                    status = readFile(packet, recvBuf);
                    break;
                case kLseek:
                    status = seekFile(packet, recvBuf);
                    break;
                default:
                    m_host.log(LogLevel::Debug,
                               "fileio: unsupported fn=" + std::to_string(request.function) +
                                   " send=0x" + std::to_string(request.send.size));
                    status = kSuccess;
                    break;
                }
                writeStatus(request, status);
                return response;
            }

        private:
            void writeStatus(const RpcRequest &request, int32_t status)
            {
                if (request.receive.address == 0u || request.receive.size < sizeof(int32_t))
                {
                    return;
                }
                (void)m_host.writeGuest(request.receive.address, &status, sizeof(status));
            }

            void writeRecvBuf(uint32_t recvBuf, const void *value, size_t size)
            {
                if (recvBuf != 0u)
                {
                    (void)m_host.writeGuest(recvBuf, value, size);
                }
            }

            int32_t openFile(const std::array<uint8_t, kReplyMax> &packet, uint32_t recvBuf)
            {
                const uint32_t openFlags = readU32(packet.data(), kFieldArg1);
                const std::string ps2Path = readName(packet.data(), kFieldPath);
                // O_NOWAIT (0x20) marks the open as asynchronous on a real
                // IOP. Probe: the ZAR open never reaches this module (see the
                // trace), so this path is not what makes its first attempt
                // report a pending fd. Kept behind PS2X_IOP_ASYNC_OPEN.
                static const bool asyncOpen =
                    std::getenv("PS2X_IOP_ASYNC_OPEN") != nullptr;
                if (asyncOpen && (openFlags & 0x20u) != 0u)
                {
                    std::string pendingKey = ps2Path;
                    std::transform(pendingKey.begin(), pendingKey.end(), pendingKey.begin(),
                                   [](unsigned char ch)
                                   { return static_cast<char>(std::tolower(ch)); });
                    auto &pending = m_pendingAsyncOpens;
                    auto attempt = pending.find(pendingKey);
                    if (attempt == pending.end())
                    {
                        pending.emplace(std::move(pendingKey), openFlags);
                        if (std::getenv("PS2X_TRACE_FS") != nullptr)
                        {
                            std::fprintf(stderr,
                                         "[fileio-open] pending path='%s' flags=0x%x\n",
                                         ps2Path.c_str(), openFlags);
                        }
                        return kFailure;
                    }
                    pending.erase(attempt);
                }
                const std::string hostPath = m_host.translateGuestPath(ps2Path);
                if (std::getenv("PS2X_TRACE_FS") != nullptr)
                {
                    std::fprintf(stderr, "[fileio-open] path='%s' flags=0x%x host='%s'\n",
                                 ps2Path.c_str(), openFlags, hostPath.c_str());
                }
                m_host.log(LogLevel::Debug,
                           "fileio: open '" + ps2Path + "' -> '" + hostPath + "'");
                if (hostPath.empty())
                {
                    return kFailure;
                }
                const uint64_t handle = m_host.openHostFile(hostPath);
                if (handle == 0u)
                {
                    m_host.log(LogLevel::Debug, "fileio: open failed for '" + hostPath + "'");
                    return kFailure;
                }
                HostFile file{};
                file.handle = handle;
                if (!m_host.hostFileSize(handle, file.size))
                {
                    file.size = 0u;
                }
                const int32_t fd = m_nextFd++;
                m_files[fd] = file;
                // Two readers: the caller takes the fd from its recvbuf pointer,
                // and the RPC reply word is compared against zero as "did it
                // work" (FUN_0018A328 at 0x18A508 reads it and returns -11 when
                // it is zero), so the fd is the reply value, not a status.
                writeRecvBuf(recvBuf, &fd, sizeof(fd));
                return fd;
            }

            int32_t closeFile(const std::array<uint8_t, kReplyMax> &packet)
            {
                const int32_t fd = static_cast<int32_t>(readU32(packet.data(), kFieldArg2));
                const auto entry = m_files.find(fd);
                if (entry == m_files.end())
                {
                    return kFailure;
                }
                m_host.closeHostFile(entry->second.handle);
                m_files.erase(entry);
                return kSuccess;
            }

            int32_t readFile(const std::array<uint8_t, kReplyMax> &packet, uint32_t recvBuf)
            {
                const int32_t fd = static_cast<int32_t>(readU32(packet.data(), kFieldArg1));
                const uint32_t guestBuffer = readU32(packet.data(), kFieldArg2);
                const int32_t size = static_cast<int32_t>(readU32(packet.data(), kFieldArg3));
                const auto entry = m_files.find(fd);
                if (entry == m_files.end() || guestBuffer == 0u || size <= 0)
                {
                    m_host.log(LogLevel::Debug,
                               "fileio: read refused fd=" + std::to_string(fd) +
                                   " buf=0x" + std::to_string(guestBuffer) +
                                   " size=" + std::to_string(size));
                    return kFailure;
                }
                HostFile &file = entry->second;
                // The byte count scales with the request: the caller (the
                // S3CORE extractor's member loop) asks for the whole member
                // (~2 MB) in one read and treats a short count as failure, so
                // kReadChunk stays only as the host-IO granularity, not a
                // reply cap.
                const size_t request = static_cast<size_t>(size);
                std::vector<uint8_t> buffer(request);
                size_t bytesRead = 0u;
                {
                    size_t served = 0u;
                    while (served < request)
                    {
                        const size_t slice =
                            std::min<size_t>(request - served, kReadChunk);
                        size_t got = 0u;
                        if (!m_host.readHostFile(file.handle,
                                                 file.offset + served,
                                                 buffer.data() + served,
                                                 slice,
                                                 got) ||
                            got == 0u)
                        {
                            break;
                        }
                        served += got;
                        if (got < slice)
                        {
                            break;
                        }
                    }
                    bytesRead = served;
                }
                if (bytesRead != 0u && !m_host.writeGuest(guestBuffer, buffer.data(), bytesRead))
                {
                    return kFailure;
                }
                file.offset += static_cast<uint64_t>(bytesRead);
                // The caller reads the byte count from recvbuf as well when it
                // is set; the RPC reply carrying the count is the WAIT sync.
                if (recvBuf != 0u)
                {
                    const int32_t count = static_cast<int32_t>(bytesRead);
                    writeRecvBuf(recvBuf, &count, sizeof(count));
                }
                if (std::getenv("PS2X_TRACE_FS") != nullptr)
                {
                    uint64_t head = 0u;
                    if (bytesRead >= 8u)
                        std::memcpy(&head, buffer.data(), sizeof(head));
                    std::fprintf(stderr,
                                 "[fileio-read] fd=%d off=%llu buf=0x%08x size=%d -> %d"
                                 " first=%016llx\n",
                                 fd, static_cast<unsigned long long>(file.offset),
                                 guestBuffer, size, static_cast<int32_t>(bytesRead),
                                 static_cast<unsigned long long>(head));
                }
                m_host.log(LogLevel::Debug,
                           "fileio: read fd=" + std::to_string(fd) +
                               " size=" + std::to_string(size) + " -> " +
                               std::to_string(bytesRead));
                return static_cast<int32_t>(bytesRead);
            }

            int32_t seekFile(const std::array<uint8_t, kReplyMax> &packet, uint32_t recvBuf)
            {
                const int32_t fd = static_cast<int32_t>(readU32(packet.data(), kFieldArg1));
                const int32_t offset = static_cast<int32_t>(readU32(packet.data(), kFieldArg2));
                const int32_t whence = static_cast<int32_t>(readU32(packet.data(), kFieldArg3));
                if (std::getenv("PS2X_ZAR_TRACE") != nullptr)
                {
                    std::fprintf(stderr,
                                 "[fileioseek] fd=%d offset=%d whence=%d recvbuf=0x%08x"
                                 " raw=[0x08]=0x%08x [0x0c]=0x%08x [0x10]=0x%08x"
                                 " [0x14]=0x%08x [0x18]=0x%08x [0x1c]=0x%08x\n",
                                 fd, offset, whence, recvBuf,
                                 readU32(packet.data(), 0x08u),
                                 readU32(packet.data(), 0x0cu),
                                 readU32(packet.data(), 0x10u),
                                 readU32(packet.data(), 0x14u),
                                 readU32(packet.data(), 0x18u),
                                 readU32(packet.data(), 0x1cu));
                }
                const auto entry = m_files.find(fd);
                if (entry == m_files.end())
                {
                    return kFailure;
                }
                HostFile &file = entry->second;
                int64_t base = 0;
                switch (whence)
                {
                case 1:
                    base = static_cast<int64_t>(file.offset);
                    break;
                case 2:
                    base = static_cast<int64_t>(file.size);
                    break;
                default:
                    break;
                }
                const int64_t target = base + offset;
                if (target < 0)
                {
                    return kFailure;
                }
                file.offset = static_cast<uint64_t>(target);
                const int32_t position = static_cast<int32_t>(file.offset);
                if (recvBuf != 0u)
                {
                    writeRecvBuf(recvBuf, &position, sizeof(position));
                }
                // iomanX lseek's reply is the resulting offset, like read's is
                // the byte count; a bare success code reads as "position 0".
                return position;
            }

            IopHost &m_host;
            std::unordered_map<int32_t, HostFile> m_files;
            // O_NOWAIT opens seen once: the retry completes them.
            std::unordered_map<std::string, uint32_t> m_pendingAsyncOpens;
            int32_t m_nextFd = 1;
        };
    } // namespace

    std::unique_ptr<IopService> createFileioService(IopHost &host)
    {
        return std::make_unique<FileioService>(host);
    }
} // namespace ps2x::iop::detail
