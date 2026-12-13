#pragma once

#include "ps2x/iop/iop_types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace ps2x::iop
{
    enum class HostPathKind : uint32_t
    {
        ElfDirectory = 0,
        CdRoot = 1,
        CdImage = 2,
        HostRoot = 3,
        MemoryCardRoot = 4,
    };

    enum class LogLevel : uint32_t
    {
        Debug = 0,
        Info = 1,
        Warning = 2,
        Error = 3,
    };

    enum class MemoryCardOperation : uint32_t
    {
        Init,
        GetInfo,
        Open,
        Close,
        Seek,
        Read,
        Write,
        Flush,
        Chdir,
        GetDir,
        SetFileInfo,
        Delete,
        Format,
        Unformat,
        Mkdir,
    };

    struct MemoryCardRequest
    {
        MemoryCardOperation operation = MemoryCardOperation::Init;
        // The fifth argument is carried in $t0 by the EE n32 ABI
        std::array<uint32_t, 5> arguments{};
    };

    // Receives the SPU2 output: 48 kHz, 16-bit, stereo frames in emulated time.
    class AudioFrameSink
    {
    public:
        virtual ~AudioFrameSink() = default;
        virtual void submitFrames(const int16_t *interleaved, size_t frames) = 0;
    };

    // Host-backed USB headset (liblgaud): microphone capture and voice playback.
    class HeadsetAudioDevice
    {
    public:
        virtual ~HeadsetAudioDevice() = default;
        [[nodiscard]] virtual bool available() const = 0;
        virtual bool open(uint32_t sampleRate, uint32_t channels, uint32_t bitsPerSample) = 0;
        virtual void close() = 0;
        virtual void setRecording(bool active) = 0;
        [[nodiscard]] virtual uint32_t availableRecordingBytes() const = 0;
        virtual uint32_t readRecording(uint8_t *destination, uint32_t maxBytes) = 0;
        virtual void setPlaybackActive(bool active) = 0;
        virtual void writePlayback(const uint8_t *source, uint32_t bytes) = 0;
        [[nodiscard]] virtual uint32_t remainingPlaybackBytes() const = 0;
        virtual void setVolume(uint32_t channel, uint32_t volume) = 0;
        [[nodiscard]] virtual uint32_t getVolume(uint32_t channel) const = 0;
    };

    class IopHost
    {
    public:
        virtual ~IopHost() = default;

        // Who hears the SPU2. nullptr (the default) means nobody: the chip
        // then keeps its registers and interrupts moving but mixes nothing.
        virtual AudioFrameSink *audioFrameSink() { return nullptr; }

        // USB headset audio backend for lgaud. nullptr disables headset enumeration.
        virtual HeadsetAudioDevice *headsetAudioDevice() { return nullptr; }

        virtual bool readGuest(uint32_t address, void *destination, size_t size) const = 0;
        virtual bool writeGuest(uint32_t address, const void *source, size_t size) = 0;
        virtual bool zeroGuest(uint32_t address, size_t size) = 0;
        virtual bool normalizeGuestAddress(uint32_t address, uint32_t &normalized) const = 0;

        // IOP RAM is a distinct address space from the EE guest. TODO remove this later
        virtual bool readIopMemory(uint32_t address, void *destination, size_t size) const
        {
            (void)address;
            (void)destination;
            (void)size;
            return false;
        }
        virtual bool writeIopMemory(uint32_t address, const void *source, size_t size)
        {
            (void)address;
            (void)source;
            (void)size;
            return false;
        }
        virtual bool zeroIopMemory(uint32_t address, size_t size)
        {
            (void)address;
            (void)size;
            return false;
        }
        virtual bool normalizeIopAddress(uint32_t address, uint32_t &normalized) const
        {
            (void)address;
            normalized = 0u;
            return false;
        }
        virtual uint32_t allocateIopHandle(IopHandleKind kind) = 0;
        virtual uint32_t allocateGuest(uint32_t size, uint32_t alignment) = 0;
        virtual void freeGuest(uint32_t address) = 0;

        virtual void audioCommand(uint32_t sid, uint32_t function, GuestBuffer send, GuestBuffer receive) = 0;

        virtual std::string hostPath(HostPathKind kind) const = 0;
        virtual std::string translateGuestPath(std::string_view path) const = 0;
        virtual uint64_t openHostFile(std::string_view path) = 0;
        virtual bool hostFileSize(uint64_t handle, uint64_t &size) const = 0;
        virtual bool readHostFile(uint64_t handle,
                                  uint64_t offset,
                                  void *destination,
                                  size_t size,
                                  size_t &bytesRead) = 0;
        virtual void closeHostFile(uint64_t handle) = 0;

        // LOADFILE (sid 0x80000006) module lifecycle. Retail games load their
        // IRX modules through this RPC (LOADFILE MOD_LOAD), not through the
        // LoadModule EE syscall, so the services need a way back into the
        // module manager.  Defaults keep hosts without module loading usable.
        virtual ModuleLoadResult loadModuleByPath(std::string_view path,
                                                  const void *arguments,
                                                  uint32_t argumentSize)
        {
            (void)path;
            (void)arguments;
            (void)argumentSize;
            return {false, -1, -1};
        }
        virtual ModuleLoadResult loadIopModuleBuffer(uint32_t guestAddress,
                                                     const void *arguments,
                                                     uint32_t argumentSize)
        {
            (void)guestAddress;
            (void)arguments;
            (void)argumentSize;
            return {false, -1, -1};
        }
        virtual int32_t stopIopModule(int32_t moduleId)
        {
            (void)moduleId;
            return -1;
        }

        virtual int32_t memoryCard(const MemoryCardRequest &request) = 0;

        virtual bool hasGuestFunction(uint32_t address) const = 0;
        virtual bool invokeGuestFunction(uint64_t callToken,
                                         uint32_t address,
                                         uint32_t a0,
                                         uint32_t a1,
                                         uint32_t a2,
                                         uint32_t a3,
                                         uint32_t *resultAddress) = 0;

        // Deliver an IOP -> EE SIF command packet. The default keeps hosts
        // which do not emulate the EE command dispatcher source-compatible.
        virtual bool sendSifCommand(uint32_t commandId,
                                    const void *packet,
                                    size_t packetSize)
        {
            (void)commandId;
            (void)packet;
            (void)packetSize;
            return false;
        }

        virtual void log(LogLevel level, std::string_view message) = 0;
    };
}
