#include "../iop_service.h"
#include "../rpc_reply.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

namespace ps2x::iop::detail
{
    namespace
    {
        // Sid 0x80000006 is the IOP LOADFILE service (module loader), not
        // fileio. Retail games load their IRX modules straight through it:
        // ee/kernel in the game ELF speaks this RPC itself, so no LoadModule
        // syscall trace appears. Command numbers and layouts from
        // common/include/loadfile-common.h (LF_F_*).
        constexpr uint32_t kLoadfileSid = 0x80000006u;

        constexpr uint32_t kModLoad = 0u;       // LF_F_MOD_LOAD
        constexpr uint32_t kModBufLoad = 6u;    // LF_F_MOD_BUF_LOAD
        constexpr uint32_t kModStop = 7u;       // LF_F_MOD_STOP
        constexpr uint32_t kModUnload = 8u;     // LF_F_MOD_UNLOAD
        constexpr uint32_t kSearchByName = 9u;  // LF_F_SEARCH_MOD_BY_NAME
        constexpr uint32_t kGetVersion = 0xFFu; // LF_F_GET_VERSION

        // _lf_module_load_arg: result/arg_len @[0], modres @[4],
        // path[252] @ 0x08, args[252] @ 0x104. The version query expects the
        // SDK 3.0-era string; the game compares it before proceeding.
        constexpr size_t kFieldArgLen = 0x00u;
        constexpr size_t kFieldModRes = 0x04u;
        constexpr size_t kFieldId = 0x00u;
        constexpr size_t kFieldPath = 0x08u;
        constexpr size_t kFieldArgs = 0x104u;
        constexpr size_t kPathMax = 252u;
        constexpr size_t kArgsMax = 252u;
        constexpr size_t kSendMax = 0x208u;

        // IOPRP300-era loadfile; the game's gate compares against "3000".
        constexpr std::array<char, 4> kVersionString{'3', '0', '0', '0'};

        uint32_t readU32(const uint8_t *buffer, size_t offset)
        {
            uint32_t value = 0u;
            std::memcpy(&value, buffer + offset, sizeof(value));
            return value;
        }

        std::string readString(const uint8_t *buffer, size_t offset)
        {
            const char *start = reinterpret_cast<const char *>(buffer + offset);
            size_t length = 0u;
            while (length < kPathMax && start[length] != '\0')
            {
                ++length;
            }
            return std::string(start, length);
        }

        class LoadfileService final : public IopService
        {
        public:
            explicit LoadfileService(IopHost &host) : m_host(host) {}

            [[nodiscard]] std::string_view name() const override { return "loadfile"; }
            [[nodiscard]] std::span<const uint32_t> sids() const override
            {
                static constexpr std::array<uint32_t, 1> all{kLoadfileSid};
                return all;
            }

            void reset() override {}

            [[nodiscard]] RpcResult handleRpc(const RpcRequest &request) override
            {
                RpcResult response{};
                response.handled = true;
                response.resultAddress = request.receive.address;

                if (request.function == kGetVersion)
                {
                    (void)m_host.writeGuest(request.receive.address,
                                            kVersionString.data(),
                                            kVersionString.size());
                    return response;
                }

                std::array<uint8_t, kSendMax> packet{};
                if (request.send.address == 0u || request.send.size == 0u ||
                    request.send.size > packet.size() ||
                    !m_host.readGuest(request.send.address, packet.data(), request.send.size))
                {
                    writeReply(m_host, request.receive, kFailedReply);
                    return response;
                }

                writeReply(m_host, request.receive, respondToFunction(request.function, packet));
                return response;
            }

        private:
            struct Reply
            {
                uint32_t result = 0u;  // module id / result code, >=0 ok
                uint32_t modRes = 0u;  // the module's _start result
            };

            static constexpr Reply kFailedReply{0xFFFFFFFFu, 0xFFFFFFFFu};

            static void writeReply(IopHost &host, const GuestBuffer &receive, const Reply &reply)
            {
                const uint32_t words[2] = {reply.result, reply.modRes};
                writeRpcWords(host, receive, words);
            }

