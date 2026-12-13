#include "../iop_service.h"
#include "../rpc_reply.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ps2x::iop::detail
{
    namespace
    {
        // rom0:CDVDFSV's four EE servers (the retail SDK 3.0-era layout). The
        // game calls CdInit and the S-command server during boot; libcdvd's
        // EE side is the reference: ee/rpc/cdvd/src/{libcdvd,scmd}.c.
        constexpr uint32_t kCdInitSid = 0x80000592u;      // CdInit RPC
        constexpr uint32_t kCdSCmdSid = 0x80000593u;      // CdSCmd RPC
        constexpr uint32_t kCdNCmdSid = 0x80000595u;      // CdNCmd RPC
        constexpr uint32_t kCdSearchFileSid = 0x80000597u; // CdSearchFile RPC
        constexpr uint32_t kCdDiskReadySid = 0x8000059Au;  // CdDiskReady RPC

        // CD_NCMD_CMDS from ee/rpc/cdvd/src/ncmd.c.
        constexpr uint32_t kNCmdRead = 0x01u;
        constexpr uint32_t kNCmdCddaRead = 0x02u;
        constexpr uint32_t kNCmdDvdRead = 0x03u;
        constexpr uint32_t kNCmdGetToc = 0x04u;
        constexpr uint32_t kNCmdSeek = 0x05u;
        constexpr uint32_t kNCmdStandby = 0x06u;
        constexpr uint32_t kNCmdStop = 0x07u;
        constexpr uint32_t kNCmdPause = 0x08u;
        constexpr uint32_t kNCmdStream = 0x09u;
        constexpr uint32_t kNCmdCddaStream = 0x0Au;
        constexpr uint32_t kNCmdReadIopMem = 0x0Du;
        constexpr uint32_t kNCmdDiskReady = 0x0Eu;
        constexpr uint32_t kNCmdReadChain = 0x0Fu;
        constexpr uint32_t kNCmdReadDiskId = 0x11u;
        constexpr uint32_t kNCmdDiskType = 0x17u;

        constexpr size_t kSectorSize = 2048u;

        // CD_SCMD_CMDS from ee/rpc/cdvd/src/scmd.c.
        constexpr uint32_t kSCmdReadClock = 0x01u;
        constexpr uint32_t kSCmdGetDiskType = 0x03u;
        constexpr uint32_t kSCmdGetError = 0x04u;
        constexpr uint32_t kSCmdTrayReq = 0x05u;
        constexpr uint32_t kSCmdStatus = 0x0Cu;
        constexpr uint32_t kSCmdBreak = 0x15u;
        constexpr uint32_t kSCmdMmode = 0x1Au;
        constexpr uint32_t kSCmdSetThreadPri = 0x22u;

        // SCECdvdMediaType / SCECdvdDriveState / SCECdvdErrorCode from
        // libcdvd-common.h.
        constexpr uint32_t kMediaTypePs2Dvd = 0x14u;
        constexpr uint32_t kErrorNone = 0x00u;
        constexpr uint32_t kDriveStateSpin = 0x02u;
        constexpr uint32_t kDiskReadyComplete = 0x02u; // SCECdComplete

        constexpr size_t kSendMax = 0x420u;

        // SDK 3.0-era server versions: init >= 0x200 unlocks the extra struct
        // fields the EE-side libcdvd reads (see CdInitPkt in libcdvd.c).
        constexpr uint32_t kCdvdfsvVersion = 0x300u;
        constexpr uint32_t kCdvdmanVersion = 0x300u;

        // Boot clock in BCD, formatted as sceCdCLOCK: stat/sec/min/hour/pad/
        // day/month/year (year = years since 2000). 2026-10-31, stat=0 clean.
        // Response bytes land at recv+4 (see sceCdReadClock in scmd.c).
        constexpr std::array<uint8_t, 8> kClockBcd{0x00u, 0x00u, 0x00u, 0x00u,
                                                   0x00u, 0x31u, 0x10u, 0x26u};

        uint32_t readU32(const uint8_t *buffer, size_t offset)
        {
            uint32_t value = 0u;
            std::memcpy(&value, buffer + offset, sizeof(value));
            return value;
        }

        class CdvdFsvService final : public IopService
        {
        public:
            explicit CdvdFsvService(IopHost &host) : m_host(host) {}

            [[nodiscard]] std::string_view name() const override { return "cdvdfsv"; }
            [[nodiscard]] std::span<const uint32_t> sids() const override
            {
                static constexpr std::array<uint32_t, 5> all{
                    kCdInitSid, kCdSCmdSid, kCdNCmdSid, kCdSearchFileSid, kCdDiskReadySid};
                return all;
            }

            void reset() override
            {
                m_streamLsn = 0u;
                m_streamBufMax = 0u;
                m_streamActive = false;
                m_streamLogCount = 0u;
            }

            [[nodiscard]] RpcResult handleRpc(const RpcRequest &request) override
            {
                RpcResult response{};
                response.handled = true;
                response.resultAddress = request.receive.address;

                std::array<uint8_t, kSendMax> packet{};
                if (request.send.address != 0u && request.send.size != 0u &&
                    request.send.size <= packet.size())
                {
                    (void)m_host.readGuest(request.send.address, packet.data(), request.send.size);
                }

                switch (request.sid)
                {
                case kCdInitSid:
                    writeRpcWords(m_host, request.receive, cdInit(packet));
                    return response;
                case kCdSCmdSid:
                    writeRpcWords(m_host, request.receive, sCommand(request.function, packet));
                    return response;
                case kCdNCmdSid:
                {
                    if (std::getenv("PS2X_ZAR_TRACE") != nullptr)
                    {
                        std::array<uint32_t, 4> dbg{};
                        std::memcpy(dbg.data(), packet.data(), 16u);
                        std::fprintf(stderr,
                                     "[cdvncmd] fn=0x%x lsn=%u sectors=%u buf=0x%08x"
                                     " recv=0x%08x/%u\n",
                                     request.function, dbg[0], dbg[1], dbg[2],
                                     request.receive.address,
                                     static_cast<uint32_t>(request.receive.size));
                    }
                    writeRpcWords(m_host, request.receive, nCommand(request.function, packet));
                    return response;
                }
                case kCdSearchFileSid:
                {
                    if (std::getenv("PS2X_ZAR_TRACE") != nullptr)
                    {
                        std::array<uint8_t, kSendMax> dbg{};
                        size_t dbgLen = request.send.size < dbg.size()
                                            ? request.send.size
                                            : dbg.size();
                        if (request.send.address != 0u && dbgLen != 0u)
                            (void)m_host.readGuest(request.send.address, dbg.data(), dbgLen);
                        std::fprintf(stderr,
                                     "[cdvsearch] fn=0x%x send=0x%08x/%zu recv=0x%08x\n",
                                     request.function, request.send.address,
                                     static_cast<size_t>(request.send.size),
                                     request.receive.address);
                    }
                    // libcdvd sends the path in the send buffer and takes the
                    // filled sceCdlFILE (32 bytes) back through it; the reply
                    // word (1 = found) lands in the receive buffer as usual.
                    const uint32_t found = searchFile(request, packet);
                    const std::array<uint32_t, 4> reply{found, 0u, 0u, 0u};
                    writeRpcWords(m_host, request.receive, reply);
                    return response;
                }
                case kCdDiskReadySid:
                    (void)m_host.writeGuest(request.receive.address,
                                            &kDiskReadyComplete,
                                            sizeof(kDiskReadyComplete));
                    return response;
                default:
                    break;
                }
                return response;
            }

        private:
            static constexpr uint32_t kSuccess = 1u;

            void writeBytes(const GuestBuffer &receive, const void *data, size_t size) const
            {
                if (receive.address != 0u && receive.size >= size)
                {
                    (void)m_host.writeGuest(receive.address, data, size);
                }
            }

            bool readIsoSectors(uint32_t lsn, std::vector<uint8_t> &bytes)
            {                if (m_isoHandle == 0u)
                {
                    const std::string imagePath = m_host.hostPath(HostPathKind::CdImage);
                    if (imagePath.empty())
                        return false;
                    m_isoHandle = m_host.openHostFile(imagePath);
                }
                if (m_isoHandle == 0u)
                    return false;
                size_t bytesRead = 0u;
                return m_host.readHostFile(m_isoHandle,
                                           static_cast<uint64_t>(lsn) * kSectorSize,
                                           bytes.data(),
                                           bytes.size(),
                                           bytesRead) &&
                       bytesRead == bytes.size();
            }

            // sceCdSearchFile: the engine resolves every disc path through it
            // (the sound bank store was the first one that mattered). Records
            // are ISO9660, so names are upper case and carry a `;1` suffix.
            struct IsoFileEntry
            {
                uint32_t lsn = 0u;
                uint32_t size = 0u;
                std::array<char, 16> name{};
                std::array<uint8_t, 8> date{};
            };

            static std::vector<std::string> splitGuestPath(const std::string &guestPath)
            {
                std::string path = guestPath;
                const size_t colon = path.find(':');
                if (colon != std::string::npos)
                {
                    path.erase(0u, colon + 1u);
                }
                std::vector<std::string> parts;
                std::string current;
                for (const char character : path)
                {
                    if (character == '\\' || character == '/')
                    {
                        if (!current.empty())
                        {
                            parts.push_back(current);
                            current.clear();
                        }
                        continue;
                    }
                    current.push_back(character);
                }
                if (!current.empty())
                {
                    parts.push_back(current);
                }
                return parts;
            }

            static std::string isoBaseName(std::string_view name)
            {
                std::string result(name);
                const size_t version = result.find(';');
                if (version != std::string::npos)
                {
                    result.erase(version);
                }
                while (!result.empty() && result.back() == '.')
                {
                    result.pop_back();
                }
                return result;
            }

            static bool sameIsoName(std::string_view lhs, std::string_view rhs)
            {
                // PS2X_CD_CASE_SENSITIVE: ISO9660 names are case-sensitive.
                // Tested against the ZAR reopen crash: with exact matching the
                // open still succeeds, so case folding is not what triggers the
                // release. Kept as a probe, default off.
                static const bool exact = std::getenv("PS2X_CD_CASE_SENSITIVE") != nullptr;
                if (exact)
                    return lhs == rhs;
                if (lhs.size() != rhs.size())
                {
                    return false;
                }
                for (size_t index = 0; index < lhs.size(); ++index)
                {
                    const auto left = static_cast<unsigned char>(lhs[index]);
                    const auto right = static_cast<unsigned char>(rhs[index]);
                    if (std::toupper(left) != std::toupper(right))
                    {
                        return false;
                    }
                }
                return true;
            }

            bool readIsoDirectory(uint32_t lsn, uint32_t size, std::vector<uint8_t> &directory)
            {
                if (size == 0u || size > (1u << 20u))
                {
                    return false;
                }
                const uint32_t sectors = (size + kSectorSize - 1u) / kSectorSize;
                std::vector<uint8_t> raw(static_cast<size_t>(sectors) * kSectorSize, 0u);
                if (!readIsoSectors(lsn, raw))
                {
                    return false;
                }
                directory.assign(raw.begin(), raw.begin() + size);
                return true;
            }

            static bool findIsoChild(const std::vector<uint8_t> &directory,
                                     std::string_view wanted,
                                     IsoFileEntry &entry)
            {
                size_t offset = 0u;
                while (offset + 33u <= directory.size())
                {
                    const uint8_t recordLength = directory[offset];
                    if (recordLength == 0u)
                    {
                        // Records never straddle a sector boundary.
                        offset = ((offset / kSectorSize) + 1u) * kSectorSize;
                        continue;
                    }
                    if (recordLength < 33u || offset + recordLength > directory.size())
                    {
                        break;
                    }
                    const uint8_t nameLength = directory[offset + 32u];
                    if (33u + nameLength <= recordLength && nameLength > 0u)
                    {
                        const std::string name(
                            reinterpret_cast<const char *>(&directory[offset + 33u]), nameLength);
                        const bool selfOrParent =
                            nameLength == 1u && (name[0] == '\0' || name[0] == '\1');
                        if (!selfOrParent && sameIsoName(isoBaseName(name), wanted))
                        {
                            entry.lsn = readU32(directory.data(), offset + 2u);
                            entry.size = readU32(directory.data(), offset + 10u);
                            std::memcpy(entry.date.data(), &directory[offset + 18u], 7u);
                            const std::string base = isoBaseName(name);
                            std::fill(entry.name.begin(), entry.name.end(), '\0');
                            for (size_t index = 0; index < base.size() && index < 15u; ++index)
                            {
                                entry.name[index] = static_cast<char>(
                                    std::toupper(static_cast<unsigned char>(base[index])));
                            }
                            return true;
                        }
                    }
                    offset += recordLength;
                }
                return false;
            }

            bool lookupIsoPath(const std::string &guestPath, IsoFileEntry &entry)
            {
                const std::vector<std::string> parts = splitGuestPath(guestPath);
                if (parts.empty())
                {
                    return false;
                }
                std::vector<uint8_t> pvd(kSectorSize, 0u);
                if (!readIsoSectors(16u, pvd))
                {
                    return false;
                }
                // Primary Volume Descriptor: the root directory record starts at
                // 156 and carries its LSN/size as both endian copies.
                uint32_t directoryLsn = readU32(pvd.data(), 158u);
                uint32_t directorySize = readU32(pvd.data(), 166u);
                std::vector<uint8_t> directory;
                for (const std::string &part : parts)
                {
                    if (!readIsoDirectory(directoryLsn, directorySize, directory))
                    {
                        return false;
                    }
                    if (!findIsoChild(directory, part, entry))
                    {
                        m_host.log(LogLevel::Debug,
                                   "cdvdfsv: SEARCH_FILE miss '" + guestPath + "' at '" + part + "'");
                        return false;
                    }
                    directoryLsn = entry.lsn;
                    directorySize = entry.size;
                }
                return true;
            }

            uint32_t searchFile(const RpcRequest &request, const std::array<uint8_t, kSendMax> &packet)
            {
                std::string guestPath;
                for (const uint8_t rawByte : packet)
                {
                    if (rawByte == 0u || rawByte < 0x20u || rawByte > 0x7Eu)
                    {
                        break;
                    }
                    guestPath.push_back(static_cast<char>(rawByte));
                }
                if (guestPath.empty())
                {
                    m_host.log(LogLevel::Error, "cdvdfsv: SEARCH_FILE without a path");
                    return 0u;
                }

                IsoFileEntry entry;
                if (!lookupIsoPath(guestPath, entry))
                {
                    return 0u;
                }

                std::array<uint8_t, 32> file{};
                std::memcpy(file.data(), &entry.lsn, 4u);
                std::memcpy(file.data() + 4u, &entry.size, 4u);
                std::memcpy(file.data() + 8u, entry.name.data(), entry.name.size());
                std::memcpy(file.data() + 24u, entry.date.data(), entry.date.size());
                if (request.send.address != 0u && request.send.size >= file.size())
                {
                    (void)m_host.writeGuest(request.send.address, file.data(), file.size());
                }
                m_host.log(LogLevel::Debug,
                           "cdvdfsv: SEARCH_FILE '" + guestPath + "' lsn=" +
                               std::to_string(entry.lsn) + " size=" + std::to_string(entry.size));
                return kSuccess;
            }

            // RpcCdvd_t {lsn, sectors, buf, mode, eeaddr1, eeaddr2} (ps2sdk
            // ncmd.c): copy the sector range straight into the buffer the
            // packet names. Synchronous is fine: the EE polls DISKREADY after.
            uint32_t readIntoGuest(const std::array<uint8_t, kSendMax> &packet, bool toIopMemory)
            {
                const uint32_t lsn = readU32(packet.data(), 0x00u);
                const uint32_t sectors = readU32(packet.data(), 0x04u);
                const uint32_t bufferAddress = readU32(packet.data(), 0x08u);
                if (sectors == 0u || bufferAddress == 0u)
                    return kSuccess;

                const size_t byteCount = static_cast<size_t>(sectors) * kSectorSize;
                if (byteCount > (1u << 24u))
                {
                    m_host.log(LogLevel::Error,
                               "cdvdfsv: NCMD READ sectors=" + std::to_string(sectors) + " too big");
                    return 0u;
                }
                std::vector<uint8_t> bytes(byteCount, 0u);
                if (!readIsoSectors(lsn, bytes))
                {
                    m_host.log(LogLevel::Error,
                               "cdvdfsv: NCMD READ failed lsn=" + std::to_string(lsn) +
                                   " sectors=" + std::to_string(sectors));
                    return 0u;
                }
                const bool written = toIopMemory
                                         ? m_host.writeIopMemory(bufferAddress, bytes.data(), byteCount)
                                         : m_host.writeGuest(bufferAddress, bytes.data(), byteCount);
                if (!written)
                {
                    m_host.log(LogLevel::Error,
                               "cdvdfsv: NCMD READ write failed buf=0x" + std::to_string(bufferAddress));
                    return 0u;
                }
                if (++m_readLogCount <= 16u || m_readLogCount % 128u == 0u)
                {
                    m_host.log(LogLevel::Debug,
                               "cdvdfsv: NCMD READ lsn=" + std::to_string(lsn) +
                                   " sectors=" + std::to_string(sectors) +
                                   " buf=0x" + std::to_string(bufferAddress) +
                                   (toIopMemory ? " iop" : " ee"));
                }
                return kSuccess;
            }

            uint32_t handleStream(const std::array<uint8_t, kSendMax> &packet)
            {
                const uint32_t word0 = readU32(packet.data(), 0x00u);
                const uint32_t word1 = readU32(packet.data(), 0x04u);
                const uint32_t word2 = readU32(packet.data(), 0x08u);
                const uint32_t cmd = readU32(packet.data(), 0x0Cu);

                switch (cmd)
                {
                case 1u: // sceCdStStart(lbn)
                    m_streamLsn = word0;
                    m_streamActive = true;
                    m_host.log(LogLevel::Debug,
                               "cdvdfsv: ST_START lsn=" + std::to_string(m_streamLsn));
                    return kSuccess;
                case 2u: // sceCdStRead(0, sectors, eeBuf)
                {
                    const uint32_t sectors = word1;
                    const uint32_t eeBuf = word2;
                    if (sectors == 0u || eeBuf == 0u)
                    {
                        return 0u;
                    }
                    const uint32_t sectorsToRead = std::min<uint32_t>(sectors, 0xFFFFu);
                    const size_t byteCount = static_cast<size_t>(sectorsToRead) * kSectorSize;
                    if (byteCount > (1u << 24u))
                    {
                        m_host.log(LogLevel::Error,
                                   "cdvdfsv: ST_READ sectors=" + std::to_string(sectors) + " too big");
                        return (0x30u << 16u);
                    }
                    std::vector<uint8_t> bytes(byteCount, 0u);
                    if (!readIsoSectors(m_streamLsn, bytes))
                    {
                        m_host.log(LogLevel::Error,
                                   "cdvdfsv: ST_READ failed lsn=" + std::to_string(m_streamLsn) +
                                       " sectors=" + std::to_string(sectorsToRead));
                        return (0x30u << 16u);
                    }
                    if (!m_host.writeGuest(eeBuf, bytes.data(), byteCount))
                    {
                        m_host.log(LogLevel::Error,
                                   "cdvdfsv: ST_READ write failed buf=0x" + std::to_string(eeBuf));
                        return (0x30u << 16u);
                    }
                    if (++m_streamLogCount <= 12u || m_streamLogCount % 128u == 0u)
                    {
                        m_host.log(LogLevel::Debug,
                                   "cdvdfsv: ST_READ lsn=" + std::to_string(m_streamLsn) +
                                       " sectors=" + std::to_string(sectorsToRead) +
                                       " buf=0x" + std::to_string(eeBuf));
                    }
                    m_streamLsn += sectorsToRead;
                    return sectorsToRead & 0xFFFFu;
                }
                case 3u: // sceCdStStop()
                    m_streamActive = false;
                    m_host.log(LogLevel::Debug, "cdvdfsv: ST_STOP");
                    return kSuccess;
                case 4u: // sceCdStSeek(lbn)
                case 9u: // sceCdStSeekF(lbn)
                    m_streamLsn = word0;
                    m_host.log(LogLevel::Debug,
                               "cdvdfsv: ST_SEEK lsn=" + std::to_string(m_streamLsn));
                    return kSuccess;
                case 5u: // sceCdStInit(bufmax, bankmax, iop_buf)
                    m_streamBufMax = word0;
                    m_host.log(LogLevel::Debug,
                               "cdvdfsv: ST_INIT bufmax=" + std::to_string(m_streamBufMax));
                    return kSuccess;
                case 6u: // sceCdStStat()
                    return m_streamActive ? (m_streamBufMax != 0u ? m_streamBufMax : 16u) : 0u;
                case 7u: // sceCdStPause()
                case 8u: // sceCdStResume()
                    return kSuccess;
                default:
                    m_host.log(LogLevel::Info,
                               "cdvdfsv: NCMD STREAM unsupported cmd=" + std::to_string(cmd));
                    return 0u;
                }
            }

            // N-command replies (cbrpc_rpc5_cdvdncmds): word0 = status/result.
            [[nodiscard]] std::array<uint32_t, 4> nCommand(uint32_t function,
                                                           const std::array<uint8_t, kSendMax> &packet)
            {
                switch (function)
                {
                case kNCmdRead:
                case kNCmdCddaRead:
                case kNCmdDvdRead:
                    return {readIntoGuest(packet, false), 0u, 0u, 0u};
                case kNCmdReadIopMem:
                    return {readIntoGuest(packet, true), 0u, 0u, 0u};
                case kNCmdDiskReady:
                    return {kDiskReadyComplete, 0u, 0u, 0u};
                case kNCmdDiskType:
                    return {kMediaTypePs2Dvd, 0u, 0u, 0u};
                case kNCmdStream:
                    return {handleStream(packet), 0u, 0u, 0u};
                case kNCmdSeek:
                case kNCmdStandby:
                case kNCmdStop:
                case kNCmdPause:
                    return {kSuccess, 0u, 0u, 0u};
                default:
                    // Stream/chain/TOC answers stay visible until the game asks.
                    m_host.log(LogLevel::Info,
                               "cdvdfsv: NCMD unsupported fn=" + std::to_string(function) +
                                   " reply=0");
                    return {0u, 0u, 0u, 0u};
                }
            }            // CdInitPkt { result, cdvdfsv version, cdvdman version, verbose }.
            [[nodiscard]] std::array<uint32_t, 4> cdInit(const std::array<uint8_t, kSendMax> &packet)
            {
                const uint32_t mode = readU32(packet.data(), 0x00u);
                m_host.log(LogLevel::Debug,
                           "cdvdfsv: CD_INIT mode=" + std::to_string(mode));
                return {kSuccess, kCdvdfsvVersion, kCdvdmanVersion, 0u};
            }

            // S-command replies: word0 = status/result, optional payload after.
            [[nodiscard]] std::array<uint32_t, 4> sCommand(uint32_t function,
                                                           const std::array<uint8_t, kSendMax> &packet)
            {
                switch (function)
                {
                case kSCmdReadClock:
                {
                    // recv[0]=status word, recv[4..11] = the 8 clock bytes: pack
                    // them as two little-endian words at reply words 1 and 2.
                    m_host.log(LogLevel::Debug, "cdvdfsv: READ_CLOCK");
                    return {kSuccess,
                            static_cast<uint32_t>(kClockBcd[0]) | (static_cast<uint32_t>(kClockBcd[1]) << 8u) |
                                (static_cast<uint32_t>(kClockBcd[2]) << 16u) |
                                (static_cast<uint32_t>(kClockBcd[3]) << 24u),
                            static_cast<uint32_t>(kClockBcd[4]) | (static_cast<uint32_t>(kClockBcd[5]) << 8u) |
                                (static_cast<uint32_t>(kClockBcd[6]) << 16u) |
                                (static_cast<uint32_t>(kClockBcd[7]) << 24u),
                            0u};
                }
                case kSCmdGetDiskType:
                    m_host.log(LogLevel::Debug, "cdvdfsv: GET_DISK_TYPE -> PS2DVD");
                    return {kMediaTypePs2Dvd, 0u, 0u, 0u};
                case kSCmdGetError:
                    m_host.log(LogLevel::Debug, "cdvdfsv: GET_ERROR -> none");
                    return {kErrorNone, 0u, 0u, 0u};
                case kSCmdTrayReq:
                    // {result, tray state}; 3 = tray closed check unchanged.
                    m_host.log(LogLevel::Debug, "cdvdfsv: TRAY_REQ");
                    return {kSuccess, 0x03u, 0u, 0u};
                case kSCmdStatus:
                    m_host.log(LogLevel::Debug, "cdvdfsv: STATUS -> spinning");
                    return {kDriveStateSpin, 0u, 0u, 0u};
                case kSCmdBreak:
                    m_host.log(LogLevel::Debug, "cdvdfsv: BREAK");
                    return {kSuccess, 0u, 0u, 0u};
                case kSCmdMmode:
                case kSCmdSetThreadPri:
                    m_host.log(LogLevel::Debug,
                               "cdvdfsv: SCMD fn=" + std::to_string(function));
                    return {kSuccess, 0u, 0u, 0u};
                default:
                    m_host.log(LogLevel::Debug,
                               "cdvdfsv: unsupported SCMD fn=" + std::to_string(function) +
                                   " send=0x" + std::to_string(static_cast<size_t>(packet.size())));
                    return {0u, 0u, 0u, 0u};
                }
            }

            IopHost &m_host;
            uint64_t m_isoHandle = 0u;
            uint64_t m_readLogCount = 0u;
            uint32_t m_streamLsn = 0u;
            uint32_t m_streamBufMax = 0u;
            bool m_streamActive = false;
            uint32_t m_streamLogCount = 0u;
        };
    } // namespace

    std::unique_ptr<IopService> createCdvdFsvService(IopHost &host)
    {
        return std::make_unique<CdvdFsvService>(host);
    }
} // namespace ps2x::iop::detail
