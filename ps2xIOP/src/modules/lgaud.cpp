#include "../iop_service.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr std::array<uint32_t, 1> kLgaudSids{0x50494C42u}; // 'PILB' in memory order

        constexpr uint32_t kRpcEnumerate = 1u;
        constexpr uint32_t kRpcOpen = 2u;
        constexpr uint32_t kRpcClose = 3u;
        constexpr uint32_t kRpcStartRecording = 4u;
        constexpr uint32_t kRpcStopRecording = 5u;
        constexpr uint32_t kRpcStartPlayback = 6u;
        constexpr uint32_t kRpcStopPlayback = 7u;
        constexpr uint32_t kRpcRead = 8u;
        constexpr uint32_t kRpcWrite = 9u;
        constexpr uint32_t kRpcSetVolume = 0x0Du;
        constexpr uint32_t kRpcGetVolume = 0x0Eu;
        constexpr uint32_t kRpcInit = 0x10u;
        constexpr uint32_t kRpcResumePlayback = 0x11u;
        constexpr uint32_t kRpcAvailRecBytes = 0x12u;
        constexpr uint32_t kRpcRemainPlayBytes = 0x13u;
        constexpr uint32_t kRpcPrepareReboot = 0x14u;
        constexpr uint32_t kRpcWriteVag = 0x15u;
        constexpr uint32_t kRpcExtra = 0x16u;
        constexpr uint32_t kRpcInitExtra = 0x17u;

        constexpr uint32_t kStatusOffset = 0x00u;
        constexpr uint32_t kDeviceOrVersionOffset = 0x08u;
        constexpr uint32_t kHandleOffset = 0x0Cu;
        constexpr uint32_t kPayloadOffset = 0x20u;
        constexpr uint32_t kPcmOffset = 0x30u;

        constexpr uint32_t kStatusOk = 0x00000000u;
        constexpr uint32_t kStatusNoDevice = 0x80000001u;
        constexpr uint32_t kLgaudVersion = 0x010A0100u;
        // LGAUD.IRX prints "max stream size: 65536 bytes". SOCOM CA reads 9000 at
        // a time and its library retries forever on anything above size - 0x30.
        constexpr uint32_t kStreamBytes = 0x10000u;
        constexpr uint32_t kMinRpcBytes = 0x200u;
        constexpr uint32_t kDescBytes = 0x154u;

        uint32_t readWord(const std::vector<uint8_t> &buf, uint32_t offset)
        {
            if (offset + sizeof(uint32_t) > buf.size())
                return 0u;
            uint32_t value = 0u;
            std::memcpy(&value, buf.data() + offset, sizeof(value));
            return value;
        }

        void writeWord(std::vector<uint8_t> &buf, uint32_t offset, uint32_t value)
        {
            if (offset + sizeof(value) <= buf.size())
                std::memcpy(buf.data() + offset, &value, sizeof(value));
        }

        void writeU16(std::vector<uint8_t> &buf, uint32_t offset, uint16_t value)
        {
            if (offset + sizeof(value) <= buf.size())
                std::memcpy(buf.data() + offset, &value, sizeof(value));
        }

        void fillEnumerateDesc(std::vector<uint8_t> &reply)
        {
            static constexpr char kDeviceName[] = "PC USB Headset";
            std::memcpy(reply.data() + kPayloadOffset, kDeviceName, sizeof(kDeviceName));
            reply[kPayloadOffset + 0x62u] = 1u;
            reply[kPayloadOffset + 0x64u] = 1u;  // channels = 1
            reply[kPayloadOffset + 0x65u] = 16u; // bits = 16
            writeU16(reply, kPayloadOffset + 0x66u, 8000u);
            writeU16(reply, kPayloadOffset + 0x68u, 48000u);
            (void)kDescBytes;
        }

        uint32_t parseOpenRate(const std::vector<uint8_t> &send, uint32_t &channels, uint32_t &bits)
        {
            channels = (send[kPayloadOffset + 1u] >= 1u && send[kPayloadOffset + 1u] <= 2u)
                           ? send[kPayloadOffset + 1u]
                           : 1u;
            bits = (send[kPayloadOffset + 2u] == 8u || send[kPayloadOffset + 2u] == 16u)
                       ? send[kPayloadOffset + 2u]
                       : 16u;
            uint32_t rate = readWord(send, kPayloadOffset + 4u);
            if (rate < 8000u || rate > 48000u)
            {
                uint16_t rate16 = 0u;
                std::memcpy(&rate16, send.data() + kPayloadOffset + 4u, sizeof(rate16));
                rate = (rate16 >= 8000u && rate16 <= 48000u) ? rate16 : 22050u;
            }
            return rate;
        }

        class LgaudService final : public IopService
        {
        public:
            explicit LgaudService(IopHost &host) : m_host(host) {}

            [[nodiscard]] std::string_view name() const override { return "lgaud"; }
            [[nodiscard]] std::span<const uint32_t> sids() const override { return kLgaudSids; }

            void reset() override
            {
                if (HeadsetAudioDevice *dev = m_host.headsetAudioDevice())
                    dev->close();
            }

            [[nodiscard]] RpcResult handleRpc(const RpcRequest &request) override
            {
                RpcResult response{};
                response.handled = true;
                response.resultAddress = request.receive.address;

                const uint32_t sendBytes = std::min<uint32_t>(request.send.size, kStreamBytes);
                std::vector<uint8_t> send(std::max<uint32_t>(sendBytes, kMinRpcBytes), 0u);
                if (request.send.address != 0u && sendBytes != 0u)
                    (void)m_host.readGuest(request.send.address, send.data(), sendBytes);

                const uint32_t replyBytes = std::min<uint32_t>(request.receive.size, kStreamBytes);
                std::vector<uint8_t> reply(std::max<uint32_t>(replyBytes, kMinRpcBytes), 0u);
                HeadsetAudioDevice *dev = m_host.headsetAudioDevice();
                const bool ready = dev != nullptr && dev->available();

                if (request.function == kRpcInit)
                {
                    writeWord(reply, kStatusOffset, kStatusOk);
                    writeWord(reply, kDeviceOrVersionOffset, kLgaudVersion);
                    writeWord(reply, kPayloadOffset, kStreamBytes);
                    m_host.log(LogLevel::Info,
                               ready ? "[lgaud] lgAudInit -> version 1.10, PC headset ready"
                                     : "[lgaud] lgAudInit -> version 1.10, no headset");
                }
                else if (!ready)
                {
                    writeWord(reply, kStatusOffset, kStatusNoDevice);
                }
                else
                {
                    dispatchActive(*dev, request.function, send, reply);
                }

                if (request.receive.address != 0u && replyBytes != 0u)
                    (void)m_host.writeGuest(request.receive.address, reply.data(), replyBytes);
                return response;
            }

        private:
            void dispatchActive(HeadsetAudioDevice &dev, uint32_t fn,
                                const std::vector<uint8_t> &send, std::vector<uint8_t> &reply)
            {
                writeWord(reply, kStatusOffset, kStatusOk);
                switch (fn)
                {
                case kRpcInitExtra:
                case kRpcExtra:
                    break;
                case kRpcEnumerate:
                {
                    const uint32_t devIdx = readWord(send, kDeviceOrVersionOffset);
                    m_host.log(LogLevel::Info, "[lgaud] lgAudEnumerate idx=" + std::to_string(devIdx));
                    if (devIdx != 0u)
                        writeWord(reply, kStatusOffset, kStatusNoDevice);
                    else
                        fillEnumerateDesc(reply);
                    break;
                }
                case kRpcOpen:
                {
                    uint32_t ch = 1u, bits = 16u;
                    const uint32_t rate = parseOpenRate(send, ch, bits);
                    m_host.log(LogLevel::Info,
                               "[lgaud] lgAudOpen rate=" + std::to_string(rate) +
                                   " ch=" + std::to_string(ch) + " bits=" + std::to_string(bits) +
                                   " raw0=" + std::to_string(readWord(send, kPayloadOffset)) +
                                   " raw4=" + std::to_string(readWord(send, kPayloadOffset + 4u)));
                    if (dev.open(rate, ch, bits))
                        writeWord(reply, kHandleOffset, 1u);
                    else
                        writeWord(reply, kStatusOffset, kStatusNoDevice);
                    break;
                }
                case kRpcClose:
                case kRpcPrepareReboot:
                    m_host.log(LogLevel::Info, "[lgaud] close/reboot fn=" + std::to_string(fn));
                    dev.close();
                    break;
                case kRpcStartRecording:
                case kRpcStopRecording:
                    m_host.log(LogLevel::Info,
                               fn == kRpcStartRecording ? "[lgaud] lgAudStartRecording" : "[lgaud] lgAudStopRecording");
                    dev.setRecording(fn == kRpcStartRecording);
                    break;
                case kRpcStartPlayback:
                case kRpcResumePlayback:
                case kRpcStopPlayback:
                    dev.setPlaybackActive(fn != kRpcStopPlayback);
                    break;
                case kRpcRead:
                {
                    const uint32_t room = static_cast<uint32_t>(reply.size()) - kPcmOffset;
                    const uint32_t req = std::min(readWord(send, kPayloadOffset), room);
                    const uint32_t got = dev.readRecording(reply.data() + kPcmOffset, req);
                    writeWord(reply, kPayloadOffset, got);
                    break;
                }
                case kRpcWrite:
                case kRpcWriteVag:
                {
                    const uint32_t room = static_cast<uint32_t>(send.size()) - kPcmOffset;
                    const uint32_t req = std::min(readWord(send, kPayloadOffset), room);
                    dev.writePlayback(send.data() + kPcmOffset, req);
                    writeWord(reply, kPayloadOffset, req);
                    break;
                }
                case kRpcAvailRecBytes:
                    writeWord(reply, kPayloadOffset, dev.availableRecordingBytes());
                    break;
                case kRpcRemainPlayBytes:
                    writeWord(reply, kPayloadOffset, dev.remainingPlaybackBytes());
                    break;
                case kRpcSetVolume:
                    dev.setVolume(readWord(send, kPayloadOffset), readWord(send, kPayloadOffset + 4u));
                    break;
                case kRpcGetVolume:
                    writeWord(reply, kPayloadOffset + 4u, dev.getVolume(readWord(send, kPayloadOffset)));
                    break;
                default:
                    m_host.log(LogLevel::Warning, "[lgaud] unhandled fn=" + std::to_string(fn));
                    writeWord(reply, kStatusOffset, kStatusNoDevice);
                    break;
                }
            }

            IopHost &m_host;
        };
    }

    std::unique_ptr<IopService> createLgaudService(IopHost &host)
    {
        return std::make_unique<LgaudService>(host);
    }
}