            [[nodiscard]] Reply respondToFunction(uint32_t command,
                                                  const std::array<uint8_t, kSendMax> &packet)
            {
                switch (command)
                {
                case kModLoad:
                    return loadModule(packet);
                case kModBufLoad:
                    return loadModuleBuffer(packet);
                case kModStop:
                    return stopModule(packet);
                case kModUnload:
                    return unloadModule(packet);
                case kSearchByName:
                    return searchModule(packet);
                default:
                    m_host.log(LogLevel::Debug,
                               "loadfile: unsupported function " + std::to_string(command) +
                                   " send=0x" + std::to_string(packet.size()));
                    return Reply{};
                }
            }

            [[nodiscard]] Reply loadModule(const std::array<uint8_t, kSendMax> &packet)
            {
                const uint32_t argumentSize = readU32(packet.data(), kFieldArgLen);
                const std::string path = readString(packet.data(), kFieldPath);
                const char *args =
                    argumentSize != 0u ? reinterpret_cast<const char *>(packet.data() + kFieldArgs) : nullptr;
                const ModuleLoadResult loaded =
                    m_host.loadModuleByPath(path, args, std::min<uint32_t>(argumentSize, kArgsMax));
                m_host.log(LogLevel::Debug,
                           "loadfile: MOD_LOAD '" + path + "' -> id=" + std::to_string(loaded.moduleId));
                // Reply: result @0 (module id, >=0 ok), modres @4.
                return Reply{static_cast<uint32_t>(loaded.moduleId),
                             static_cast<uint32_t>(loaded.startResult)};
            }

            [[nodiscard]] Reply loadModuleBuffer(const std::array<uint8_t, kSendMax> &packet)
            {
                const uint32_t bufferAddress = readU32(packet.data(), kFieldArgLen);
                const uint32_t argumentSize = readU32(packet.data(), kFieldModRes);
                const char *args =
                    argumentSize != 0u ? reinterpret_cast<const char *>(packet.data() + kFieldArgs) : nullptr;
                const ModuleLoadResult loaded = m_host.loadIopModuleBuffer(
                    bufferAddress, args, std::min<uint32_t>(argumentSize, kArgsMax));
                m_host.log(LogLevel::Debug,
                           "loadfile: MOD_BUF_LOAD 0x" + std::to_string(bufferAddress) +
                               " -> id=" + std::to_string(loaded.moduleId));
                return Reply{static_cast<uint32_t>(loaded.moduleId),
                             static_cast<uint32_t>(loaded.startResult)};
            }

            [[nodiscard]] Reply stopModule(const std::array<uint8_t, kSendMax> &packet)
            {
                const int32_t moduleId = static_cast<int32_t>(readU32(packet.data(), kFieldId));
                const int32_t result = m_host.stopIopModule(moduleId);
                m_host.log(LogLevel::Debug,
                           "loadfile: MOD_STOP id=" + std::to_string(moduleId) +
                               " -> " + std::to_string(result));
                return Reply{static_cast<uint32_t>(result), 0u};
            }

            // MOD_UNLOAD has no host equivalent yet; the game only sends it
            // during teardown, so acknowledging is the visible behaviour.
            [[nodiscard]] Reply unloadModule(const std::array<uint8_t, kSendMax> &packet)
            {
                const int32_t moduleId = static_cast<int32_t>(readU32(packet.data(), kFieldId));
                m_host.log(LogLevel::Debug,
                           "loadfile: MOD_UNLOAD id=" + std::to_string(moduleId) + " (ack)");
                return Reply{};
            }

            [[nodiscard]] Reply searchModule(const std::array<uint8_t, kSendMax> &packet)
            {
                const std::string name = readString(packet.data(), kFieldPath);
                m_host.log(LogLevel::Debug,
                           "loadfile: SEARCH_MOD_BY_NAME '" + name + "' -> -1 (unsupported)");
                return Reply{0xFFFFFFFFu, 0u};
            }

            IopHost &m_host;
        };
    } // namespace

    std::unique_ptr<IopService> createLoadfileService(IopHost &host)
    {
        return std::make_unique<LoadfileService>(host);
    }
} // namespace ps2x::iop::detail
