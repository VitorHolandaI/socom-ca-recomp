#include "ps2_runtime.h"
#include "runtime/ps2_dispatch_probes.h"
#include "runtime/ps2_vu_gs_channel.h"
#include "ps2_log.h"
#include "ps2_stubs.h"
#include "ps2_syscalls.h"
#include "game_overrides.h"
#include "ps2_runtime_macros.h"
#include "ee/ee_internal.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_vu1_fast_check.h"
#include "runtime/ps2_vu0_direct.h"
#include "runtime/ps2_vu0_native.h"
#include "vu/ps2_vu1_code_hash.h"
#include "runtime/ps2_guest_frame_meter.h"
#include "runtime/ps2_vu0_caller_trace.h"
#include "runtime/ps2_spu2_output.h"
#include "runtime/ps2_pad_autocross.h"
#include "runtime/ps2_pad_script.h"
#include "runtime/ps2_pc_controls.h"
#include "runtime/ps2_talk_indicator.h"
#include "runtime/ps2_widescreen.h"
#include "runtime/ps2_target_fps.h"
#include "runtime/ps2_gamepad_mappings.h"
#include "ThreadNaming.h"
#include "Kernel/Stubs/Audio.h"
#include "Kernel/Stubs/Pad.h"
#include "Kernel/Stubs/GS.h"
#include "Kernel/Stubs/MPEG.h"
#include "ps2_host_backend.h"
#include "ps2_iop_host.h"
#include "ps2x/iop/iop_subsystem.h"

#include <iostream>
#include <stdexcept>
#include <fstream>
#include <algorithm>
#include <array>
#include <csignal>
#include <cstring>
#include <cstdlib>
#include <map>
#include <optional>
#include <vector>
#include <limits>
#include <chrono>
#include <atomic>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <sstream>

namespace ps2_stubs
{
    void resetSifState();
}

#define ELF_MAGIC 0x464C457F // "\x7FELF" in little endian
#define ET_EXEC 2            // Executable file
#define EM_MIPS 8            // MIPS architecture
#define PT_LOAD 1            // Loadable segment

static constexpr int FB_WIDTH = 640;
static constexpr int FB_HEIGHT = 512;
static constexpr int DEFAULT_DISPLAY_HEIGHT = 448;
static constexpr uint32_t DEFAULT_FB_SIZE = FB_WIDTH * FB_HEIGHT * 4;
static constexpr uint32_t DEFAULT_FB_ADDR = (PS2_RAM_SIZE - DEFAULT_FB_SIZE - 0x10000u);
#if defined(PLATFORM_VITA)
static constexpr int HOST_WINDOW_WIDTH = 960;
static constexpr int HOST_WINDOW_HEIGHT = 544;
#else
static constexpr int HOST_WINDOW_WIDTH = FB_WIDTH;
static constexpr int HOST_WINDOW_HEIGHT = DEFAULT_DISPLAY_HEIGHT;
#endif
struct ElfHeader
{
    uint32_t magic;
    uint8_t elf_class;
    uint8_t endianness;
    uint8_t version;
    uint8_t os_abi;
    uint8_t abi_version;
    uint8_t padding[7];
    uint16_t type;
    uint16_t machine;
    uint32_t version2;
    uint32_t entry;
    uint32_t phoff;
    uint32_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
};

struct ProgramHeader
{
    uint32_t type;
    uint32_t offset;
    uint32_t vaddr;
    uint32_t paddr;
    uint32_t filesz;
    uint32_t memsz;
    uint32_t flags;
    uint32_t align;
};

namespace
{
    // Set by SIGTERM under PS2X_HEADLESS; the host loop reads it.
    volatile std::sig_atomic_t g_hostQuitSignal = 0;
    // PS2X_PAD_SCRIPT, parsed at start-up so a typo stops the run at once.
    std::optional<PadScript> g_padScript;
    // PS2X_TARGET_FPS, parsed with it.
    std::optional<int32_t> g_targetFps;

    // Printed here: an exception leaving the host loop reaches std::terminate
    // without its text.
    std::optional<uint32_t> guestFrameCounterOffset()
    {
        try
        {
            return guestframes::parseCounterAddress(std::getenv("PS2X_GUEST_FRAME_COUNTER"), PS2_RAM_SIZE);
        }
        catch (const std::invalid_argument &error)
        {
            std::cerr << "[perf] " << error.what() << std::endl;
            throw;
        }
    }

    constexpr uint32_t kGuestHeapDefaultBase = 0x00100000u;
    constexpr uint32_t kGuestHeapDefaultAlignment = 16u;
    constexpr uint32_t kGuestHeapSafetyPad = 0x1000u;
    constexpr uint32_t kGuestHeapHardLimit = 0x01F00000u;

    constexpr uint32_t COP0_CAUSE_EXCCODE_MASK = 0x0000007Cu;
    constexpr uint32_t COP0_CAUSE_BD = 0x80000000u;
    constexpr uint32_t COP0_STATUS_EXL = 0x00000002u;
    constexpr uint32_t COP0_STATUS_BEV = 0x00400000u;
    constexpr uint32_t EXCEPTION_VECTOR_GENERAL = 0x80000080u;
    constexpr uint32_t EXCEPTION_VECTOR_TLB_REFILL = 0x80000000u;
    constexpr uint32_t EXCEPTION_VECTOR_BOOT = 0xBFC00200u;

    struct DispatchHistory
    {
        std::array<uint32_t, 64> pcs{};
        uint32_t next = 0u;
        bool wrapped = false;
    };

    thread_local DispatchHistory g_dispatchHistory;

    bool computeFileCrc32(const std::string &path, uint32_t &crcOut)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            return false;
        }

        static const std::array<uint32_t, 256> table = []
        {
            std::array<uint32_t, 256> values{};
            for (uint32_t i = 0; i < values.size(); ++i)
            {
                uint32_t value = i;
                for (uint32_t bit = 0; bit < 8; ++bit)
                {
                    value = (value & 1u) ? (0xEDB88320u ^ (value >> 1u)) : (value >> 1u);
                }
                values[i] = value;
            }
            return values;
        }();

        uint32_t crc = 0xFFFFFFFFu;
        std::array<uint8_t, 16 * 1024> buffer{};
        while (file.good())
        {
            file.read(reinterpret_cast<char *>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
            const std::streamsize count = file.gcount();
            for (std::streamsize i = 0; i < count; ++i)
            {
                crc = table[(crc ^ buffer[static_cast<size_t>(i)]) & 0xFFu] ^ (crc >> 8u);
            }
        }
        if (file.bad())
        {
            return false;
        }
        crcOut = ~crc;
        return true;
    }

    void pushDispatchPc(uint32_t pc)
    {
        DispatchHistory &h = g_dispatchHistory;
        h.pcs[h.next] = pc;
        h.next = (h.next + 1u) % static_cast<uint32_t>(h.pcs.size());
        if (h.next == 0u)
        {
            h.wrapped = true;
        }
    }

    std::atomic<bool> g_startPcOverride{false};
    std::atomic<bool> g_watchdogStop{false};

    std::string formatDispatchHistory()
    {
        const DispatchHistory &h = g_dispatchHistory;
        const uint32_t count = h.wrapped ? static_cast<uint32_t>(h.pcs.size()) : h.next;
        if (count == 0u)
        {
            return "(empty)";
        }

        std::ostringstream oss;
        bool first = true;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint32_t idx = (h.next + h.pcs.size() - count + i) % static_cast<uint32_t>(h.pcs.size());
            if (!first)
            {
                oss << " -> ";
            }
            first = false;
            oss << "0x" << std::hex << h.pcs[idx];
        }
        return oss.str();
    }

    uint32_t selectExceptionVector(const R5900Context *ctx, bool tlbRefill)
    {
        if (ctx->cop0_status & COP0_STATUS_BEV)
        {
            return EXCEPTION_VECTOR_BOOT;
        }
        return tlbRefill ? EXCEPTION_VECTOR_TLB_REFILL : EXCEPTION_VECTOR_GENERAL;
    }

    void seedVu0IdleSuccess(R5900Context *ctx)
    {
        if (!ctx)
        {
            return;
        }

        ctx->vu0_clip_flags = 0;
        ctx->vu0_clip_flags2 = 0;
        ctx->vu0_mac_flags = 0;
        ctx->vu0_status = 0;
        ctx->vu0_q = 1.0f;
        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));
        ctx->vu0_vpu_stat = 0;
        ctx->vu0_vpu_stat2 = 0;
    }

    void copyVu0ContextToState(const R5900Context *ctx, VU1State &state)
    {
        std::memset(&state, 0, sizeof(state));

        for (uint32_t i = 0; i < 32u; ++i)
        {
            _mm_storeu_ps(state.vf[i], ctx->vu0_vf[i]);
        }
        for (uint32_t i = 0; i < 16u; ++i)
        {
            state.vi[i] = static_cast<int16_t>(ctx->vi[i]);
        }

        _mm_storeu_ps(state.acc, ctx->vu0_acc);
        state.q = ctx->vu0_q;
        state.p = ctx->vu0_p;
        state.i = ctx->vu0_i;
        alignas(16) uint32_t rWords[4]{};
        _mm_storeu_si128(reinterpret_cast<__m128i *>(rWords), _mm_castps_si128(ctx->vu0_r));
        state.r = 0x3F800000u | (rWords[0] & 0x007FFFFFu);
        state.pc = ctx->vu0_pc;
        state.mac = ctx->vu0_mac_flags;
        state.clip = ctx->vu0_clip_flags;
        state.status = ctx->vu0_status;
        state.itop = ctx->vu0_itop;
        state.dBitEnabled = (ctx->vu0_fbrst & (1u << 2)) != 0u;
        state.tBitEnabled = (ctx->vu0_fbrst & (1u << 3)) != 0u;

        state.vf[0][0] = 0.0f;
        state.vf[0][1] = 0.0f;
        state.vf[0][2] = 0.0f;
        state.vf[0][3] = 1.0f;
        state.vi[0] = 0;
    }

    void copyVu0StateToContext(const VU1State &state, R5900Context *ctx)
    {
        for (uint32_t i = 0; i < 32u; ++i)
        {
            ctx->vu0_vf[i] = _mm_loadu_ps(state.vf[i]);
        }
        for (uint32_t i = 0; i < 16u; ++i)
        {
            ctx->vi[i] = static_cast<uint16_t>(state.vi[i]);
        }

        ctx->vu0_acc = _mm_loadu_ps(state.acc);
        ctx->vu0_q = state.q;
        ctx->vu0_p = state.p;
        ctx->vu0_i = state.i;
        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(state.r)));
        ctx->vu0_mac_flags = state.mac;
        ctx->vu0_clip_flags = state.clip;
        ctx->vu0_clip_flags2 = state.clip;
        ctx->vu0_status = static_cast<uint16_t>(state.status);
        ctx->vu0_itop = state.itop;
        ctx->vu0_pc = state.pc;
        ctx->vu0_tpc = state.pc;
        ctx->vu0_vpu_stat = (ctx->vu0_vpu_stat & 0xFF00u) | (state.stoppedByD ? (1u << 1) : 0u) | (state.stoppedByT ? (1u << 2) : 0u);
        ctx->vu0_vpu_stat2 = 0;

        ctx->vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
        ctx->vi[0] = 0;
    }

    void raiseCop0Exception(R5900Context *ctx, uint32_t exceptionCode, bool tlbRefill = false)
    {
        // One log line per distinct exception code: without it a guest that
        // faults into an uninstalled handler just loops and looks like a hang.
        static std::atomic<uint32_t> loggedCodes{0u};
        const uint32_t bit = 1u << (exceptionCode & 31u);
        if ((loggedCodes.fetch_or(bit, std::memory_order_relaxed) & bit) == 0u)
        {
            std::cerr << "[exception] code=" << std::dec << exceptionCode
                      << " pc=0x" << std::hex << ctx->pc
                      << " epc=0x" << ctx->cop0_epc
                      << " badvaddr=0x" << ctx->cop0_badvaddr
                      << " sp=0x" << getRegU32(ctx, 29)
                      << " gp=0x" << getRegU32(ctx, 28)
                      << " ra=0x" << getRegU32(ctx, 31)
                      << std::dec << std::endl;
        }

        if (ctx->in_delay_slot)
        {
            ctx->cop0_epc = ctx->branch_pc;
            ctx->cop0_cause = (ctx->cop0_cause & ~COP0_CAUSE_EXCCODE_MASK) |
                              ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK) |
                              COP0_CAUSE_BD;
        }
        else
        {
            ctx->cop0_epc = ctx->pc;
            ctx->cop0_cause = (ctx->cop0_cause & ~(COP0_CAUSE_EXCCODE_MASK | COP0_CAUSE_BD)) |
                              ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK);
        }

        ctx->cop0_status |= COP0_STATUS_EXL;
        ctx->pc = selectExceptionVector(ctx, tlbRefill);
        ctx->in_delay_slot = false;
    }

    std::filesystem::path normalizeAbsolutePath(const std::filesystem::path &path)
    {
        if (path.empty())
        {
            return {};
        }

#if defined(PLATFORM_VITA)
        const std::string generic = path.generic_string();
        const std::size_t colon = generic.find(':');
        if (colon != std::string::npos && colon != 0u)
        {
            const std::size_t slash = generic.find_first_of("/\\");
            if (slash == std::string::npos || colon < slash)
            {
                return path.lexically_normal();
            }
        }
#endif

        std::error_code ec;
        const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
        if (ec)
        {
            return path.lexically_normal();
        }
        return absolute.lexically_normal();
    }

    PS2Runtime::IoPaths &runtimeIoPaths()
    {
        static PS2Runtime::IoPaths paths = []()
        {
            PS2Runtime::IoPaths defaults;
            std::error_code ec;
            const std::filesystem::path cwd = std::filesystem::current_path(ec);
            defaults.elfDirectory = ec ? std::filesystem::path(".") : cwd.lexically_normal();
            defaults.hostRoot = defaults.elfDirectory;
            defaults.cdRoot = defaults.elfDirectory;
            defaults.mcRoot = defaults.elfDirectory / "mc0";
            return defaults;
        }();

        return paths;
    }

    std::string readGuestPrintableString(const uint8_t *rdram, uint32_t addr, size_t maxLen)
    {
        std::string out;
        if (!rdram || maxLen == 0)
        {
            return out;
        }

        out.reserve(std::min<size_t>(maxLen, 64));
        for (size_t i = 0; i < maxLen; ++i)
        {
            const char ch = static_cast<char>(rdram[(addr + static_cast<uint32_t>(i)) & PS2_RAM_MASK]);
            if (ch == '\0')
            {
                break;
            }
            if (ch >= 0x20 && ch < 0x7F)
            {
                out.push_back(ch);
            }
            else
            {
                out.push_back('.');
            }
        }
        return out;
    }
}

static void UploadFrame(Texture2D &tex, PS2Runtime *rt, uint32_t &outWidth, uint32_t &outHeight, Texture2D &outDrawTex)
{
    outDrawTex = tex;
    static uint64_t s_lastPresentationTick = std::numeric_limits<uint64_t>::max();
    static bool s_hasLatchedInitialFrame = false;
    static uint32_t s_lastDisplayFbp = std::numeric_limits<uint32_t>::max();
    static uint32_t s_lastSourceFbp = std::numeric_limits<uint32_t>::max();
    static bool s_lastPreferred = false;
    static uint32_t s_lastWidth = 0u;
    static uint32_t s_lastHeight = 0u;
    static bool s_hasUploadedFrame = false;
    static std::vector<uint8_t> s_scratch;
    static std::vector<uint8_t> s_uploadBuffer(DEFAULT_FB_SIZE, 0u);

    const uint64_t currentTick = rt->eeScheduler().currentVSyncTick();
    const bool needsLatch = !s_hasLatchedInitialFrame || currentTick != s_lastPresentationTick;
    if (needsLatch)
    {
        rt->gs().latchHostPresentationFrame();
        s_lastPresentationTick = currentTick;
        s_hasLatchedInitialFrame = true;
    }
    else if (s_hasUploadedFrame)
    {
        uint32_t glId = 0u, glW = 0u, glH = 0u, lw = 0u, lh = 0u;
        if (rt->gs().getLatchedGlTexture(glId, glW, glH, lw, lh))
        {
            outDrawTex = Texture2D{glId, static_cast<int>(glW), static_cast<int>(glH), 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
            outWidth = lw;
            outHeight = lh;
            return;
        }
        outWidth = (s_lastWidth != 0u) ? s_lastWidth : FB_WIDTH;
        outHeight = (s_lastHeight != 0u) ? s_lastHeight : DEFAULT_DISPLAY_HEIGHT;
        return;
    }

    uint32_t glId = 0u, glW = 0u, glH = 0u, lw = 0u, lh = 0u;
    if (rt->gs().getLatchedGlTexture(glId, glW, glH, lw, lh))
    {
        outDrawTex = Texture2D{glId, static_cast<int>(glW), static_cast<int>(glH), 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
        outWidth = lw;
        outHeight = lh;
        s_lastWidth = lw;
        s_lastHeight = lh;
        s_hasUploadedFrame = true;
        return;
    }

    s_scratch.clear();
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t displayFbp = 0u;
    uint32_t sourceFbp = 0u;
    bool usedPreferredDisplaySource = false;
    if (!rt->gs().copyLatchedHostPresentationFrame(s_scratch,
                                                   width,
                                                   height,
                                                   &displayFbp,
                                                   &sourceFbp,
                                                   &usedPreferredDisplaySource))
    {
        Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, MAGENTA);
        UpdateTexture(tex, blank.data);
        UnloadImage(blank);
        outWidth = FB_WIDTH;
        outHeight = DEFAULT_DISPLAY_HEIGHT;
        s_lastWidth = outWidth;
        s_lastHeight = outHeight;
        s_hasUploadedFrame = true;
        return;
    }

    if (const char *cpuDump = std::getenv("PS2X_CPU_DUMP_PPM");
        cpuDump != nullptr && *cpuDump != '\0' && width > 0u && height > 0u &&
        s_scratch.size() >= static_cast<size_t>(width) * static_cast<size_t>(height) * 4u)
    {
        static uint32_t dumpSeq = 0u;
        const size_t pxBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
        size_t nonBlack = 0u;
        for (size_t i = 0u; i < pxBytes; i += 4u)
            if ((s_scratch[i] | s_scratch[i + 1u] | s_scratch[i + 2u]) != 0u)
                ++nonBlack;
        if (nonBlack > 10000u)
        {
            ++dumpSeq;
            if ((dumpSeq % 3u) == 0u)
            {
                if (FILE *fp = std::fopen(cpuDump, "wb"))
                {
                    std::fprintf(fp, "P6\n%u %u\n255\n", width, height);
                    for (size_t i = 0u; i < pxBytes; i += 4u)
                        std::fwrite(&s_scratch[i], 1u, 3u, fp);
                    std::fclose(fp);
                    std::fprintf(stderr, "[cpu-dump] seq=%u size=%ux%u nonblack=%zu -> %s\n",
                                 dumpSeq, width, height, nonBlack, cpuDump);
                }
            }
        }
    }

    PS2_IF_AGRESSIVE_LOGS({
        static uint32_t s_uploadDebugCount = 0u;
        if (s_uploadDebugCount < 128u ||
            displayFbp != s_lastDisplayFbp ||
            sourceFbp != s_lastSourceFbp ||
            usedPreferredDisplaySource != s_lastPreferred ||
            width != s_lastWidth ||
            height != s_lastHeight)
        {
            std::cout << "[frame:upload] idx=" << s_uploadDebugCount
                      << " tick=" << currentTick
                      << " displayFbp=" << displayFbp
                      << " sourceFbp=" << sourceFbp
                      << " size=" << width << "x" << height
                      << " preferred=" << static_cast<uint32_t>(usedPreferredDisplaySource ? 1u : 0u)
                      << std::endl;
        }
        ++s_uploadDebugCount;
    });
    s_lastDisplayFbp = displayFbp;
    s_lastSourceFbp = sourceFbp;
    s_lastPreferred = usedPreferredDisplaySource;
    s_lastWidth = width;
    s_lastHeight = height;

    std::fill(s_uploadBuffer.begin(), s_uploadBuffer.end(), 0u);
    if (!s_scratch.empty() && width != 0u && height != 0u)
    {
        const uint32_t copyWidth = std::min<uint32_t>(width, FB_WIDTH);
        const uint32_t copyHeight = std::min<uint32_t>(height, FB_HEIGHT);
        const size_t srcRowBytes = static_cast<size_t>(width) * 4u;
        const size_t dstRowBytes = static_cast<size_t>(FB_WIDTH) * 4u;
        const size_t copyRowBytes = static_cast<size_t>(copyWidth) * 4u;
        for (uint32_t y = 0; y < copyHeight; ++y)
        {
            const size_t srcOffset = static_cast<size_t>(y) * srcRowBytes;
            const size_t dstOffset = static_cast<size_t>(y) * dstRowBytes;
            if (srcOffset + copyRowBytes > s_scratch.size() ||
                dstOffset + copyRowBytes > s_uploadBuffer.size())
            {
                break;
            }
            std::memcpy(s_uploadBuffer.data() + dstOffset, s_scratch.data() + srcOffset, copyRowBytes);
        }
    }

    UpdateTexture(tex, s_uploadBuffer.data());
    outWidth = width;
    outHeight = height;
    s_hasUploadedFrame = true;
}

void ps2ReportGuestWrite(uint32_t guestAddr, uint32_t size, uint64_t valueLo, uint64_t valueHi,
                         const char *op, const R5900Context *ctx)
{
    if (!ps2WriteOverlapsWatch(g_ps2WatchWriteAddr, guestAddr, size))
        return;

    static std::atomic<uint32_t> hits{0u};
    const uint32_t hit = hits.fetch_add(1u, std::memory_order_relaxed);
    if (hit >= 400u)
        return;

    const uint32_t pc = ctx ? ctx->pc : 0u;
    const uint32_t ra = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[31], 0)) : 0u;
    const uint32_t sp = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[29], 0)) : 0u;
    std::fprintf(stderr,
                 "[watch-wr #%u] pc=0x%08x ra=0x%08x sp=0x%08x %s addr=0x%08x size=%u value=0x%08x%08x\n",
                 hit, pc, ra, sp, op, guestAddr, size,
                 static_cast<uint32_t>(valueHi), static_cast<uint32_t>(valueLo));
}

PS2Runtime::PS2Runtime()
{
    m_iopHost = std::make_unique<PS2IopHostAdapter>(*this);
    m_iopSubsystem = std::make_unique<ps2x::iop::IopSubsystem>(*m_iopHost);

    m_eeScheduler = std::make_unique<EeScheduler>(*this);

    // Assign rather than memset: R5900Context's constructor zeroes itself and
    // then applies the COP0 reset values, which a memset here would discard.
    m_cpuContext = R5900Context{};

    // R0 is always zero in MIPS
    m_cpuContext.r[0] = _mm_set1_epi32(0);
    m_cpuContext.vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
    m_cpuContext.vu0_q = 1.0f;
    m_cpuContext.vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));

    // Stack pointer (SP) and global pointer (GP) will be set by the loaded ELF

    m_loadedModules.clear();
    m_guestHeapBlocks.clear();
    m_guestHeapBase = kGuestHeapDefaultBase;
    m_guestHeapEnd = kGuestHeapDefaultBase;
    m_guestHeapLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
    m_guestHeapSuggestedBase = kGuestHeapDefaultBase;
    m_guestHeapConfigured = false;
    m_asyncCallbackStackFloor = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
    m_asyncCallbackStackTop = PS2_RAM_SIZE;

    // The retail loader calls routines it builds in RAM at run time, which have
    // no recompiled body. "skip" returns such a call to its fallthrough instead
    // of unwinding the guest thread, so the rest of the loader can run.
    if (const char *missingTarget = std::getenv("PS2X_MISSING_TARGET"))
    {
        if (std::strcmp(missingTarget, "skip") == 0)
        {
            setMissingFunctionPolicy(MissingFunctionPolicy::SkipCallDebug);
        }
        else if (std::strcmp(missingTarget, "stop") == 0)
        {
            setMissingFunctionPolicy(MissingFunctionPolicy::Stop);
        }
    }
}

void PS2Runtime::setDebugUiCallbacks(DebugUiCallback initCallback,
                                     DebugUiCallback drawCallback,
                                     DebugUiCallback shutdownCallback,
                                     void *userData)
{
    if (m_debugUiInitialized && m_debugUiShutdownCallback)
    {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }

    m_debugUiInitCallback = initCallback;
    m_debugUiDrawCallback = drawCallback;
    m_debugUiShutdownCallback = shutdownCallback;
    m_debugUiUserData = userData;
}

PS2Runtime::~PS2Runtime()
{
    try
    {
        requestStop();
        m_memory.syncGsWorker(); // the GS thread still uses m_gs
        m_iopSubsystem.reset();
        m_iopHost.reset();
#if defined(PLATFORM_VITA)
        m_audioBackend.stopAll();
        m_audioBackend.setAudioReady(false);
#else
        m_audioBackend.stopSpu2Stream();
        m_audioBackend.spu2Output().stopWavDump();
        if (IsAudioDeviceReady())
        {
            CloseAudioDevice();
            m_audioBackend.setAudioReady(false);
        }
#endif
        if (m_debugUiInitialized && m_debugUiShutdownCallback)
        {
            m_debugUiShutdownCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = false;
        }

        if (IsWindowReady())
        {
            CloseWindow();
        }

        m_loadedModules.clear();
    }
    catch (const std::exception &e)
    {
        std::cerr << "[~PS2Runtime] cleanup exception: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "[~PS2Runtime] cleanup exception: unknown" << std::endl;
    }
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModule(std::string_view path, const void *arguments, uint32_t argumentSize)
{
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModule(path, arguments, argumentSize);
}

// UDNL reboot: the SIFCMD reset command names IOPRP images; the IOP is
// supposed to reboot from them (see notes/ps2recomp-iop-reboot-udnl). We
// cannot reboot an emulated IOP mid-run, so mark the image's kernel modules
// loaded instead - they are the local set our module manager models anyway.
namespace
{
    struct RomdirEntry
    {
        std::array<char, 10> name{};
        uint16_t extinfoSize = 0u;
        uint32_t size = 0u;
    };

    // ROMDIR index: 16 bytes per entry (name NUL-padded, extinfo size, module
    // size; the position is the 16-aligned sum of preceding entries).
    std::vector<RomdirEntry> readRomdirEntries(const std::string &hostPath, std::string &error)
    {
        std::vector<RomdirEntry> entries;
        std::ifstream image(hostPath, std::ios::binary);
        if (!image)
        {
            error = "cannot open '" + hostPath + "'";
            return entries;
        }
        std::vector<char> buffer(0x400u); // ROMDIR tables observed up to ~0x140
        image.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const size_t read = static_cast<size_t>(image.gcount());
        size_t position = 0u;
        while (position + 16u <= read)
        {
            RomdirEntry entry{};
            std::memcpy(entry.name.data(), buffer.data() + position, entry.name.size());
            std::memcpy(&entry.extinfoSize, buffer.data() + position + 10u, sizeof(entry.extinfoSize));
            std::memcpy(&entry.size, buffer.data() + position + 12u, sizeof(entry.size));
            if (entry.name.front() == '\0')
            {
                break; // index terminator
            }
            entries.push_back(entry);
            position += 16u;
        }
        if (entries.size() < 2u)
        {
            error = "no ROMDIR index in '" + hostPath + "'";
            entries.clear();
        }
        return entries;
    }

    bool isPseudoRomdirFile(std::string_view name)
    {
        return name == "ROMDIR" || name == "EXTINFO" || name == "RESET";
    }
}

bool PS2Runtime::resetIopKernelFromUdnl(std::string_view udnlCommand)
{
    // Tokenize "rom0:UDNL [last]..[first] [-v]": the first token names UDNL,
    // the rest are image files (or flags we ignore).
    std::vector<std::string> tokens;
    size_t cursor = 0u;
    while (cursor < udnlCommand.size())
    {
        while (cursor < udnlCommand.size() && udnlCommand[cursor] == ' ')
        {
            ++cursor;
        }
        const size_t start = cursor;
        while (cursor < udnlCommand.size() && udnlCommand[cursor] != ' ')
        {
            ++cursor;
        }
        if (cursor > start)
        {
            tokens.emplace_back(udnlCommand.substr(start, cursor - start));
        }
    }
    if (tokens.empty())
    {
        std::cerr << "[sif:reboot] UDNL command with no tokens" << std::endl;
        return false;
    }

    uint32_t modulesMarked = 0u;
    for (size_t index = 1u; index < tokens.size(); ++index)
    {
        if (tokens[index].starts_with('-'))
        {
            continue; // "-v" and friends carry no module list
        }
        const std::string imageHost = m_iopHost->translateGuestPath(tokens[index]);
        std::string parseError;
        const std::vector<RomdirEntry> entries = readRomdirEntries(imageHost, parseError);
        if (entries.empty())
        {
            std::cerr << "[sif:reboot] UDNL image failed: '" << tokens[index] << "', "
                      << parseError << std::endl;
            continue;
        }
        for (const RomdirEntry &entry : entries)
        {
            std::string name(entry.name.data());
            name.resize(std::strlen(entry.name.data())); // names are NUL-padded
            if (name.empty() || isPseudoRomdirFile(name))
            {
                continue;
            }
            // Synthetic rom0: path so the manager takes the HLE branch and
            // never attempts a physical load of the raw image bytes.
            const auto loaded = loadIopModule("rom0:" + name + ".IRX");
            if (!loaded.handled || loaded.moduleId <= 0)
            {
                std::cerr << "[sif:reboot] UDNL module '" << name << "' not modelled"
                          << std::endl;
                continue;
            }
            ++modulesMarked;
        }
    }
    std::cerr << "[sif:reboot] UDNL accepted '" << udnlCommand << "': "
              << modulesMarked << " kernel modules marked loaded" << std::endl;
    return modulesMarked != 0u;
}


ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
{
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModuleBuffer(guestAddress, arguments, argumentSize);
}

bool PS2Runtime::stopIopModule(int32_t moduleId, int32_t *result)
{
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->stopModule(moduleId, result);
}

ps2x::iop::RpcAbi PS2Runtime::selectIopRpcAbi(const ps2x::iop::RpcAbiRequest &request) const
{
    return m_iopSubsystem->selectRpcAbi(request);
}

bool PS2Runtime::canBindIopRpc(uint32_t sid) const noexcept
{
    return m_iopSubsystem->canBindRpc(sid);
}

static std::atomic<uint32_t> s_dbcStatusTableAddr{0u};

ps2x::iop::RpcResult PS2Runtime::handleIopRpc(uint8_t *rdram, R5900Context *ctx, ps2x::iop::RpcRequest request)
{
    if (request.sid == 0x80001300u && request.function == 0x80001301u &&
        request.send.size >= 48u && request.send.address != 0u && rdram != nullptr)
    {
        const uint32_t phys = request.send.address & 0x1FFFFFFFu;
        if (phys + 48u <= PS2_RAM_SIZE)
        {
            uint32_t words[12]{};
            std::memcpy(words, rdram + phys, sizeof(words));
            if (words[0] == 3u && words[1] == 1u && words[10] != 0u && words[11] != 0u)
            {
                std::lock_guard<std::mutex> lock(m_dbcPad2Mutex);
                bool found = false;
                for (auto &sock : m_dbcPad2Sockets)
                {
                    if (sock.buf1 == words[10])
                    {
                        sock.port = words[2];
                        sock.buf2 = words[11];
                        found = true;
                        break;
                    }
                }
                if (!found)
                {
                    m_dbcPad2Sockets.push_back({words[2], words[10], words[11], 0u});
                }
                if (words[2] == 0u)
                {
                    const uint32_t tbl = s_dbcStatusTableAddr.load(std::memory_order_acquire);
                    const uint32_t tblPhys = tbl & 0x1FFFFFFFu;
                    if (tbl != 0u && tblPhys + 4u <= PS2_RAM_SIZE)
                    {
                        const uint32_t connected = 1u;
                        std::memcpy(rdram + tblPhys, &connected, sizeof(connected));
                    }
                }
                static const bool tracePad2 = std::getenv("PS2X_TRACE_PAD2") != nullptr;
                if (tracePad2)
                {
                    std::fprintf(stderr, "[pad2:dbc] registered port=%u buf1=0x%08x buf2=0x%08x\n",
                                 words[2], words[10], words[11]);
                }
            }
        }
    }
    if (request.sid == 0x80001300u && request.function == 0x80001303u &&
        request.send.size >= 4u && request.send.address != 0u &&
        request.receive.size >= 8u && request.receive.address != 0u && rdram != nullptr)
    {
        const uint32_t sendPhys = request.send.address & 0x1FFFFFFFu;
        const uint32_t recvPhys = request.receive.address & 0x1FFFFFFFu;
        const uint32_t zeroLen = std::min<uint32_t>(request.receive.size, 0x90u);
        if (sendPhys + 4u <= PS2_RAM_SIZE && recvPhys + zeroLen <= PS2_RAM_SIZE)
        {
            uint32_t sock = 0u;
            std::memcpy(&sock, rdram + sendPhys, sizeof(sock));
            std::memset(rdram + recvPhys, 0, zeroLen);
            const int32_t replyStatus = (sock == 0u) ? 0 : -12;
            std::memcpy(rdram + recvPhys + 4u, &replyStatus, sizeof(replyStatus));
            ps2x::iop::RpcResult res{};
            res.handled = true;
            res.resultAddress = request.receive.address;
            res.signalNowaitCompletion = true;
            res.signalCompletion = true;
            return res;
        }
    }
    if (request.sid == 0x80001300u && request.function == 0x8000131Au &&
        request.send.size >= 12u && request.send.address != 0u &&
        request.receive.size >= 0x90u && request.receive.address != 0u && rdram != nullptr)
    {
        const uint32_t sendPhys = request.send.address & 0x1FFFFFFFu;
        const uint32_t recvPhys = request.receive.address & 0x1FFFFFFFu;
        if (sendPhys + 12u <= PS2_RAM_SIZE && recvPhys + 0x90u <= PS2_RAM_SIZE)
        {
            uint32_t sendWords[3]{};
            std::memcpy(sendWords, rdram + sendPhys, sizeof(sendWords));
            if (sendWords[1] == 0x0101800Cu)
            {
                std::memset(rdram + recvPhys, 0, 0x90u);
                const uint32_t outLen = 1u;
                const uint8_t state = (sendWords[0] == 0u) ? 1u : 0u;
                const int32_t status = 0;
                std::memcpy(rdram + recvPhys + 0x08u, &outLen, sizeof(outLen));
                rdram[recvPhys + 0x0Cu] = state;
                std::memcpy(rdram + recvPhys + 0x8Cu, &status, sizeof(status));
                ps2x::iop::RpcResult res{};
                res.handled = true;
                res.resultAddress = request.receive.address;
                res.signalNowaitCompletion = true;
                res.signalCompletion = true;
                return res;
            }
            else if (sendWords[1] == 0x01038002u)
            {
                std::memset(rdram + recvPhys, 0, 0x90u);
                const uint32_t outLen = 0u;
                const int32_t status = (sendWords[0] == 0u) ? 0 : -12;
                std::memcpy(rdram + recvPhys + 0x08u, &outLen, sizeof(outLen));
                std::memcpy(rdram + recvPhys + 0x8Cu, &status, sizeof(status));
                ps2x::iop::RpcResult res{};
                res.handled = true;
                res.resultAddress = request.receive.address;
                res.signalNowaitCompletion = true;
                res.signalCompletion = true;
                return res;
            }
        }
    }
    if (request.sid == 0x80001300u && request.function == 0x80001304u &&
        request.send.size >= 8u && request.send.address != 0u && rdram != nullptr)
    {
        const uint32_t sendPhys = request.send.address & 0x1FFFFFFFu;
        if (sendPhys + 8u <= PS2_RAM_SIZE)
        {
            uint32_t sendWords[2]{};
            std::memcpy(sendWords, rdram + sendPhys, sizeof(sendWords));
            if (sendWords[1] != 0u)
            {
                s_dbcStatusTableAddr.store(sendWords[1], std::memory_order_release);
                const uint32_t tablePhys = sendWords[1] & 0x1FFFFFFFu;
                if (tablePhys + 4u <= PS2_RAM_SIZE)
                {
                    const uint32_t connected = 1u;
                    std::memcpy(rdram + tablePhys, &connected, sizeof(connected));
                }
            }
        }
    }
    auto scope = m_iopHost->enterCall(ctx, rdram);
    request.callToken = scope.token();
    return m_iopSubsystem->handleRpc(request);
}

void PS2Runtime::notifyIopSifTransfer(uint8_t *rdram, const ps2x::iop::SifTransfer &transfer)
{
    auto scope = m_iopHost->enterCall(nullptr, rdram);
    m_iopSubsystem->onSifTransfer(transfer);
}

void PS2Runtime::advanceIopEeCycles(uint64_t eeCycles) noexcept
{
    m_iopSubsystem->runEeCycles(eeCycles);
}

void PS2Runtime::resetIop()
{
    s_dbcStatusTableAddr.store(0u, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_dbcPad2Mutex);
        m_dbcPad2Sockets.clear();
    }
    m_iopSubsystem->reset();
}

ps2x::iop::DebugSnapshot PS2Runtime::iopDebugSnapshot() const
{
    return m_iopSubsystem->debugSnapshot();
}

uint32_t PS2Runtime::allocateIopMemory(uint32_t size, uint32_t alignment)
{
    return m_iopSubsystem ? m_iopSubsystem->allocateMemory(size, alignment) : 0u;
}

bool PS2Runtime::freeIopMemory(uint32_t address)
{
    return m_iopSubsystem && m_iopSubsystem->freeMemory(address);
}

bool PS2Runtime::readIopMemory(uint32_t address, void *destination, size_t size) const
{
    return m_iopSubsystem && m_iopSubsystem->readMemory(address, destination, size);
}

bool PS2Runtime::writeIopMemory(uint32_t address, const void *source, size_t size)
{
    return m_iopSubsystem && m_iopSubsystem->writeMemory(address, source, size);
}

bool PS2Runtime::zeroIopMemory(uint32_t address, size_t size)
{
    return m_iopSubsystem && m_iopSubsystem->zeroMemory(address, size);
}

bool PS2Runtime::isIopMemoryRange(uint32_t address, size_t size) const
{
    return m_iopSubsystem && m_iopSubsystem->isMemoryRange(address, size);
}

static std::atomic<uint64_t> s_perfGifUs{0u};
static std::atomic<uint64_t> s_perfVu1Us{0u};

R5900Context *PS2Runtime::vu1CallerContext()
{
    if (m_memory.onVu1Worker())
        return nullptr;
    R5900Context *context = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
    return context ? context : &m_cpuContext;
}

bool PS2Runtime::syncCoreSubsystems()
{
    uint8_t *const rdram = m_memory.getRDRAM();
    uint8_t *const gsVram = m_memory.getGSVRAM();
    if (!rdram || !gsVram)
    {
        return false;
    }

    if (m_boundRdram == rdram && m_boundGSVram == gsVram)
    {
        return true;
    }

    m_gs.init(gsVram, static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &m_memory.gs());
    m_gifArbiter.setProcessPacketFn([this](const uint8_t *data, uint32_t size)
                                    {
                                        const auto t0 = std::chrono::steady_clock::now();
                                        m_gs.processGIFPacket(data, size);
                                        const auto dtUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                                              std::chrono::steady_clock::now() - t0)
                                                              .count();
                                        s_perfGifUs.fetch_add(static_cast<uint64_t>(dtUs), std::memory_order_relaxed);
                                    });
    m_gifArbiter.setGsThreaded(gsThreadEnabled() && vuGsThreadEnabled());
    m_memory.setGifArbiter(&m_gifArbiter);
    m_memory.setVu1FbrstProvider([this]
                                 {
                                     const R5900Context *context = vu1CallerContext();
                                     return context ? context->vu0_fbrst : 0u; });
    m_memory.setVu1MscalCallback([this](uint32_t startPC, uint32_t top, uint32_t itop)
                                 {
                                     R5900Context *cpuContext = vu1CallerContext();
                                     m_vu1.state().dBitEnabled =
                                         cpuContext && (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
                                     m_vu1.state().tBitEnabled =
                                         cpuContext && (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
                                     const auto t0 = std::chrono::steady_clock::now();
                                     const Vu1Call mscalCall = [&](VU1Interpreter &vu, uint8_t *data)
                                     {
                                         vu.execute(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                    data, PS2_VU1_DATA_SIZE,
                                                    m_gs, &m_memory, startPC, top, itop, 1048576u);
                                     };
                                     m_vu1.setFastTiming(vu1FastTimingEnabled());
                                     m_vu1.setFlagShortcut(vu1FlagShortcutEnabled());
                                     m_vu1.setDoubleFlags(vu1DoubleFlagsEnabled());
                                     m_vu1.setSimdFlags(vu1SimdFlagsEnabled());
                                     m_vu1.setLazyFlags(vu1LazyFlagsEnabled());
                                     m_vu1.setSkipUnreadFlags(vu1SkipUnreadFlagsEnabled());
                                     m_vu1.setLeanReset(vu1LeanResetEnabled());
                                     m_vu1.setClipPassThrough(vu1GpuClipEnabled());
                                     m_vu1.setNativeVertices(vu1NativeVerticesEnabled());
                                     m_vu1.setGpuVertices(vu1GpuVerticesEnabled());
                                     m_vu1.setGpuPasses(vu1GpuPassesEnabled());
                                     m_vu1.setCompiled(vu1AotEnabled());
                                     if (vu1FastCheckEnabled() || vu1AotCheckEnabled())
                                         runVu1WithFastCheck(m_vu1, m_memory.getVU1Data(), PS2_VU1_DATA_SIZE, mscalCall);
                                     else
                                         mscalCall(m_vu1, m_memory.getVU1Data());
                                     const auto dtUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                                           std::chrono::steady_clock::now() - t0)
                                                           .count();
                                     s_perfVu1Us.fetch_add(static_cast<uint64_t>(dtUs), std::memory_order_relaxed);
                                     if (cpuContext)
                                         cpuContext->vu0_vpu_stat =
                                             (cpuContext->vu0_vpu_stat & ~0x0600u) |
                                             (m_vu1.state().stoppedByD ? 0x0200u : 0u) |
                                             (m_vu1.state().stoppedByT ? 0x0400u : 0u); });
    m_memory.setVu1MscntCallback([this](uint32_t top, uint32_t itop)
                                 {
                                     R5900Context *cpuContext = vu1CallerContext();
                                     m_vu1.state().dBitEnabled =
                                         cpuContext && (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
                                     m_vu1.state().tBitEnabled =
                                         cpuContext && (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
                                     const auto t0 = std::chrono::steady_clock::now();
                                     const Vu1Call mscntCall = [&](VU1Interpreter &vu, uint8_t *data)
                                     {
                                         vu.resume(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                   data, PS2_VU1_DATA_SIZE,
                                                   m_gs, &m_memory, top, itop, 1048576u);
                                     };
                                     m_vu1.setFastTiming(vu1FastTimingEnabled());
                                     m_vu1.setFlagShortcut(vu1FlagShortcutEnabled());
                                     m_vu1.setDoubleFlags(vu1DoubleFlagsEnabled());
                                     m_vu1.setSimdFlags(vu1SimdFlagsEnabled());
                                     m_vu1.setLazyFlags(vu1LazyFlagsEnabled());
                                     m_vu1.setSkipUnreadFlags(vu1SkipUnreadFlagsEnabled());
                                     m_vu1.setLeanReset(vu1LeanResetEnabled());
                                     m_vu1.setClipPassThrough(vu1GpuClipEnabled());
                                     m_vu1.setNativeVertices(vu1NativeVerticesEnabled());
                                     m_vu1.setGpuVertices(vu1GpuVerticesEnabled());
                                     m_vu1.setGpuPasses(vu1GpuPassesEnabled());
                                     m_vu1.setCompiled(vu1AotEnabled());
                                     if (vu1FastCheckEnabled() || vu1AotCheckEnabled())
                                         runVu1WithFastCheck(m_vu1, m_memory.getVU1Data(), PS2_VU1_DATA_SIZE, mscntCall);
                                     else
                                         mscntCall(m_vu1, m_memory.getVU1Data());
                                     const auto dtUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                                           std::chrono::steady_clock::now() - t0)
                                                           .count();
                                     s_perfVu1Us.fetch_add(static_cast<uint64_t>(dtUs), std::memory_order_relaxed);
                                     if (cpuContext)
                                         cpuContext->vu0_vpu_stat =
                                             (cpuContext->vu0_vpu_stat & ~0x0600u) |
                                             (m_vu1.state().stoppedByD ? 0x0200u : 0u) |
                                             (m_vu1.state().stoppedByT ? 0x0400u : 0u); });
    extern void ps2Vif0SetCallbacks(std::function<void(uint32_t, uint32_t)> onMscal,
                                    std::function<void(uint32_t)> onMscnt);
    ps2Vif0SetCallbacks(
        [this](uint32_t startPC, uint32_t itop)
        {
            uint8_t *const vu0Code = m_memory.getVU0Code();
            uint8_t *const vu0Data = m_memory.getVU0Data();
            const uint32_t alignedPC = startPC & ~0x7u;
            if (!vu0Code || !vu0Data || alignedPC + 8u > PS2_VU0_CODE_SIZE)
            {
                return;
            }
            R5900Context *cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
            if (!cpuContext)
            {
                cpuContext = &m_cpuContext;
            }
            configureVu0(m_vu0);
            copyVu0ContextToState(cpuContext, m_vu0.state());
            runVu0Program(m_vu0, vu0Data, PS2_VU0_DATA_SIZE, alignedPC,
                          [&](VU1Interpreter &vu, uint8_t *data)
                          {
                              vu.execute(vu0Code, PS2_VU0_CODE_SIZE, data, PS2_VU0_DATA_SIZE,
                                         m_gs, &m_memory, alignedPC, 0u, itop, 1048576u);
                          });
            copyVu0StateToContext(m_vu0.state(), cpuContext);
        },
        [this](uint32_t itop)
        {
            uint8_t *const vu0Code = m_memory.getVU0Code();
            uint8_t *const vu0Data = m_memory.getVU0Data();
            if (!vu0Code || !vu0Data)
            {
                return;
            }
            R5900Context *cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
            if (!cpuContext)
            {
                cpuContext = &m_cpuContext;
            }
            configureVu0(m_vu0);
            copyVu0ContextToState(cpuContext, m_vu0.state());
            runVu0Program(m_vu0, vu0Data, PS2_VU0_DATA_SIZE, m_vu0.state().pc,
                          [&](VU1Interpreter &vu, uint8_t *data)
                          {
                              vu.resume(vu0Code, PS2_VU0_CODE_SIZE, data, PS2_VU0_DATA_SIZE,
                                        m_gs, &m_memory, 0u, itop, 1048576u);
                          });
            copyVu0StateToContext(m_vu0.state(), cpuContext);
        });
    resetIop();
    m_vu0.reset();
    m_vu1.reset();

    m_boundRdram = rdram;
    m_boundGSVram = gsVram;
    return true;
}

bool PS2Runtime::initialize(const char *title)
{
    try
    {
        if (!m_memory.initialize())
        {
            std::cerr << "Failed to initialize PS2 memory" << std::endl;
            return false;
        }

        if (!syncCoreSubsystems())
        {
            std::cerr << "Failed to bind runtime core subsystems" << std::endl;
            return false;
        }
#if defined(PLATFORM_VITA)
        InitWindow(HOST_WINDOW_WIDTH, HOST_WINDOW_HEIGHT, title); // raylib vita does not support audio
        SetExitKey(KEY_NULL);
#else
        const bool headless = std::getenv("PS2X_HEADLESS") != nullptr;
        // A hidden window cannot be closed, so SIGTERM ends the run cleanly.
        if (headless)
            std::signal(SIGTERM, [](int) { g_hostQuitSignal = 1; });
        SetConfigFlags(FLAG_WINDOW_RESIZABLE | (headless ? FLAG_WINDOW_HIDDEN : 0u));
        // PS2X_WIDESCREEN opens a 16:9 window so the picture has no bars.
        const int windowWidth = ps2_widescreen::requested(std::getenv("PS2X_WIDESCREEN"))
                                    ? HOST_WINDOW_HEIGHT * 16 / 9
                                    : HOST_WINDOW_WIDTH;
        InitWindow(windowWidth, HOST_WINDOW_HEIGHT, title);
        SetExitKey(KEY_NULL);
        const std::string padMappings = ps2_gamepad::mappingText(std::getenv("SDL_GAMECONTROLLERCONFIG"));
        if (SetGamepadMappings(padMappings.c_str()) == 0)
            std::cerr << "[gamepad] GLFW rejected mappings '" << padMappings
                      << "', expected SDL gamecontrollerdb lines" << std::endl;
        // PS2X_AUDIO=0 and headless runs open no sound device.
        const char *const audioKey = std::getenv("PS2X_AUDIO");
        const bool audioOff = audioKey != nullptr && std::strcmp(audioKey, "0") == 0;
        if (!headless && !audioOff)
        {
            InitAudioDevice();
            m_audioBackend.setAudioReady(IsAudioDeviceReady());
            m_audioBackend.startSpu2Stream();
        }
#endif
        try
        {
            if (const char *padScriptText = std::getenv("PS2X_PAD_SCRIPT"))
                g_padScript.emplace(padScriptText);
        }
        catch (const std::invalid_argument &error)
        {
            std::cerr << error.what() << std::endl;
            return false;
        }
        if (const char *wavPath = std::getenv("PS2X_DUMP_AUDIO_WAV"); wavPath != nullptr && *wavPath != '\0')
        {
            try
            {
                const uint32_t seconds = Spu2WavDump::parseSeconds(std::getenv("PS2X_DUMP_AUDIO_WAV_SECONDS"));
                m_audioBackend.spu2Output().startWavDump(wavPath, seconds);
            }
            catch (const std::exception &error)
            {
                std::cerr << error.what() << std::endl;
                return false;
            }
        }
        // Parsed at start-up so a typo stops the run at once.
        try
        {
            g_targetFps = ps2_target_fps::parse(std::getenv("PS2X_TARGET_FPS"));
        }
        catch (const std::invalid_argument &error)
        {
            std::cerr << error.what() << std::endl;
            return false;
        }
        SetTargetFPS(60);
        if (m_debugUiInitCallback)
        {
            m_debugUiInitCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = true;
        }

        return true;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Failed to initialize PS2 runtime: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "Failed to initialize PS2 runtime: unknown exception" << std::endl;
    }

    return false;
}

namespace
{
    // PS2X_TRACE_CALL_RING: the boot thread ends by calling exit(), which the
    // recompiled dispatcher never sees as a call, so the ring is dumped by the
    // frame loop once the guest has stopped making progress.
    struct GuestCallRecord
    {
        uint32_t source;
        uint32_t target;
        uint32_t ra;
        uint32_t sp;
        int kind;
    };
    constexpr uint32_t kGuestCallRingCapacity = 4096u;
    std::array<GuestCallRecord, kGuestCallRingCapacity> g_guestCallRing{};
    uint32_t g_guestCallRingIndex = 0u;
    bool g_guestCallRingDumped = false;
    bool g_guestCallRingEnabled = false;

    void recordGuestCall(uint32_t sourcePc, uint32_t targetPc, uint32_t ra, uint32_t sp, int kind)
    {
        g_guestCallRing[g_guestCallRingIndex % kGuestCallRingCapacity] = {sourcePc, targetPc, ra, sp, kind};
        ++g_guestCallRingIndex;
    }

    void dumpGuestCallRing(const char *reason)
    {
        if (!g_guestCallRingEnabled || g_guestCallRingDumped)
        {
            return;
        }
        g_guestCallRingDumped = true;
        const uint32_t recorded = std::min(g_guestCallRingIndex, kGuestCallRingCapacity);
        std::cerr << "[call-ring] " << reason << ": last " << recorded << " transfers" << std::endl;
        for (uint32_t i = 0u; i < recorded; ++i)
        {
            const GuestCallRecord &rec =
                g_guestCallRing[(g_guestCallRingIndex - recorded + i) % kGuestCallRingCapacity];
            std::cerr << "[call-ring] 0x" << std::hex << rec.source << " -> 0x" << rec.target
                      << " ra=0x" << rec.ra << " sp=0x" << rec.sp << std::dec
                      << " kind=" << rec.kind << std::endl;
        }
    }

    // PS2X_TRACE_CALL_HIST: aggregate caller->callee counts over the whole run
    // so the boot's shape is visible even when the trailing loop varies.
    std::unordered_map<uint64_t, uint32_t> g_guestCallHistogram;
    bool g_guestCallHistogramEnabled = false;
    bool g_guestCallHistogramDumped = false;

    void recordGuestCallHistogram(uint32_t sourcePc, uint32_t targetPc)
    {
        ++g_guestCallHistogram[(static_cast<uint64_t>(sourcePc) << 32) | targetPc];
    }

    void dumpGuestCallHistogram(const char *reason)
    {
        if (!g_guestCallHistogramEnabled || g_guestCallHistogramDumped)
        {
            return;
        }
        g_guestCallHistogramDumped = true;
        std::vector<std::pair<uint64_t, uint32_t>> pairs(g_guestCallHistogram.begin(),
                                                         g_guestCallHistogram.end());
        std::sort(pairs.begin(), pairs.end(),
                  [](const auto &lhs, const auto &rhs) { return lhs.second > rhs.second; });
        std::cerr << "[call-hist] " << reason << ": " << pairs.size() << " distinct edges" << std::endl;
        const size_t limit = std::min<size_t>(pairs.size(), 120u);
        for (size_t i = 0u; i < limit; ++i)
        {
            std::cerr << "[call-hist] " << pairs[i].second << "x 0x" << std::hex
                      << static_cast<uint32_t>(pairs[i].first >> 32) << " -> 0x"
                      << static_cast<uint32_t>(pairs[i].first & 0xFFFFFFFFu) << std::dec << std::endl;
        }
    }

    // PS2X_SKIP_LOADER cut: the retail loader waits on a hardware work queue
    // this runtime does not implement. Jump to the engine entry instead; the
    // ELF loader already placed the plaintext overlay in RAM.
    void skipLoaderHandoff(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        ctx->pc = 0x001F6F40u;
    }

    // PS2X_PROBE_LOAD_INIT: wrap the loader's queue init and the libcdvd bind
    // so the pool state at each step is visible without touching guest code.
    PS2Runtime::RecompiledFunction g_queueInitBody = nullptr;
    PS2Runtime::RecompiledFunction g_bindBody = nullptr;

    uint32_t guestWord(uint8_t *rdram, uint32_t address)
    {
        return *reinterpret_cast<uint32_t *>(rdram + address);
    }

    void probeQueueInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        std::cout << "[probe] queue-init enter guard=0x" << std::hex
                  << guestWord(rdram, 0x007EEE30u)
                  << " poolHead=0x" << guestWord(rdram, 0x0090D2C4u)
                  << " poolCount=0x" << guestWord(rdram, 0x0090D2C8u) << std::dec << std::endl;
        if (g_queueInitBody)
        {
            g_queueInitBody(rdram, ctx, runtime);
        }
        std::cout << "[probe] queue-init exit guard=0x" << std::hex
                  << guestWord(rdram, 0x007EEE30u)
                  << " poolHead=0x" << guestWord(rdram, 0x0090D2C4u)
                  << " poolCount=0x" << guestWord(rdram, 0x0090D2C8u)
                  << " pc=0x" << ctx->pc << std::dec << std::endl;
    }

    void probeBind(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        std::cout << "[probe] bind enter sid=0x" << std::hex << GPR_U32(ctx, 5)
                  << " guard=0x" << guestWord(rdram, 0x007EEE30u)
                  << " poolHead=0x" << guestWord(rdram, 0x0090D2C4u)
                  << " poolCount=0x" << guestWord(rdram, 0x0090D2C8u) << std::dec << std::endl;
        if (g_bindBody)
        {
            g_bindBody(rdram, ctx, runtime);
        }
        std::cout << "[probe] bind exit v0=0x" << std::hex << GPR_U32(ctx, 2)
                  << " pc=0x" << ctx->pc << std::dec << std::endl;
    }

    // PS2X_PROBE_S0: the boot branch at 0x183224 needs s0 != 0, and s0 only ever
    // takes a call's return value here. Log both lookups with their arguments.
    PS2Runtime::RecompiledFunction g_lookupBody = nullptr;
    PS2Runtime::RecompiledFunction g_tableBody = nullptr;

    void probeLookup(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t firstArgument = GPR_U32(ctx, 4);
        const uint32_t secondArgument = GPR_U32(ctx, 5);
        const uint32_t caller = GPR_U32(ctx, 31);
        if (g_lookupBody)
        {
            g_lookupBody(rdram, ctx, runtime);
        }
        std::cout << "[probe] lookup a0=0x" << std::hex << firstArgument
                  << " a1=0x" << secondArgument << " ra=0x" << caller
                  << " -> v0=0x" << GPR_U32(ctx, 2) << std::dec << std::endl;
    }

    void probeTable(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t firstArgument = GPR_U32(ctx, 4);
        const uint32_t caller = GPR_U32(ctx, 31);
        if (g_tableBody)
        {
            g_tableBody(rdram, ctx, runtime);
        }
        static const bool tracePad2Probe = std::getenv("PS2X_TRACE_PAD2") != nullptr;
        if (tracePad2Probe && caller == 0x2fa374u && rdram != nullptr)
        {
            static uint32_t padProbeCount = 0u;
            if (padProbeCount++ < 5u)
            {
                uint32_t dbcTable0 = 0u;
                std::memcpy(&dbcTable0, rdram + 0x915740u, sizeof(dbcTable0));
                uint32_t sock0[5]{};
                std::memcpy(sock0, rdram + 0x9348C0u, sizeof(sock0));
                uint32_t b0 = 0u, ok = 0u, seq1 = 0u, seq2 = 0u;
                if (sock0[4] != 0u && (sock0[4] & 0x1FFFFFFFu) + 0x100u <= PS2_RAM_SIZE)
                {
                    const uint32_t p = sock0[4] & 0x1FFFFFFFu;
                    b0 = rdram[p];
                    std::memcpy(&ok, rdram + p + 4u, sizeof(ok));
                    std::memcpy(&seq1, rdram + p + 0x7Cu, sizeof(seq1));
                    std::memcpy(&seq2, rdram + p + 0xFCu, sizeof(seq2));
                }
                std::fprintf(stderr,
                             "[pad2:probe] dbc0=0x%x sock0=(0x%x,0x%x,0x%x,0x%x,0x%x) b0=%u ok=%u seq=(%u,%u) -> v0=0x%x\n",
                             dbcTable0, sock0[0], sock0[1], sock0[2], sock0[3], sock0[4],
                             b0, ok, seq1, seq2, GPR_U32(ctx, 2));
            }
        }
        std::cout << "[probe] table a0=0x" << std::hex << firstArgument
                  << " ra=0x" << caller << " -> v0=0x" << GPR_U32(ctx, 2)
                  << std::dec << std::endl;
    }

    void socomSkipMpegGetPicture(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t mp = GPR_U32(ctx, 4);
        uint32_t inner = 0u;
        if (rdram != nullptr && mp != 0u && (mp & 0x1FFFFFFFu) + 0x44u <= PS2_RAM_SIZE)
        {
            const uint32_t mpPhys = mp & 0x1FFFFFFFu;
            const uint32_t width = 640u;
            const uint32_t height = 448u;
            const uint32_t frameCount = 1u;
            std::memcpy(rdram + mpPhys + 0x00u, &width, sizeof(width));
            std::memcpy(rdram + mpPhys + 0x04u, &height, sizeof(height));
            std::memcpy(rdram + mpPhys + 0x08u, &frameCount, sizeof(frameCount));
            std::memcpy(&inner, rdram + mpPhys + 0x40u, sizeof(inner));
            if (inner != 0u && (inner & 0x1FFFFFFFu) + 4u <= PS2_RAM_SIZE)
            {
                const uint32_t isEnd = 1u;
                std::memcpy(rdram + (inner & 0x1FFFFFFFu), &isEnd, sizeof(isEnd));
            }
        }
        static uint32_t skipLogCount = 0u;
        if (skipLogCount++ < 4u)
        {
            std::fprintf(stderr, "[mpeg:skip] mp=0x%08x inner=0x%08x -> isEnd=1\n", mp, inner);
        }
        SET_GPR_S32(ctx, 2, 0);
        ctx->pc = GPR_U32(ctx, 31);
    }

    PS2Runtime::RecompiledFunction g_findObj37c050Body = nullptr;
    // Tracks all non-local unwinds (checkpoints, yields, and tail-jumps) so
    // recursive ancestors never confuse an unwind target equal to entryPc
    // with a stub return.
    thread_local uint64_t g_checkpointYieldEpoch = 0u;

    void probeFindObj37c050(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t a0 = GPR_U32(ctx, 4);
        const uint32_t a1 = GPR_U32(ctx, 5);
        const uint32_t ra = GPR_U32(ctx, 31);
        uint32_t key = 0u;
        if (rdram != nullptr && a1 != 0u && (a1 & 0x1FFFFFFFu) + 4u <= PS2_RAM_SIZE)
        {
            std::memcpy(&key, rdram + (a1 & 0x1FFFFFFFu), sizeof(key));
        }
        if (g_findObj37c050Body)
        {
            g_findObj37c050Body(rdram, ctx, runtime);
        }
        const uint32_t v0 = GPR_U32(ctx, 2);
        if (rdram != nullptr && v0 != 0u && (v0 & 0x1FFFFFFFu) + 0xA0u <= PS2_RAM_SIZE)
        {
            const uint32_t p = v0 & 0x1FFFFFFFu;
            uint32_t vtbl = 0u, id = 0u, f98 = 0u, f9c = 0u;
            std::memcpy(&vtbl, rdram + p + 0x00u, sizeof(vtbl));
            std::memcpy(&id, rdram + p + 0x04u, sizeof(id));
            std::memcpy(&f98, rdram + p + 0x98u, sizeof(f98));
            std::memcpy(&f9c, rdram + p + 0x9Cu, sizeof(f9c));
            static uint32_t probeCount = 0u;
            if ((vtbl < 0x00600000u || vtbl >= 0x00800000u || ra == 0x510098u || ra == 0x2d9400u) &&
                probeCount++ < 32u)
            {
                std::fprintf(stderr,
                             "[probe:37c050] ra=0x%08x a0=0x%08x a1=0x%08x key=0x%08x -> v0=0x%08x vtbl=0x%08x id=0x%08x f98=0x%08x f9c=0x%08x\n",
                             ra, a0, a1, key, v0, vtbl, id, f98, f9c);
            }
        }
    }

    // PS2X_PROBE_S0: the engine jump at 0x183224 needs s0 != 0, and s0 comes from
    // 0x183430 via 0x1833F4. Wrap the gate and the extractor it calls so the
    // failing step is visible.
    PS2Runtime::RecompiledFunction g_gateBody = nullptr;
    PS2Runtime::RecompiledFunction g_extractBody = nullptr;
    PS2Runtime::RecompiledFunction g_branchBody = nullptr;
    PS2Runtime::RecompiledFunction g_dnasBody = nullptr;
    PS2Runtime::RecompiledFunction g_tailBody = nullptr;
    PS2Runtime::RecompiledFunction g_openBody = nullptr;
    PS2Runtime::RecompiledFunction g_iomanXBody = nullptr;

    void probeGate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_gateBody)
        {
            g_gateBody(rdram, ctx, runtime);
        }
        std::cout << "[probe] gate 0x183430 -> v0=0x" << std::hex << GPR_U32(ctx, 2)
                  << std::dec << std::endl;
    }

    void probeExtract(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t namePointer = GPR_U32(ctx, 4);
        const uint32_t descriptor = GPR_U32(ctx, 5);
        std::cout << "[probe] extract-ENTER ra=0x" << std::hex << GPR_U32(ctx, 31) << std::dec << std::endl;
        if (g_extractBody)
        {
            g_extractBody(rdram, ctx, runtime);
        }
        // The gate reads v0 next; print both the raw and the 32-bit truncation.
        std::cerr << "[probe] extract-v0-64=0x" << std::hex << GPR_U64(ctx, 2) << std::dec << std::endl;
        std::cout << "[probe] extract 0x183BF0 name=0x" << std::hex << namePointer
                  << " desc=0x" << descriptor << " -> v0=0x" << GPR_U32(ctx, 2)
                  << std::dec << std::endl;
    }

    void probeBeforeBranch(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_branchBody)
        {
            g_branchBody(rdram, ctx, runtime);
        }
        std::cout << "[probe] pre-branch s0=0x" << std::hex << GPR_U32(ctx, 16)
                  << " v0=0x" << GPR_U32(ctx, 2) << std::dec << std::endl;
    }

    void probeDnas(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        std::cout << "[probe] dnas 0x19E400 a0=0x" << std::hex << GPR_U32(ctx, 4)
                  << " ra=0x" << GPR_U32(ctx, 31) << std::dec << std::endl;
        if (g_dnasBody)
        {
            g_dnasBody(rdram, ctx, runtime);
        }
    }

    void probeTail(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        std::cout << "[probe] tail 0x1F65E0 a0=0x" << std::hex << GPR_U32(ctx, 4)
                  << " a1=0x" << GPR_U32(ctx, 5) << " ra=0x" << GPR_U32(ctx, 31)
                  << std::dec << std::endl;
        if (g_tailBody)
        {
            g_tailBody(rdram, ctx, runtime);
        }
    }

    void probeOpen(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t pathAddress = GPR_U32(ctx, 4);
        std::string path;
        if (rdram != nullptr)
        {
            for (uint32_t offset = 0; offset < 160u; ++offset)
            {
                const char character = static_cast<char>(rdram[pathAddress + offset]);
                if (character == '\0')
                {
                    break;
                }
                path.push_back(character);
            }
        }
        std::cout << "[probe] open path='" << path << "'" << std::endl;
        if (g_openBody)
        {
            g_openBody(rdram, ctx, runtime);
        }
    }

    void probeIomanXArgs(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t recvPointer = GPR_U32(ctx, 7);
        const uint32_t resultBase = GPR_U32(ctx, 9);
        std::cout << "[probe] iomanX args recv=0x" << std::hex << recvPointer
                  << " s4base=0x" << resultBase << std::dec << std::endl;
        if (rdram != nullptr)
        {
            // Park them in guest memory so a RAM dump can confirm them without
            // trusting a register read.
            const uint32_t probeSlot = 0x0090FF00u;
            *reinterpret_cast<uint32_t *>(rdram + probeSlot) = recvPointer;
            *reinterpret_cast<uint32_t *>(rdram + probeSlot + 4u) = resultBase;
        }
        if (g_iomanXBody)
        {
            g_iomanXBody(rdram, ctx, runtime);
        }
    }

    // 0x1F65E0 is a runtime-filled placeholder in the retail image too: the
    // bytes are `jr ra` + `addiu $zero,$zero,4`, so it returns the incoming v0.
    // The gate skips the S3CORE extraction when that value is nonzero.
    void stubReturnZero(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        SET_GPR_U32(ctx, 2, 0u);
        ctx->pc = GPR_U32(ctx, 31);
    }

    // id5 (0x1F65E8): consulta de membro - escreve o size (s4) no
    // ponteiro-out (a2) e devolve 0. O seguinte `lw a1, 0x68(sp)` do
    // extrator le exatamente este out na volta.
    void stubOverlayQuerySize(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t outPointer = GPR_U32(ctx, 6);
        const uint32_t memberSize = GPR_U32(ctx, 20); // s4
        if (rdram != nullptr && outPointer != 0u && outPointer + 4u <= PS2_RAM_SIZE)
        {
            std::memcpy(rdram + outPointer, &memberSize, sizeof(memberSize));
        }
        SET_GPR_U32(ctx, 2, 0u);
        ctx->pc = GPR_U32(ctx, 31);
    }

    // id6 (0x1F65F0): leitura do membro - "blez v0 = falha", entao o
    // sucesso e uma contagem > 0; devolve o size que o fluxo carrega
    // (s4) e, se ele zerar, 1 (o minimo positivo).
    void stubOverlayReadCount(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t memberSize = GPR_U32(ctx, 20);
        SET_GPR_U32(ctx, 2, memberSize != 0u ? memberSize : 1u);
        ctx->pc = GPR_U32(ctx, 31);
    }

    void installLoaderProbes(PS2Runtime &runtime)
    {
        g_queueInitBody = runtime.lookupFunction(0x00188560u);
        g_bindBody = runtime.lookupFunction(0x00188D08u);
        runtime.replaceFunction(0x00188560u, &probeQueueInit);
        runtime.replaceFunction(0x00188D08u, &probeBind);
        std::cout << "[probe] loader queue-init and bind wrapped" << std::endl;
    }

    // PS2X_PROBE_WAIT: log the object whose busy flag the engine spins on.
    PS2Runtime::RecompiledFunction g_waitBody = nullptr;
    bool g_waitLogged = false;

    void probeWaitObject(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!g_waitLogged)
        {
            g_waitLogged = true;
            const uint32_t object = GPR_U32(ctx, 4);
            std::cout << "[probe] wait object=0x" << std::hex << object
                      << " busy=[obj+0xc]=0x" << guestWord(rdram, object + 0xCu)
                      << " deci2Handle=0x" << guestWord(rdram, 0x0090B49Cu)
                      << std::dec << std::endl;
        }
        if (g_waitBody)
        {
            g_waitBody(rdram, ctx, runtime);
        }
    }
    uint32_t g_loaderReturnRa = 0u;
    bool g_ctorsRunning = false;

    void runCtorsThenEngine(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        if (!g_ctorsRunning)
        {
            g_ctorsRunning = true;
            g_loaderReturnRa = GPR_U32(ctx, 31);
            // 0x76F620 holds the subsystem registry's first buffer pointer when
            // the overlay is intact; a different value means it was zeroed.
            const uint32_t overlayProbe = *reinterpret_cast<uint32_t *>(rdram + 0x0076F620u);
            std::cout << "[ctors] overlay probe [0x76F620]=0x" << std::hex << overlayProbe
                      << std::dec << ", running constructors" << std::endl;
            SET_GPR_U32(ctx, 31, 0x001822E0u);
            ctx->pc = 0x00183430u;
            return;
        }
        g_ctorsRunning = false;
        SET_GPR_U32(ctx, 31, g_loaderReturnRa);
        ctx->pc = 0x001F6F40u;
        std::cout << "[ctors] done, entering engine 0x1f6f40 (registry begin=0x" << std::hex
                  << guestWord(rdram, 0x0076F620u) << " end=0x" << guestWord(rdram, 0x0076F628u)
                  << std::dec << ")" << std::endl;
    }

    // PS2X_LOAD_POLL_READY cut: the loader polls a work-queue flag that only the
    // IOP/DMA would set. Report "ready" so its init runs to completion instead
    // of spinning; the pool and descriptors it builds are still real.
    void loadPollReady(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        SET_GPR_U32(ctx, 2, 1u);
        ctx->pc = GPR_U32(ctx, 31);
    }

    // PS2X_SKIP_CD_INIT cut: return success from the libcdvd init retry loop.
    // Used to test whether the constructor step alone unblocks the engine.
    void returnZero(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        SET_GPR_U32(ctx, 2, 0u);
        ctx->pc = GPR_U32(ctx, 31);
    }
}

bool PS2Runtime::loadELF(const std::string &elfPath)
{
    configureIoPathsFromElf(elfPath);

    std::ifstream file(elfPath, std::ios::binary);
    if (!file)
    {
        std::cerr << "Failed to open ELF file: " << elfPath << std::endl;
        return false;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff fileSize = file.tellg();
    if (fileSize < static_cast<std::streamoff>(sizeof(ElfHeader)))
    {
        std::cerr << "ELF file is too small: " << elfPath << std::endl;
        return false;
    }
    file.seekg(0, std::ios::beg);

    ElfHeader header{};
    if (!file.read(reinterpret_cast<char *>(&header), sizeof(header)))
    {
        std::cerr << "Failed to read ELF header from: " << elfPath << std::endl;
        return false;
    }

    if (header.magic != ELF_MAGIC)
    {
        std::cerr << "Invalid ELF magic number" << std::endl;
        return false;
    }

    if (header.elf_class != 1u || header.endianness != 1u)
    {
        std::cerr << "Unsupported ELF format (expected 32-bit little-endian)." << std::endl;
        return false;
    }

    if (header.machine != EM_MIPS || header.type != ET_EXEC)
    {
        std::cerr << "Not a MIPS executable ELF file" << std::endl;
        return false;
    }

    if (header.phnum != 0u && header.phentsize < sizeof(ProgramHeader))
    {
        std::cerr << "Unsupported ELF program-header entry size: " << header.phentsize << std::endl;
        return false;
    }

    const uint64_t programHeaderTableEnd =
        static_cast<uint64_t>(header.phoff) +
        static_cast<uint64_t>(header.phnum) * static_cast<uint64_t>(header.phentsize);
    if (programHeaderTableEnd > static_cast<uint64_t>(fileSize))
    {
        std::cerr << "ELF program-header table is out of range." << std::endl;
        return false;
    }

    m_cpuContext.pc = header.entry;

    // Boot experiments need to skip the retail loader (SCUS_975.45), which
    // copies/decrypts code into RAM and therefore cannot be statically
    // recompiled. PS2X_START_PC=0x1f6f40 enters the decrypted engine instead.
    bool startPcOverridden = false;
    if (const char *startPc = std::getenv("PS2X_START_PC"))
    {
        const unsigned long parsed = std::strtoul(startPc, nullptr, 0);
        if (parsed != 0u)
        {
            m_cpuContext.pc = static_cast<uint32_t>(parsed);
            startPcOverridden = true;
            g_startPcOverride.store(true, std::memory_order_relaxed);
            std::cout << "PS2X_START_PC override: starting at 0x" << std::hex
                      << m_cpuContext.pc << std::dec << std::endl;
        }
    }

    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);

    uint32_t maxLoadedRdramEnd = kGuestHeapDefaultBase;
    uint32_t moduleBase = std::numeric_limits<uint32_t>::max();
    uint32_t moduleEnd = 0u;
    bool loadedAnySegment = false;

    for (uint16_t i = 0; i < header.phnum; i++)
    {
        const uint64_t phOffset =
            static_cast<uint64_t>(header.phoff) +
            static_cast<uint64_t>(i) * static_cast<uint64_t>(header.phentsize);
        if (phOffset + sizeof(ProgramHeader) > static_cast<uint64_t>(fileSize))
        {
            std::cerr << "ELF program header " << i << " is out of range." << std::endl;
            return false;
        }

        ProgramHeader ph{};
        file.seekg(static_cast<std::streamoff>(phOffset), std::ios::beg);
        if (!file.read(reinterpret_cast<char *>(&ph), sizeof(ph)))
        {
            std::cerr << "Failed to read ELF program header " << i << std::endl;
            return false;
        }

        if (ph.type != PT_LOAD || ph.memsz == 0u)
        {
            continue;
        }

        if (ph.filesz > ph.memsz)
        {
            std::cerr << "ELF segment " << i << " has filesz > memsz." << std::endl;
            return false;
        }

        const uint64_t segmentFileEnd = static_cast<uint64_t>(ph.offset) + static_cast<uint64_t>(ph.filesz);
        if (segmentFileEnd > static_cast<uint64_t>(fileSize))
        {
            std::cerr << "ELF segment " << i << " exceeds file bounds." << std::endl;
            return false;
        }

        const bool scratch =
            ph.vaddr >= PS2_SCRATCHPAD_BASE &&
            ph.vaddr < (PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE);

        uint32_t physAddr = 0u;
        try
        {
            physAddr = m_memory.translateAddress(ph.vaddr);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Failed to translate ELF segment " << i
                      << " virtual address 0x" << std::hex << ph.vaddr
                      << std::dec << ": " << e.what() << std::endl;
            return false;
        }
        const uint64_t regionSize = scratch ? static_cast<uint64_t>(PS2_SCRATCHPAD_SIZE)
                                            : static_cast<uint64_t>(PS2_RAM_SIZE);
        const uint64_t segmentMemEnd = static_cast<uint64_t>(physAddr) + static_cast<uint64_t>(ph.memsz);
        if (segmentMemEnd > regionSize)
        {
            std::cerr << "ELF segment " << i << " exceeds "
                      << (scratch ? "scratchpad" : "RDRAM")
                      << " bounds (vaddr=0x" << std::hex << ph.vaddr
                      << " memsz=0x" << ph.memsz << std::dec << ")." << std::endl;
            return false;
        }

        uint8_t *destBase = scratch ? m_memory.getScratchpad() : m_memory.getRDRAM();
        if (!destBase)
        {
            std::cerr << "ELF segment " << i << " has no destination memory backing." << std::endl;
            return false;
        }

        uint8_t *dest = destBase + physAddr;
        if (ph.filesz > 0u)
        {
            file.seekg(static_cast<std::streamoff>(ph.offset), std::ios::beg);
            if (!file.read(reinterpret_cast<char *>(dest), ph.filesz))
            {
                std::cerr << "Failed to read ELF segment " << i << " payload." << std::endl;
                return false;
            }
        }

        if (ph.memsz > ph.filesz)
        {
            std::memset(dest + ph.filesz, 0, ph.memsz - ph.filesz);
        }

        RUNTIME_LOG("Loading segment: 0x" << std::hex << ph.vaddr
                                          << " - 0x" << (static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz))
                                          << " (filesz: 0x" << ph.filesz
                                          << ", memsz: 0x" << ph.memsz << ")"
                                          << std::dec << std::endl);

        if (!scratch)
        {
            maxLoadedRdramEnd = std::max(maxLoadedRdramEnd, static_cast<uint32_t>(segmentMemEnd));
        }

        if (ph.flags & 0x1u) // PF_X
        {
            const uint64_t execEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.filesz);
            if (execEnd <= std::numeric_limits<uint32_t>::max())
            {
                m_memory.registerCodeRegion(ph.vaddr, static_cast<uint32_t>(execEnd));
            }
        }

        loadedAnySegment = true;
        moduleBase = std::min(moduleBase, ph.vaddr);
        const uint64_t segmentVirtualEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz);
        const uint32_t clampedVirtualEnd =
            (segmentVirtualEnd > std::numeric_limits<uint32_t>::max())
                ? std::numeric_limits<uint32_t>::max()
                : static_cast<uint32_t>(segmentVirtualEnd);
        moduleEnd = std::max(moduleEnd, clampedVirtualEnd);
    }

    if (!loadedAnySegment)
    {
        std::cerr << "ELF contains no loadable PT_LOAD segments." << std::endl;
        return false;
    }

    if (maxLoadedRdramEnd > PS2_RAM_SIZE)
    {
        maxLoadedRdramEnd = PS2_RAM_SIZE;
    }

    const uint32_t paddedEnd = (maxLoadedRdramEnd > (PS2_RAM_SIZE - kGuestHeapSafetyPad))
                                   ? PS2_RAM_SIZE
                                   : (maxLoadedRdramEnd + kGuestHeapSafetyPad);
    const uint32_t suggestedHeapBase = alignGuestHeapValue(paddedEnd, kGuestHeapDefaultAlignment);
    {
        std::lock_guard<std::mutex> lock(m_guestHeapMutex);
        if (!m_guestHeapConfigured)
        {
            const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
            m_guestHeapSuggestedBase = std::min(suggestedHeapBase, hardLimit);
            m_guestHeapBase = m_guestHeapSuggestedBase;
            m_guestHeapEnd = m_guestHeapSuggestedBase;
            m_guestHeapLimit = hardLimit;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
        const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
        m_asyncCallbackStackFloor = std::min(std::max(hardLimit, suggestedHeapBase), PS2_RAM_SIZE);
        m_asyncCallbackStackTop = PS2_RAM_SIZE;
    }

    // Without the loader, syscall 0x3D (SetupHeap) never runs, so the heap stays
    // "unconfigured" and guestHeapLimit() falls back to the suggested *base* —
    // EndOfHeap() then returns the heap start, every allocation fails with
    // ENOMEM and the engine reboots in a loop. Configure it the way the loader
    // would have (observed: base 0x940280, hard limit 0x01F00000).
    if (startPcOverridden)
    {
        // Two allocators share RAM and must not share an address range: the
        // game's libkernl bump grows up from 0x940280, and this runtime's
        // guestMalloc (used by stubs) grows up from its base. Put the stub
        // heap in the top 3 MB and cap the guest bump there (EndOfHeap reports
        // guestHeapBase() as the boundary when PS2X_START_PC is in use).
        constexpr uint32_t kStubHeapBase = 0x01C00000u;
        configureGuestHeap(kStubHeapBase, std::min(kGuestHeapHardLimit, PS2_RAM_SIZE));
        // Seed the guest allocators exactly as the retail loader leaves them.
        // Observed by running the loader and stopping at its first missing
        // target: heap bump at 0x940280, libc arena chunk == its root sentinel
        // (0x7F2828, the "list empty" escape hatch in FUN_001d0b80), and
        // 0x7F2C40 == -1 (no 4 KB page rounding). Without this, the arena's
        // first chunk lands above the bump and every grow is refused with
        // plenty of memory free.
        if (uint8_t *ram = m_memory.getRDRAM())
        {
            *reinterpret_cast<uint32_t *>(ram + 0x007EEE14u) = 0x00940280u;
            *reinterpret_cast<uint32_t *>(ram + 0x007F2830u) = 0x007F2828u;
            *reinterpret_cast<uint32_t *>(ram + 0x007F2C40u) = 0xFFFFFFFFu;
            *reinterpret_cast<uint32_t *>(ram + 0x007F2C58u) = 0x00000000u;
            std::cout << "PS2X_START_PC override: guest allocators seeded (loader state)"
                      << std::endl;
        }

        if (const char *heapBase = std::getenv("PS2X_HEAP_BASE"))
        {
            if (uint8_t *ram = m_memory.getRDRAM())
            {
                const uint32_t base = static_cast<uint32_t>(std::strtoul(heapBase, nullptr, 0));
                *reinterpret_cast<uint32_t *>(ram + 0x007EEE14u) = base;
                std::cout << "PS2X_HEAP_BASE: guest bump pointer = 0x" << std::hex << base
                          << std::dec << std::endl;
            }
        }

        std::cout << "PS2X_START_PC override: stub heap 0x" << std::hex << kStubHeapBase
                  << "..0x" << std::min(kGuestHeapHardLimit, PS2_RAM_SIZE)
                  << " (guest bump capped there)" << std::dec << std::endl;
    }

    LoadedModule module;
    module.name = elfPath.substr(elfPath.find_last_of("/\\") + 1);
    module.baseAddress = (moduleBase == std::numeric_limits<uint32_t>::max()) ? 0x00100000u : moduleBase;
    module.size = (moduleEnd > module.baseAddress) ? static_cast<size_t>(moduleEnd - module.baseAddress) : 0u;
    module.active = true;

    m_loadedModules.push_back(module);

    uint32_t elfCrc32 = 0u;
    const bool elfCrc32Valid = computeFileCrc32(elfPath, elfCrc32);
    if (!elfCrc32Valid)
    {
        std::cerr << "[ps2xIOP] failed to compute ELF CRC32 for '" << elfPath << "'" << std::endl;
    }
    ps2x::iop::GameIdentity identity;
    identity.elfName = module.name;
    identity.entryPoint = m_cpuContext.pc;
    identity.crc32 = elfCrc32;
    std::string romError;
    if (!m_romDevice.configure(identity, &romError))
    {
        std::cerr << "[ROM0] failed to configure profile: " << romError << std::endl;
        return false;
    }

    m_iopSubsystem->reset();

    ps2_game_overrides::applyMatching(*this,
                                      elfPath,
                                      m_cpuContext.pc,
                                      elfCrc32,
                                      elfCrc32Valid);

    if (std::getenv("PS2X_SKIP_LOADER") != nullptr)
    {
        replaceFunction(0x001822E0u, &skipLoaderHandoff);
        std::cout << "PS2X_SKIP_LOADER: 0x1822e0 -> engine entry 0x1f6f40" << std::endl;
    }

    if (std::getenv("PS2X_CTORS_THEN_ENGINE") != nullptr)
    {
        replaceFunction(0x001822E0u, &runCtorsThenEngine);
        std::cout << "PS2X_CTORS_THEN_ENGINE: 0x1822e0 -> ctors 0x183430 -> 0x1f6f40" << std::endl;
    }

    if (std::getenv("PS2X_PROBE_LOAD_INIT") != nullptr)
    {
        installLoaderProbes(*this);
    }

    if (std::getenv("PS2X_NO_SKIP_FMV") == nullptr && hasFunction(0x00340208u))
    {
        replaceFunction(0x00340208u, &socomSkipMpegGetPicture);
    }

    if (std::getenv("PS2X_PROBE_37C050") != nullptr && hasFunction(0x0037C050u))
    {
        g_findObj37c050Body = lookupFunction(0x0037C050u);
        replaceFunction(0x0037C050u, &probeFindObj37c050);
    }

    if (std::getenv("PS2X_PROBE_S0") != nullptr)
    {
        g_lookupBody = lookupFunction(0x001A9BF8u);
        replaceFunction(0x001A9BF8u, &probeLookup);
        g_tableBody = lookupFunction(0x001A9DA0u);
        replaceFunction(0x001A9DA0u, &probeTable);
        g_gateBody = lookupFunction(0x00183430u);
        replaceFunction(0x00183430u, &probeGate);
        g_extractBody = lookupFunction(0x00183BF0u);
        replaceFunction(0x00183BF0u, &probeExtract);
        g_branchBody = lookupFunction(0x00194F80u);
        replaceFunction(0x00194F80u, &probeBeforeBranch);
        g_dnasBody = lookupFunction(0x0019E400u);
        replaceFunction(0x0019E400u, &probeDnas);
        g_tailBody = lookupFunction(0x001F65E0u);
        replaceFunction(0x001F65E0u, &probeTail);
        g_openBody = lookupFunction(0x0018A328u);
        replaceFunction(0x0018A328u, &probeOpen);
        g_iomanXBody = lookupFunction(0x00189790u);
        replaceFunction(0x00189790u, &probeIomanXArgs);
        // 0x1F65E0..0x1F6608 sao o trampolim de overlay do Metrowerks: a imagem
        // carrega only `jr ra; addiu $zero,N`, e o patcher de stubs (ErXsTuB,
        // 0x7EEA00) preenche em runtime com `j <router>; addiu $v1,<id>`. No
        // nosso runner os corpos compilados sao o estado nunca-gravado, e o
        // v0 de quem chamou vaza para o branch do gate/extractor. Cada um me
        // devolve "0 = sucesso / ainda nao extraido", a leitura do handler
        // de hardware para ids 0(open-like) e 5..9 (a familia SceStdio que o
        // extractor S3CORE via: see ErXsTuB record[04]).
        replaceFunction(0x001F65E0u, &stubReturnZero);
        replaceFunction(0x001F65E8u, &stubOverlayQuerySize);
        replaceFunction(0x001F65F0u, &stubOverlayReadCount);
        replaceFunction(0x001F65F8u, &stubReturnZero);
        replaceFunction(0x001F6600u, &stubReturnZero);
        replaceFunction(0x001F6610u, &stubReturnZero);
        // 0x1F6470: o passo "cdrFinalize"-like ANTES de rodar os construtores
        // no extractor. No hardware devolve 0 (o `bne v0` de 0x183CFC trata
        // != 0 como falha). O corpo real no ELF faz o malloc syscall path
        // (v0 = -5 quando o slot de syscall native falha).
        replaceFunction(0x001F6470u, &stubReturnZero);
    }

    if (std::getenv("PS2X_PROBE_WAIT") != nullptr)
    {
        g_waitBody = lookupFunction(0x001866F8u);
        replaceFunction(0x001866F8u, &probeWaitObject);
        std::cout << "[probe] wait object wrapped" << std::endl;
    }

    if (std::getenv("PS2X_LOAD_POLL_READY") != nullptr)
    {
        replaceFunction(0x00187DB8u, &loadPollReady);
        std::cout << "PS2X_LOAD_POLL_READY: 0x187db8 -> 1" << std::endl;
    }

    if (std::getenv("PS2X_SKIP_CD_INIT") != nullptr)
    {
        replaceFunction(0x00192188u, &returnZero);
        replaceFunction(0x00191F80u, &returnZero);
        replaceFunction(0x00193868u, &returnZero);
        replaceFunction(0x00188560u, &returnZero);
        std::cout << "PS2X_SKIP_CD_INIT: loader service init neutralised" << std::endl;
    }

    if (std::getenv("PS2X_SEED_STATIC_CHUNK") != nullptr)
    {
        if (uint8_t *ram = m_memory.getRDRAM())
        {
            // The subsystem registry's initial buffer lives at 0x94f2a0 and the
            // engine frees it when the vector grows. Without a chunk header the
            // free lands in size class 0, which aliases the arena's top slot.
            *reinterpret_cast<uint32_t *>(ram + 0x0094F298u) = 0u;         // prev_size
            *reinterpret_cast<uint32_t *>(ram + 0x0094F29Cu) = 0x00000129u; // 0x120 | in-use
            std::cout << "PS2X_SEED_STATIC_CHUNK: header at 0x94f298 (size 0x128)" << std::endl;
        }
    }

    RUNTIME_LOG("ELF file loaded successfully. Entry point: 0x" << std::hex << m_cpuContext.pc << std::dec);
    return true;
}

const PS2Runtime::IoPaths &PS2Runtime::getIoPaths()
{
    return runtimeIoPaths();
}

void PS2Runtime::setIoPaths(const IoPaths &paths)
{
    IoPaths normalized = paths;
    normalized.elfPath = normalizeAbsolutePath(normalized.elfPath);
    normalized.elfDirectory = normalizeAbsolutePath(normalized.elfDirectory);
    normalized.hostRoot = normalizeAbsolutePath(normalized.hostRoot);
    normalized.cdRoot = normalizeAbsolutePath(normalized.cdRoot);
    normalized.mcRoot = normalizeAbsolutePath(normalized.mcRoot);
    normalized.cdImage = normalizeAbsolutePath(normalized.cdImage);

    if (normalized.elfDirectory.empty() && !normalized.elfPath.empty())
    {
        normalized.elfDirectory = normalized.elfPath.parent_path();
    }

    if (normalized.hostRoot.empty())
    {
        normalized.hostRoot = normalized.elfDirectory;
    }
    if (normalized.cdRoot.empty())
    {
        normalized.cdRoot = normalized.elfDirectory;
    }
    if (normalized.mcRoot.empty())
    {
        normalized.mcRoot = normalized.elfDirectory / "mc0";
    }

    runtimeIoPaths() = normalized;
}

void PS2Runtime::configureIoPathsFromElf(const std::string &elfPath)
{
    IoPaths paths = runtimeIoPaths();
    paths.elfPath = normalizeAbsolutePath(std::filesystem::path(elfPath));
    if (!paths.elfPath.empty())
    {
        paths.elfDirectory = paths.elfPath.parent_path();
    }

    if (!paths.elfDirectory.empty())
    {
        paths.hostRoot = paths.elfDirectory;
        paths.cdRoot = paths.elfDirectory;
        paths.mcRoot = paths.elfDirectory / "mc0";
    }

    // Pointing the guest's CD at a disc extract is a boot-time concern, not a
    // build-time one: PS2X_CD_ROOT=<dir> serves loose files, PS2X_CD_IMAGE
    // gives sceCdRead a raw image for size/LBN math.
    if (const char *cdRoot = std::getenv("PS2X_CD_ROOT"))
    {
        paths.cdRoot = normalizeAbsolutePath(std::filesystem::path(cdRoot));
        std::cout << "PS2X_CD_ROOT: cdRoot=" << paths.cdRoot.string() << std::endl;
    }
    if (const char *cdImage = std::getenv("PS2X_CD_IMAGE"))
    {
        paths.cdImage = normalizeAbsolutePath(std::filesystem::path(cdImage));
        std::cout << "PS2X_CD_IMAGE: cdImage=" << paths.cdImage.string() << std::endl;
    }

    setIoPaths(paths);
}

namespace
{
    bool generatedFunctionTableSlot(uint32_t address, uint32_t &slot)
    {
        if ((address & 3u) != 0u || g_ps2RecompiledFunctionTableSlotCount == 0u)
        {
            return false;
        }

        if (address < g_ps2RecompiledFunctionTableBase || address >= g_ps2RecompiledFunctionTableEnd)
        {
            return false;
        }

        const uint32_t offset = address - g_ps2RecompiledFunctionTableBase;
        slot = offset >> 2;
        return slot < g_ps2RecompiledFunctionTableSlotCount;
    }
}

bool PS2Runtime::replaceFunction(uint32_t address, RecompiledFunction func)
{
    uint32_t slot = 0u;
    if (!generatedFunctionTableSlot(address, slot))
    {
        std::cerr << "[function-table] cannot replace guest PC 0x" << std::hex << address
                  << ": outside generated dense table [0x" << g_ps2RecompiledFunctionTableBase
                  << ", 0x" << g_ps2RecompiledFunctionTableEnd << ")"
                  << std::dec << std::endl;
        return false;
    }

    g_ps2RecompiledFunctionTable[slot] = func;
    return true;
}

bool PS2Runtime::registerFunction(uint32_t address, RecompiledFunction func)
{
    return replaceFunction(address, func);
}

bool PS2Runtime::hasFunction(uint32_t address) const
{
    uint32_t slot = 0u;
    return generatedFunctionTableSlot(address, slot) && g_ps2RecompiledFunctionTable[slot] != nullptr;
}

const char *describeGuestBranchKind(PS2Runtime::GuestBranchKind kind)
{
    switch (kind)
    {
    case PS2Runtime::GuestBranchKind::DirectJump:
        return "DirectJump";
    case PS2Runtime::GuestBranchKind::DirectCall:
        return "DirectCall";
    case PS2Runtime::GuestBranchKind::IndirectJump:
        return "IndirectJump";
    case PS2Runtime::GuestBranchKind::IndirectCall:
        return "IndirectCall";
    case PS2Runtime::GuestBranchKind::Return:
        return "Return";
    default:
        return "Unknown";
    }
}

PS2Runtime::RecompiledFunction PS2Runtime::lookupFunction(uint32_t address)
{
    pushDispatchPc(address);

    uint32_t slot = 0u;
    if (generatedFunctionTableSlot(address, slot))
    {
        RecompiledFunction fn = g_ps2RecompiledFunctionTable[slot];
        if (fn != nullptr)
        {
            return fn;
        }
    }

    std::cerr << "Error: No exact recompiled function for guest PC 0x" << std::hex << address
              << " tableBase=0x" << g_ps2RecompiledFunctionTableBase
              << " tableEnd=0x" << g_ps2RecompiledFunctionTableEnd
              << " codeRegion=" << (m_memory.isCodeAddress(address) ? "yes" : "no")
              << " trace=" << formatDispatchHistory()
              << std::dec << std::endl;

    static RecompiledFunction missingFunction = [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t badPc = ctx->pc;
        runtime->reportMissingFunction(rdram,
                                       ctx,
                                       badPc,
                                       0u,
                                       PS2Runtime::GuestBranchKind::IndirectJump,
                                       "dispatch");
    };

    return missingFunction;
}

void PS2Runtime::setMissingFunctionPolicy(MissingFunctionPolicy policy)
{
    m_missingFunctionPolicy.store(static_cast<uint32_t>(policy), std::memory_order_release);
}

PS2Runtime::MissingFunctionPolicy PS2Runtime::missingFunctionPolicy() const
{
    return static_cast<MissingFunctionPolicy>(m_missingFunctionPolicy.load(std::memory_order_acquire));
}

void PS2Runtime::resetMissingFunctionReportOnce()
{
    m_missingFunctionReported.store(false, std::memory_order_release);
}

void PS2Runtime::reportMissingFunction(uint8_t *rdram,
                                       R5900Context *ctx,
                                       uint32_t targetPc,
                                       uint32_t sourcePc,
                                       GuestBranchKind kind,
                                       const char *debugName)
{
    const MissingFunctionPolicy policy = missingFunctionPolicy();
    const bool firstReport = !m_missingFunctionReported.exchange(true, std::memory_order_acq_rel);
    static std::mutex s_missingTargetMutex;
    static std::unordered_set<uint32_t> s_missingTargets;
    bool newTarget = false;
    {
        std::lock_guard<std::mutex> lock(s_missingTargetMutex);
        newTarget = s_missingTargets.insert(targetPc).second;
    }

    const uint32_t pc = ctx->pc;
    const uint32_t ra = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[31], 0));
    const uint32_t sp = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[29], 0));
    const uint32_t gp = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[28], 0));
    const uint32_t a0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[4], 0));
    const uint32_t a1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[5], 0));
    const uint32_t a2 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[6], 0));
    const uint32_t a3 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[7], 0));
    const uint32_t s0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[16], 0));
    const uint32_t s1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[17], 0));
    const uint32_t v0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[2], 0));
    const uint32_t v1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[3], 0));

    auto readGuestU32At = [rdram](uint32_t addr, uint32_t &out) -> bool
    {
        // TODO this !rdram exist only because of test fix those test later
        if (!rdram || addr > PS2_RAM_SIZE - sizeof(uint32_t))
        {
            out = 0u;
            return false;
        }

        std::memcpy(&out, rdram + addr, sizeof(uint32_t));
        return true;
    };

    auto readGuestU32Offset = [&readGuestU32At](uint32_t base, uint32_t offset, uint32_t &out) -> bool
    {
        if (base > PS2_RAM_SIZE - sizeof(uint32_t) || offset > PS2_RAM_SIZE - sizeof(uint32_t) - base)
        {
            out = 0u;
            return false;
        }

        return readGuestU32At(base + offset, out);
    };

    uint32_t a0Word0 = 0u;
    uint32_t a0Word4 = 0u;
    uint32_t a0Word8 = 0u;
    uint32_t a0WordC = 0u;
    const bool a0Readable =
        readGuestU32Offset(a0, 0x00u, a0Word0) &&
        readGuestU32Offset(a0, 0x04u, a0Word4) &&
        readGuestU32Offset(a0, 0x08u, a0Word8) &&
        readGuestU32Offset(a0, 0x0cu, a0WordC);

    uint32_t s0Word0 = 0u;
    uint32_t s0Word4 = 0u;
    uint32_t s0Word8 = 0u;
    uint32_t s0WordC = 0u;
    const bool s0Readable =
        readGuestU32Offset(s0, 0x00u, s0Word0) &&
        readGuestU32Offset(s0, 0x04u, s0Word4) &&
        readGuestU32Offset(s0, 0x08u, s0Word8) &&
        readGuestU32Offset(s0, 0x0cu, s0WordC);

    uint32_t recordWord0 = 0u;
    uint32_t recordWord4 = 0u;
    uint32_t recordWord8 = 0u;
    uint32_t recordWordC = 0u;
    const bool recordReadable =
        s0Readable && s0Word4 != 0u &&
        readGuestU32Offset(s0Word4, 0x00u, recordWord0) &&
        readGuestU32Offset(s0Word4, 0x04u, recordWord4) &&
        readGuestU32Offset(s0Word4, 0x08u, recordWord8) &&
        readGuestU32Offset(s0Word4, 0x0cu, recordWordC);

    uint32_t vtableSlot0 = 0u;
    uint32_t vtableSlot4 = 0u;
    uint32_t vtableSlot8 = 0u;
    uint32_t vtableSlotC = 0u;
    const bool vtableReadable =
        a0Readable && a0Word0 != 0u &&
        readGuestU32Offset(a0Word0, 0x00u, vtableSlot0) &&
        readGuestU32Offset(a0Word0, 0x04u, vtableSlot4) &&
        readGuestU32Offset(a0Word0, 0x08u, vtableSlot8) &&
        readGuestU32Offset(a0Word0, 0x0cu, vtableSlotC);

    if (firstReport || newTarget)
    {
        std::ostringstream oss;
        oss << "[guest-branch:missing-target] kind=" << describeGuestBranchKind(kind)
            << " op=" << (debugName ? debugName : "<unknown>")
            << " source=0x" << std::hex << sourcePc
            << " target=0x" << targetPc
            << " pc=0x" << pc
            << " ra=0x" << ra
            << " sp=0x" << sp
            << " gp=0x" << gp
            << " a0=0x" << a0
            << " a1=0x" << a1
            << " a2=0x" << a2
            << " a3=0x" << a3
            << " s0=0x" << s0
            << " s1=0x" << s1
            << " v0=0x" << v0
            << " v1=0x" << v1
            << " a0Readable=" << (a0Readable ? "yes" : "no")
            << " a0[0]=0x" << a0Word0
            << " a0[4]=0x" << a0Word4
            << " a0[8]=0x" << a0Word8
            << " a0[c]=0x" << a0WordC
            << " s0Readable=" << (s0Readable ? "yes" : "no")
            << " s0[0]=0x" << s0Word0
            << " s0[4]=0x" << s0Word4
            << " s0[8]=0x" << s0Word8
            << " s0[c]=0x" << s0WordC
            << " recordReadable=" << (recordReadable ? "yes" : "no")
            << " record[0]=0x" << recordWord0
            << " record[4]=0x" << recordWord4
            << " record[8]=0x" << recordWord8
            << " record[c]=0x" << recordWordC
            << " vtableReadable=" << (vtableReadable ? "yes" : "no")
            << " vtbl[0]=0x" << vtableSlot0
            << " vtbl[4]=0x" << vtableSlot4
            << " vtbl[8]=0x" << vtableSlot8
            << " vtbl[c]=0x" << vtableSlotC
            << " codeRegion=" << (m_memory.isCodeAddress(targetPc) ? "yes" : "no")
            << " policy=" << static_cast<uint32_t>(policy)
            << " trace=" << formatDispatchHistory()
            << std::dec;

        static std::mutex s_missingFunctionLogMutex;
        {
            std::lock_guard<std::mutex> lock(s_missingFunctionLogMutex);
            std::cerr << oss.str() << std::endl;
        }
    }

    if (firstReport && policy == MissingFunctionPolicy::BreakOnce)
    {
#if defined(_MSC_VER)
        __debugbreak();
#endif // TODO others breakpoints
    }

    if (ctx)
    {
        ctx->pc = targetPc;
    }

    if (policy == MissingFunctionPolicy::Stop)
    {
        requestStop();
    }
}

namespace
{
    // Every tracer that used to run on each guest branch. Cold and out of line
    // so the dispatcher stays small; see ps2_dispatch_probes.h for the switch.
    __attribute__((noinline, cold)) void probeGuestBranch(uint8_t *rdram, R5900Context *ctx,
                                                          uint32_t targetPc, uint32_t sourcePc,
                                                          PS2Runtime::GuestBranchKind kind,
                                                          const char *debugName)
    {
        // PS2X_WATCH_ADDR=0x768d08: report every dispatch after the watched word
        // changed, so a guest store that a runner writes directly is still visible.
        {
            static const uint32_t watchAddress = []() -> uint32_t
            {
                const char *raw = std::getenv("PS2X_WATCH_ADDR");
                if (raw == nullptr || *raw == '\0')
                {
                    return 0u;
                }
                return static_cast<uint32_t>(std::strtoul(raw, nullptr, 0));
            }();
            if (watchAddress != 0u)
            {
                const uint32_t current = Ps2FastRead32(rdram, watchAddress);
                static uint32_t previous = 0xFFFFFFFFu;
                static uint32_t reports = 0u;
                if (current != previous && reports < 40u)
                {
                    ++reports;
                    std::cerr << "[watch] addr=0x" << std::hex << watchAddress
                              << " value=0x" << current
                              << " was=0x" << previous
                              << " from=0x" << sourcePc
                              << " ra=0x" << getRegU32(ctx, 31)
                              << " a0=0x" << getRegU32(ctx, 4)
                              << std::dec << std::endl;
                }
                previous = current;
            }
        }

        // PS2X_TRACE_GIFCHAIN: which guest pc programs the GIF channel? (reuse the
        // env for the ZAR open/release family) log indirect calls made from the
        // store-open block so the release target is visible without a probe there.
        {
            static const bool traceZar = std::getenv("PS2X_ZAR_TRACE") != nullptr;
            if (traceZar && kind != PS2Runtime::GuestBranchKind::Return && sourcePc >= 0x269780u &&
                sourcePc < 0x269C00u)
            {
                static uint32_t zarBranchCount = 0u;
                if (zarBranchCount++ < 24u)
                    std::fprintf(stderr,
                                 "[zarflow] from=0x%08x kind=%d target=0x%08x a0=0x%08x\n",
                                 sourcePc, static_cast<int>(kind),
                                 getRegU32(ctx, 0), getRegU32(ctx, 4));
            }
        }

        // PS2X_TRACE_GIFCHAIN: which guest pc programs the GIF channel? (reuse the
        // env for the ZAR open/release family) log indirect calls made from the
        // store-open block so the release target is visible without a probe there.
        {
            static const bool traceZar = std::getenv("PS2X_ZAR_TRACE") != nullptr;
            if (traceZar && targetPc == 0x20F060u)
            {
                static uint32_t zarDtorCount = 0u;
                if (zarDtorCount++ < 16u)
                    std::fprintf(stderr, "[zardtor] from=0x%08x kind=%d a0=0x%08x\n",
                                 sourcePc, static_cast<int>(kind), getRegU32(ctx, 4));
            }
        }

        // PS2X_TRACE_UPLOAD: who submits an image upload, and with what source?
        {
            static const bool traceUpload = std::getenv("PS2X_TRACE_UPLOAD") != nullptr;
            if (traceUpload && targetPc == 0x184380u)
            {
                static uint32_t uploadSubmitCalls = 0u;
                if (uploadSubmitCalls++ < 12u)
                    std::fprintf(stderr,
                                 "[upload] call0x184380 from=0x%08x a0=0x%08x a1=0x%08x"
                                 " a2=0x%08x a3=0x%08x t0=0x%08x\n",
                                 sourcePc, getRegU32(ctx, 4), getRegU32(ctx, 5),
                                 getRegU32(ctx, 6), getRegU32(ctx, 7), getRegU32(ctx, 8));
            }
            // The pixel producer the upload path calls before submitting.
            if (traceUpload && targetPc == 0x18A970u)
            {
                static uint32_t producerCalls = 0u;
                if (producerCalls++ < 12u)
                    std::fprintf(stderr,
                                 "[upload] call0x18a970 from=0x%08x a0=0x%08x a1=0x%08x"
                                 " a2=0x%08x a3=0x%08x\n",
                                 sourcePc, getRegU32(ctx, 4), getRegU32(ctx, 5),
                                 getRegU32(ctx, 6), getRegU32(ctx, 7));
            }
            if (traceUpload && kind == PS2Runtime::GuestBranchKind::Return &&
                sourcePc >= 0x18A970u && sourcePc < 0x18ABDCu)
            {
                static uint32_t producerReturns = 0u;
                if (producerReturns++ < 12u)
                    std::fprintf(stderr, "[upload] ret0x18a970 from=0x%08x v0=0x%08x\n",
                                 sourcePc, getRegU32(ctx, 2));
            }
        }

        // PS2X_TRACE_GIFCHAIN: who submits a direct GIF transfer and with what args?
        {
            static const bool traceGifChain = std::getenv("PS2X_TRACE_GIFCHAIN") != nullptr;
            if (traceGifChain && targetPc == 0x19FB68u)
            {
                static uint32_t gifSubmitCalls = 0u;
                if (gifSubmitCalls++ < 12u)
                {
                    std::fprintf(stderr,
                                 "[gifsubmit] from=0x%08x ra=0x%08x a0=0x%08x a1=0x%08x\n",
                                 sourcePc, getRegU32(ctx, 31), getRegU32(ctx, 4),
                                 getRegU32(ctx, 5));
                    const uint32_t headerAddr = getRegU32(ctx, 4);
                    if (headerAddr + 0x60u <= PS2_RAM_SIZE)
                    {
                        const uint64_t tagLo = Ps2FastRead64(rdram, headerAddr);
                        std::fprintf(stderr,
                                     "[gifsubmit]   hdr tag=%016llx nloop=%u flg=%u nreg=%u"
                                     " sizeField=%016llx\n",
                                     static_cast<unsigned long long>(tagLo),
                                     static_cast<uint32_t>(tagLo & 0x7FFFu),
                                     static_cast<uint32_t>((tagLo >> 58) & 0x3u),
                                     static_cast<uint32_t>((tagLo >> 60) & 0xFu),
                                     static_cast<unsigned long long>(
                                         Ps2FastRead64(rdram, headerAddr + 0x50u)));
                        std::fprintf(stderr, "[gifsubmit]   hdr qw:");
                        for (uint32_t q = 0u; q < 8u; ++q)
                            std::fprintf(stderr, " %016llx",
                                         static_cast<unsigned long long>(
                                             Ps2FastRead64(rdram, headerAddr + q * 8u)));
                        std::fprintf(stderr, "\n");
                        const uint32_t payloadAddr = getRegU32(ctx, 5);
                        if (payloadAddr + 128u <= PS2_RAM_SIZE)
                        {
                            std::fprintf(stderr, "[gifsubmit]   pay qw:");
                            for (uint32_t q = 0u; q < 16u; ++q)
                                std::fprintf(stderr, " %016llx",
                                             static_cast<unsigned long long>(
                                                 Ps2FastRead64(rdram, payloadAddr + q * 8u)));
                            std::fprintf(stderr, "\n");
                        }
                    }
                }
            }
        }

        // PS2X_TRACE_DISPFB: is the engine's display takeover ever called?
        {
            static const bool traceDispfb = std::getenv("PS2X_TRACE_DISPFB") != nullptr;
            if (traceDispfb && (targetPc == 0x19EAC8u || targetPc == 0x2E4470u ||
                                targetPc == 0x391980u || targetPc == 0x53B830u))
            {
                static uint32_t dispfbCalls = 0u;
                if (dispfbCalls++ < 12u)
                {
                    std::cerr << "[dispfb] target=0x" << std::hex << targetPc
                              << " from=0x" << sourcePc
                              << " a0=0x" << getRegU32(ctx, 4)
                              << " a1=0x" << getRegU32(ctx, 5)
                              << " a2=0x" << getRegU32(ctx, 6)
                              << std::dec << std::endl;
                }
            }
        }

        // PS2X_TRACE_OBJINIT: follow the object the frontend builds before it
        // dispatches a virtual call through a null sub-object (0x269BF0).
        {
            static const bool traceObjInit = std::getenv("PS2X_TRACE_OBJINIT") != nullptr;
            if (traceObjInit && (targetPc == 0x269780u || targetPc == 0x269BF0u))
            {
                static uint32_t objCallCount = 0u;
                ++objCallCount;
                if (objCallCount <= 24u)
                {
                    const uint32_t objectAddress = getRegU32(ctx, 4);
                    const uint32_t field18 = Ps2FastRead32(rdram, objectAddress + 0x18u);
                    const uint32_t vtable = field18 != 0u ? Ps2FastRead32(rdram, field18) : 0u;
                    std::cerr << "[objinit] target=0x" << std::hex << targetPc
                              << " from=0x" << sourcePc
                              << " a0=0x" << objectAddress
                              << " a1=0x" << getRegU32(ctx, 5)
                              << " a3=0x" << getRegU32(ctx, 7)
                              << " t0=0x" << getRegU32(ctx, 8)
                              << " field18=0x" << field18
                              << " vtable=0x" << vtable
                              << std::dec << std::endl;
                }
            }
        }

        // PS2X_TRACE_DIVCALL: name every call site of the 64-bit helper 0x1C15C8
        // (the function whose zero-value loop froze the engine).
        {
            static const bool traceDivCall = std::getenv("PS2X_TRACE_DIVCALL") != nullptr;
            if (traceDivCall && (targetPc == 0x1C15C8u || targetPc == 0x1C1570u))
            {
                static uint32_t divCallCount = 0u;
                ++divCallCount;
                if (divCallCount <= 60u)
                {
                    std::cerr << "[divcall] target=0x" << std::hex << targetPc
                              << " from=0x" << sourcePc
                              << " ra=0x" << getRegU32(ctx, 31)
                              << " a0=0x" << getRegU32(ctx, 4)
                              << " a1=0x" << getRegU32(ctx, 5)
                              << " a2=0x" << getRegU32(ctx, 6)
                              << std::dec << std::endl;
                }
            }
        }

        // PS2X_TRACE_EXIT: the guest's exit() lives at 0x1CE600. Name whoever
        // calls it (and the recent dispatch history) to find why a thread quits.
        {
            static const bool traceExit = std::getenv("PS2X_TRACE_EXIT") != nullptr;
            if (traceExit && targetPc == 0x665FC8u)
            {
                // 0x665FC8 is the guest's fatal-error printer (fmt in a0); show it.
                const uint32_t fmt = getRegU32(ctx, 4) & 0x1FFFFFFFu;
                char text[161] = {};
                if (fmt != 0u && fmt + sizeof(text) < PS2_RAM_SIZE)
                {
                    std::memcpy(text, rdram + fmt, sizeof(text) - 1u);
                    for (char &c : text)
                        if (static_cast<unsigned char>(c) < 0x20u && c != '\0')
                            c = '.';
                }
                std::cerr << "[fatal-msg] from=0x" << std::hex << sourcePc
                          << " a1=0x" << getRegU32(ctx, 5)
                          << " a2=0x" << getRegU32(ctx, 6)
                          << " a3=0x" << getRegU32(ctx, 7)
                          << std::dec << " fmt=\"" << text << "\"" << std::endl;
            }
            if (traceExit && targetPc == 0x1CE600u)
            {
                std::cerr << "[exit-call] from=0x" << std::hex << sourcePc
                          << " ra=0x" << getRegU32(ctx, 31)
                          << " a0=0x" << getRegU32(ctx, 4)
                          << " sp=0x" << getRegU32(ctx, 29)
                          << " trace=" << formatDispatchHistory()
                          << std::dec << std::endl;
            }
        }

        // PS2X_TRACE_LOADER_LOOP: the loader main's retry loop (0x1831B0..0x1833F0)
        // decides whether the boot jumps to the engine or exits. Logging every call
        // it makes names the check that fails.
        static const bool traceLoaderLoop = std::getenv("PS2X_TRACE_LOADER_LOOP") != nullptr;
        if (traceLoaderLoop && ((sourcePc >= 0x1822E0u && sourcePc < 0x183408u) ||
                                (sourcePc >= 0x183430u && sourcePc < 0x1837D0u) ||
                                (sourcePc >= 0x18A328u && sourcePc < 0x18A5B8u) ||
                                (sourcePc >= 0x189790u && sourcePc < 0x189840u) ||
                                (sourcePc >= 0x188EE8u && sourcePc < 0x1890E8u)))
        {
            static std::atomic<uint32_t> loopCalls{0};
            const uint32_t callIndex = loopCalls.fetch_add(1u, std::memory_order_relaxed);
            if (callIndex < 3000u)
            {
                std::cerr << "[loader-loop] s0=0x" << std::hex << GPR_U32(ctx, 16)
                          << " from=0x" << sourcePc << " to=0x" << targetPc
                          << std::dec << " n=" << callIndex << std::endl;
            }
        }

        // Boot diagnostics: every inter-function transfer passes here, including
        // returns and calls that the guest re-enters mid-function, so this is the
        // only reliable place to count a producer/consumer pair.
        {
            static std::atomic<uint64_t> totalTransfers{0};
            static std::atomic<uint32_t> enqueuePoint{0};
            static std::atomic<uint32_t> coreFrame{0};
            static std::atomic<uint32_t> queueFlush{0};
            if (targetPc == 0x1F7350u) enqueuePoint.fetch_add(1u, std::memory_order_relaxed);
            if (targetPc == 0x1F72B0u)
            {
                const uint32_t n = coreFrame.fetch_add(1u, std::memory_order_relaxed);
                if (n < 12u)
                {
                    std::cerr << "[dispatch] core called from 0x" << std::hex << sourcePc
                              << " (sp=0x" << getRegU32(ctx, 29) << std::dec << ")" << std::endl;
                }
            }
            if (targetPc == 0x51B510u) queueFlush.fetch_add(1u, std::memory_order_relaxed);
            const uint64_t total = totalTransfers.fetch_add(1u, std::memory_order_relaxed) + 1u;
            if ((total % 50000u) == 0u)
            {
                std::cerr << "[dispatch] total=" << total
                          << " enqueue(0x1f7350)=" << enqueuePoint.load(std::memory_order_relaxed)
                          << " core(0x1f72b0)=" << coreFrame.load(std::memory_order_relaxed)
                          << " flush(0x51b510)=" << queueFlush.load(std::memory_order_relaxed)
                          << std::endl;
            }
            static const bool pcSampleEnabled = std::getenv("PS2X_PC_SAMPLE") != nullptr;
            if (pcSampleEnabled && (total % 20000u) == 0u)
            {
                std::cerr << "[pc] total=" << total << " source=0x" << std::hex << sourcePc
                          << " target=0x" << targetPc << std::dec << std::endl;
            }
            // PS2X_TRACE_CALL_RING: log the first calls from process start (to name
            // the real main) and keep a ring the frame loop dumps at the stall.
            // Cached: runs on every guest branch; getenv scans the env block.
            static const bool callRingEnabled = std::getenv("PS2X_TRACE_CALL_RING") != nullptr;
            g_guestCallRingEnabled = callRingEnabled;
            if (g_guestCallRingEnabled)
            {
                static uint32_t firstCallCount = 0u;
                const bool isCallTransfer =
                    kind == PS2Runtime::GuestBranchKind::DirectCall || kind == PS2Runtime::GuestBranchKind::IndirectCall;
                if (isCallTransfer && firstCallCount < 400u)
                {
                    ++firstCallCount;
                    std::cerr << "[call-first] 0x" << std::hex << sourcePc << " -> 0x" << targetPc
                              << " (" << debugName << ")" << std::dec << std::endl;
                }
                recordGuestCall(sourcePc, targetPc, getRegU32(ctx, 31), getRegU32(ctx, 29),
                                static_cast<int>(kind));
            }
            static const bool callHistogramEnabled = std::getenv("PS2X_TRACE_CALL_HIST") != nullptr;
            g_guestCallHistogramEnabled = callHistogramEnabled;
            if (g_guestCallHistogramEnabled)
            {
                recordGuestCallHistogram(sourcePc, targetPc);
            }
            // main-body call tracer: logs who seeds the boot
            // task state belongs in main's 13 calls (0x1CE790..0x1CFCE7), so log
            // every call in and out of that range to see where the boot stops
            // advancing.
            static const bool traceMain = std::getenv("PS2X_TRACE_MAIN_BODY") != nullptr;
            static uint32_t mainTraceCount = 0u;
            constexpr uint32_t kMainBodyLow = 0x1CE790u;
            constexpr uint32_t kMainBodyHigh = 0x1CFCE7u;
            const bool inMainRange = (sourcePc >= kMainBodyLow && sourcePc <= kMainBodyHigh) ||
                                     (targetPc >= kMainBodyLow && targetPc <= kMainBodyHigh);
            const bool mainTraceIsCall =
                kind == PS2Runtime::GuestBranchKind::DirectCall || kind == PS2Runtime::GuestBranchKind::IndirectCall;
            if (traceMain && inMainRange && mainTraceIsCall && mainTraceCount < 400u)
            {
                ++mainTraceCount;
                std::ostringstream out;
                out << "[main-body] 0x" << std::hex << sourcePc << " -> 0x" << targetPc
                    << " (" << debugName << ")";
                if (targetPc == 0x1CE790u)
                {
                    // Task fallback: dump the entry pointer and its state word, plus
                    // the global task-list head the manager hands out.
                    const uint32_t entry = getRegU32(ctx, 4);
                    uint32_t entryState = 0u;
                    uint32_t listHead = 0u;
                    if (entry != 0u)
                    {
                        std::memcpy(&entryState,
                                    rdram + (entry & 0x1FFFFFFFu) + 0xC,
                                    sizeof(entryState));
                    }
                    std::memcpy(&listHead, rdram + 0x7F2818, sizeof(listHead));
                    out << " entry=0x" << entry
                        << " state=0x" << entryState
                        << " head=0x" << listHead;
                }
                if (sourcePc == 0x1CE850u)
                {
                    // The task worker call: jalr entry->cb with a0 = entry->fn.
                    out << " cb=0x" << targetPc
                        << " fn=0x" << getRegU32(ctx, 4)
                        << " payload=0x" << getRegU32(ctx, 5)
                        << " budget=0x" << getRegU32(ctx, 6);
                }
                out << std::dec;
                std::cerr << out.str() << std::endl;
            }
        }
    }
}

bool PS2Runtime::dispatchGuestBranch(uint8_t *rdram,
                                     R5900Context *ctx,
                                     uint32_t targetPc,
                                     uint32_t sourcePc,
                                     uint32_t fallthroughPc,
                                     GuestBranchKind kind,
                                     const char *debugName)
{
    ctx->pc = targetPc;

    static const bool probing = ps2DispatchProbesRequested(
        [](const char *name) { return std::getenv(name); });
    if (probing)
        probeGuestBranch(rdram, ctx, targetPc, sourcePc, kind, debugName);

    const bool isCall = (kind == GuestBranchKind::DirectCall || kind == GuestBranchKind::IndirectCall);

    // PS2X_FIX_PVR_FREQ: disable optional USB headset voice-recognition init
    // (psvr, FUN_00682E08) cleanly by returning NULL unless PS2X_VOICE_MODE=psvr.
    {
        static const bool fixPvrFreq = std::getenv("PS2X_FIX_PVR_FREQ") != nullptr;
        static const char *voiceMode = std::getenv("PS2X_VOICE_MODE");
        static const bool psvrEnabled = voiceMode && std::strcmp(voiceMode, "psvr") == 0;
        if (fixPvrFreq && !psvrEnabled && isCall && targetPc == 0x682E08u)
        {
            SET_GPR_S32(ctx, 2, 0);
            ctx->pc = fallthroughPc;
            std::cerr << "[psvr:skip] FUN_00682E08 -> NULL (voice recognition disabled)" << std::endl;
            return true;
        }
    }

    if (targetPc == 0u)
    {
        reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);
        ++g_checkpointYieldEpoch;
        return false;
    }

    // Every inter-function transfer is also a deterministic EE safe point.
    // Backward edges inside generated functions use eeCheckpointDue(), while
    // this charge bounds straight-line call chains that have no local loop.
    if (m_eeScheduler && m_eeScheduler->checkpointDue(EeScheduler::kGuestDispatchCycles))
    {
        ++g_checkpointYieldEpoch;
        return false;
    }

    if (!isCall)
    {
        if (!hasFunction(targetPc))
        {
            const ps2_ee_interp::Outcome outcome =
                ps2_ee_interp::runCall(rdram, ctx, this, targetPc);
            if (outcome == ps2_ee_interp::Outcome::Completed)
            {
                if (ctx->pc == fallthroughPc)
                {
                    return true;
                }
                if (kind != GuestBranchKind::Return)
                {
                    ++g_checkpointYieldEpoch;
                }
                return false;
            }
            if (outcome == ps2_ee_interp::Outcome::Yielded)
            {
                ++g_checkpointYieldEpoch;
                return false;
            }
            reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);
        }

        ctx->pc = targetPc;
        if (kind != GuestBranchKind::Return)
        {
            ++g_checkpointYieldEpoch;
        }
        return false;
    }

    if (!hasFunction(targetPc))
    {
        // Code the guest wrote into RDRAM at runtime (the loader's trampolines
        // at 0x809d80/0x809e00) has no recompiled body, but it is real code.
        const ps2_ee_interp::Outcome outcome =
            ps2_ee_interp::runCall(rdram, ctx, this, targetPc);
        if (outcome == ps2_ee_interp::Outcome::Completed)
        {
            if (ctx->pc == fallthroughPc)
            {
                return true;
            }
            ++g_checkpointYieldEpoch;
            return false;
        }
        if (outcome == ps2_ee_interp::Outcome::Yielded)
        {
            ++g_checkpointYieldEpoch;
            return false;
        }

        reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);

        const MissingFunctionPolicy policy = missingFunctionPolicy();

        if (policy == MissingFunctionPolicy::SkipCallDebug && isCall)
        {
            ctx->pc = fallthroughPc;
            return true;
        }

        if (policy == MissingFunctionPolicy::ContinueToTarget)
        {
            ctx->pc = targetPc;
            // if you need the app to keep open to open debug pannel change this to false
            ++g_checkpointYieldEpoch;
            return false;
        }

        ++g_checkpointYieldEpoch;
        return false;
    }

    RecompiledFunction targetFn = lookupFunction(targetPc);
    // PONTO INSTRUMENTADO: imprimir o endereço da função C++ chamada quando o gate
    // chama a stub. Se for stubReturnZero, o primeiro byte do corpo (a comparação
    // do SET) deve terminar em um pad raiz conhecido.
    // Cached: this runs on every guest branch and getenv scans the env block.
    static const bool probeS0 = std::getenv("PS2X_PROBE_S0") != nullptr;
    if (probeS0 && targetPc == 0x1F65E0u)
    {
        std::cerr << "[call] stub@1F65E0 fnptr=" << std::hex
                  << reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(targetFn)
                         & 0xFFFFFFFFFFFFu) << std::dec << std::endl;
    }
    const uint32_t entryPc = ctx->pc;
    const uint64_t yieldEpochBefore = g_checkpointYieldEpoch;
    static const bool traceExtract = std::getenv("PS2X_TRACE_EXTRACT") != nullptr;
    if (traceExtract && targetPc == 0x183BF0u && sourcePc == 0x183730u)
    {
        std::cerr << std::hex << "[disp>extract] pre v0=0x" << GPR_U32(ctx, 2)
                  << " ra=0x" << GPR_U32(ctx, 31) << std::dec << std::endl;
    }
    targetFn(rdram, ctx, this);
    if (traceExtract && targetPc == 0x183BF0u && sourcePc == 0x183730u)
    {
        std::cerr << std::hex << "[disp<extract] post pc=0x" << ctx->pc
                  << " v0=0x" << GPR_U32(ctx, 2) << std::dec
                  << " continues=" << (ctx->pc == fallthroughPc) << std::endl;
    }

    if (isStopRequested() || ctx->pc == 0u)
    {
        return false;
    }

    if (ctx->pc == entryPc && g_checkpointYieldEpoch == yieldEpochBefore)
    {
        ctx->pc = fallthroughPc;
    }

    return ctx->pc == fallthroughPc;
}

void PS2Runtime::SignalException(R5900Context *ctx, PS2Exception exception)
{
    if (exception == EXCEPTION_INTEGER_OVERFLOW)
    {
        HandleIntegerOverflow(ctx);
        return;
    }

    raiseCop0Exception(ctx, static_cast<uint32_t>(exception),
                       exception == EXCEPTION_TLB_REFILL);
}

namespace
{
    // The hash is recomputed only when the guest rewrites VU0 code memory.
    bool isSocomVu0Blob(const PS2Memory &memory, const uint8_t *vu0Code)
    {
        static uint64_t checkedGeneration = UINT64_MAX;
        static bool matches = false;
        const uint64_t generation = memory.getVU0CodeGeneration();
        if (generation != checkedGeneration)
        {
            checkedGeneration = generation;
            matches = vu1CodeHash(vu0Code, PS2_VU0_CODE_SIZE) == vu0native::kSocomBlobHash;
        }
        return matches;
    }

    // Rehashed only when the guest uploads new VU0 code.
    uint64_t vu0BlobHash(const PS2Memory &memory, const uint8_t *vu0Code)
    {
        static uint64_t checkedGeneration = UINT64_MAX;
        static uint64_t hash = 0u;
        const uint64_t generation = memory.getVU0CodeGeneration();
        if (generation != checkedGeneration)
        {
            checkedGeneration = generation;
            hash = vu1CodeHash(vu0Code, PS2_VU0_CODE_SIZE);
        }
        return hash;
    }

    bool runNativeVu0(R5900Context *ctx)
    {
        VU1State state;
        copyVu0ContextToState(ctx, state);
        if (!vu0native::transformPoint(state))
            return false;
        copyVu0StateToContext(state, ctx);
        return true;
    }

    // PS2X_VU0_NATIVE_CHECK=1: compares what each side would write to the EE.
    void reportNativeVu0Check(const R5900Context &input, const R5900Context &interpreted)
    {
        static uint64_t runs = 0u;
        static uint64_t mismatches = 0u;
        R5900Context native = input;
        if (!runNativeVu0(&native))
            return;
        const bool same =
            std::memcmp(native.vu0_vf, interpreted.vu0_vf, sizeof(native.vu0_vf)) == 0 &&
            std::memcmp(native.vi, interpreted.vi, sizeof(native.vi)) == 0 &&
            std::memcmp(&native.vu0_acc, &interpreted.vu0_acc, sizeof(native.vu0_acc)) == 0 &&
            std::memcmp(&native.vu0_r, &interpreted.vu0_r, sizeof(native.vu0_r)) == 0 &&
            native.vu0_mac_flags == interpreted.vu0_mac_flags &&
            native.vu0_status == interpreted.vu0_status &&
            native.vu0_clip_flags == interpreted.vu0_clip_flags &&
            native.vu0_pc == interpreted.vu0_pc && native.vu0_q == interpreted.vu0_q &&
            native.vu0_p == interpreted.vu0_p && native.vu0_vpu_stat == interpreted.vu0_vpu_stat;
        if (!same && ++mismatches <= 8u)
            std::fprintf(stderr, "[vu0-native-check] DIVERGENCE run=%llu pc=0x%x/0x%x status=0x%x/0x%x mac=0x%x/0x%x\n",
                         static_cast<unsigned long long>(runs), native.vu0_pc, interpreted.vu0_pc,
                         native.vu0_status, interpreted.vu0_status, native.vu0_mac_flags, interpreted.vu0_mac_flags);
        if (++runs % 100000u == 0u)
            std::fprintf(stderr, "[vu0-native-check] runs=%llu mismatches=%llu\n",
                         static_cast<unsigned long long>(runs), static_cast<unsigned long long>(mismatches));
    }
}

void PS2Runtime::executeVU0Microprogram(uint8_t *rdram, R5900Context *ctx, uint32_t address)
{
    (void)rdram;

    uint8_t *const vu0Code = m_memory.getVU0Code();
    uint8_t *const vu0Data = m_memory.getVU0Data();
    const uint32_t startPC = address & ~0x7u;

    if (!vu0Code || !vu0Data || startPC + 8u > PS2_VU0_CODE_SIZE)
    {
        seedVu0IdleSuccess(ctx);
        return;
    }

    vu0trace::traceMicroprogramCall(startPC, GPR_U32(ctx, 31));
    static const bool nativeVu0 = std::getenv("PS2X_VU0_NATIVE") != nullptr;
    static const bool checkNativeVu0 = std::getenv("PS2X_VU0_NATIVE_CHECK") != nullptr;
    const bool nativeEntry = (nativeVu0 || checkNativeVu0) && startPC == vu0native::kTransformPointEntry &&
                             isSocomVu0Blob(m_memory, vu0Code);
    if (nativeEntry && !checkNativeVu0 && runNativeVu0(ctx))
        return;
    // Only the check needs the input after the interpreter overwrote it.
    std::optional<R5900Context> checkInput;
    if (nativeEntry && checkNativeVu0)
        checkInput = *ctx;
    static const bool directVu0 = std::getenv("PS2X_VU0_DIRECT") != nullptr;
    static const bool checkDirectVu0 = std::getenv("PS2X_VU0_DIRECT_CHECK") != nullptr;
    const uint64_t directHash = (directVu0 || checkDirectVu0) ? vu0BlobHash(m_memory, vu0Code) : 0u;
    if (directVu0 && !checkDirectVu0 && vu0direct::runOnContext(ctx, directHash, startPC))
        return;
    std::optional<R5900Context> directInput;
    if (checkDirectVu0)
        directInput = *ctx;
    configureVu0(m_vu0);
    m_vu0.restartCycles();
    copyVu0ContextToState(ctx, m_vu0.state());
    const uint32_t itop = ctx->vu0_itop;
    const auto call = [&](VU1Interpreter &vu, uint8_t *data)
    {
        vu.execute(vu0Code, PS2_VU0_CODE_SIZE, data, PS2_VU0_DATA_SIZE,
                   m_gs, &m_memory, startPC, 0u, itop, 4096);
    };
    runVu0Program(m_vu0, vu0Data, PS2_VU0_DATA_SIZE, startPC, call);
    copyVu0StateToContext(m_vu0.state(), ctx);
    if (checkInput)
        reportNativeVu0Check(*checkInput, *ctx);
    if (directInput)
        vu0direct::checkAgainst(*directInput, *ctx, directHash, startPC);
}

void PS2Runtime::vu0StartMicroProgram(uint8_t *rdram, R5900Context *ctx, uint32_t address)
{
    // VCALLMS and VCALLMSR both route here.
    executeVU0Microprogram(rdram, ctx, address);
}

void PS2Runtime::handleSyscall(uint8_t *rdram, R5900Context *ctx)
{
    handleSyscall(rdram, ctx, 0);
}

void PS2Runtime::handleSyscall(uint8_t *rdram, R5900Context *ctx, uint32_t encodedSyscallId)
{
    if (ctx->in_delay_slot)
    {
        throw std::runtime_error("Attempted to execute a syscall inside a branch delay slot! "
                                 "This breaks the atomic basic block model and is structurally unsupported by the emulator.");
    }

    const uint32_t syscallId = (encodedSyscallId != 0u)
                                   ? encodedSyscallId
                                   : getRegU32(ctx, 3); // $v1 / $3 is the EE kernel syscall number

    if (ps2_syscalls::dispatchNumericSyscall(syscallId, rdram, ctx, this))
    {
        return;
    }

    // God help you
    ps2_syscalls::TODO(rdram, ctx, this, encodedSyscallId);
}

void PS2Runtime::handleBreak(uint8_t *rdram, R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_BREAKPOINT);
}

void PS2Runtime::drainCompletedDmacHandlers(uint8_t *rdram)
{
    for (uint32_t cause : m_memory.consumeCompletedDmacCauses())
    {
        if ((cause & 0x80000000u) != 0u)
        {
            if (m_eeScheduler)
                m_eeScheduler->dispatchIrq(false, cause & 0x7FFFFFFFu);
            continue;
        }
        ps2_syscalls::dispatchDmacHandlersForCause(rdram, this, cause);
    }
}

void PS2Runtime::handleTrap(uint8_t *rdram, R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_TRAP);
}

void PS2Runtime::handleTLBR(uint8_t *rdram, R5900Context *ctx)
{
    uint32_t vpn = 0;
    uint32_t pfn = 0;
    uint32_t mask = 0;
    bool valid = false;

    const uint32_t index = ctx->cop0_index & 0x3Fu;
    if (!m_memory.tlbRead(index, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Preserve low ASID bits in EntryHi.
    ctx->cop0_entryhi = (ctx->cop0_entryhi & 0x00000FFFu) | (vpn & 0xFFFFF000u);
    ctx->cop0_entrylo0 = (ctx->cop0_entrylo0 & ~0x03FFFFC2u) |
                         ((pfn & 0x000FFFFFu) << 6) |
                         (valid ? 0x2u : 0u);
    ctx->cop0_pagemask = mask & 0x01FFE000u;
}

void PS2Runtime::handleTLBWI(uint8_t *rdram, R5900Context *ctx)
{
    const uint32_t index = ctx->cop0_index & 0x3Fu;
    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(index, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
    }
}

void PS2Runtime::handleTLBWR(uint8_t *rdram, R5900Context *ctx)
{
    const uint32_t entryCount = static_cast<uint32_t>(m_memory.tlbEntryCount());
    if (entryCount == 0)
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    const uint32_t wired = std::min(ctx->cop0_wired, entryCount - 1);
    uint32_t random = ctx->cop0_random % entryCount;
    if (random < wired)
    {
        random = wired;
    }

    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(random, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Keep COP0 bookkeeping in sync with the selected slot.
    ctx->cop0_index = (ctx->cop0_index & ~0x3Fu) | (random & 0x3Fu);
    ctx->cop0_random = (random <= wired) ? (entryCount - 1) : (random - 1);
}

void PS2Runtime::handleTLBP(uint8_t *rdram, R5900Context *ctx)
{
    const int32_t index = m_memory.tlbProbe(ctx->cop0_entryhi & 0xFFFFF000u);
    if (index >= 0)
    {
        ctx->cop0_index = (ctx->cop0_index & ~0x8000003Fu) |
                          (static_cast<uint32_t>(index) & 0x3Fu);
    }
    else
    {
        // MIPS sets probe failure bit (P) in Index[31].
        ctx->cop0_index |= 0x80000000u;
    }
}

void PS2Runtime::clearLLBit(R5900Context *ctx)
{
    // LL/SC reservation is tracked separately from COP0 Status.
    ctx->llbit = 0;
    ctx->lladdr = 0;
}

uint32_t PS2Runtime::alignGuestHeapValue(uint32_t value, uint32_t alignment)
{
    if (alignment == 0)
    {
        return value;
    }

    const uint32_t mask = alignment - 1u;
    if (value > (std::numeric_limits<uint32_t>::max() - mask))
    {
        return std::numeric_limits<uint32_t>::max();
    }
    return (value + mask) & ~mask;
}

bool PS2Runtime::isGuestHeapAlignmentValid(uint32_t alignment)
{
    return alignment != 0u && (alignment & (alignment - 1u)) == 0u;
}

uint32_t PS2Runtime::normalizeGuestHeapAlignment(uint32_t alignment)
{
    if (!isGuestHeapAlignmentValid(alignment))
    {
        return kGuestHeapDefaultAlignment;
    }
    return std::max(alignment, kGuestHeapDefaultAlignment);
}

uint32_t PS2Runtime::clampGuestHeapBase(uint32_t guestBase) const
{
    uint32_t normalized = guestBase;
    if (normalized >= PS2_RAM_SIZE)
    {
        normalized &= PS2_RAM_MASK;
    }
    const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
    return std::min(normalized, hardLimit);
}

uint32_t PS2Runtime::clampGuestHeapLimit(uint32_t guestLimit) const
{
    const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
    if (guestLimit == 0u || guestLimit > hardLimit)
    {
        return hardLimit;
    }
    return guestLimit;
}

void PS2Runtime::resetGuestHeapLocked(uint32_t guestBase, uint32_t guestLimit)
{
    uint32_t base = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    uint32_t limit = clampGuestHeapLimit(guestLimit);
    if (base == 0u)
    {
        const uint32_t fallbackBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kGuestHeapDefaultBase;
        base = alignGuestHeapValue(clampGuestHeapBase(fallbackBase), kGuestHeapDefaultAlignment);
    }

    if (limit <= base)
    {
        base = alignGuestHeapValue(clampGuestHeapBase(m_guestHeapSuggestedBase), kGuestHeapDefaultAlignment);
        limit = clampGuestHeapLimit(0u);
    }

    if (limit <= base)
    {
        base = 0u;
        limit = 0u;
    }

    m_guestHeapBlocks.clear();
    if (limit > base)
    {
        m_guestHeapBlocks.push_back({base, limit - base, true});
    }

    m_guestHeapBase = base;
    m_guestHeapEnd = base;
    m_guestHeapLimit = limit;
    m_guestHeapConfigured = true;
}

void PS2Runtime::ensureGuestHeapInitializedLocked()
{
    if (m_guestHeapConfigured)
    {
        return;
    }

    const uint32_t suggested = (m_guestHeapSuggestedBase == 0u) ? kGuestHeapDefaultBase : m_guestHeapSuggestedBase;
    resetGuestHeapLocked(suggested, clampGuestHeapLimit(0u));
}

int32_t PS2Runtime::findGuestHeapBlockIndexLocked(uint32_t guestAddr) const
{
    const uint32_t normalizedAddr = guestAddr & PS2_RAM_MASK;
    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i)
    {
        const GuestHeapBlock &block = m_guestHeapBlocks[i];
        if (!block.free && block.addr == normalizedAddr)
        {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

uint32_t PS2Runtime::allocateGuestBlockLocked(uint32_t size, uint32_t alignment)
{
    if (size == 0u)
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    if (size > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u)))
    {
        return 0u;
    }

    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u)
    {
        return 0u;
    }

    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i)
    {
        const GuestHeapBlock block = m_guestHeapBlocks[i];
        if (!block.free)
        {
            continue;
        }

        const uint64_t blockStart = block.addr;
        const uint64_t blockEnd = blockStart + static_cast<uint64_t>(block.size);
        const uint32_t alignedAddr = alignGuestHeapValue(block.addr, normalizedAlignment);
        if (alignedAddr < block.addr)
        {
            continue;
        }

        const uint64_t alignedStart = alignedAddr;
        if (alignedStart > blockEnd)
        {
            continue;
        }

        const uint64_t allocEnd = alignedStart + static_cast<uint64_t>(allocSize);
        if (allocEnd > blockEnd)
        {
            continue;
        }

        const uint32_t prefixSize = static_cast<uint32_t>(alignedStart - blockStart);
        const uint32_t suffixSize = static_cast<uint32_t>(blockEnd - allocEnd);

        std::vector<GuestHeapBlock> replacement;
        replacement.reserve(3);
        if (prefixSize > 0u)
        {
            replacement.push_back({block.addr, prefixSize, true});
        }
        replacement.push_back({alignedAddr, allocSize, false});
        if (suffixSize > 0u)
        {
            replacement.push_back({static_cast<uint32_t>(allocEnd), suffixSize, true});
        }

        m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
        m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i),
                                 replacement.begin(),
                                 replacement.end());

        m_guestHeapEnd = std::max(m_guestHeapEnd, static_cast<uint32_t>(allocEnd));
        return alignedAddr;
    }

    return 0u;
}

void PS2Runtime::coalesceGuestHeapLocked()
{
    if (m_guestHeapBlocks.empty())
    {
        return;
    }

    size_t i = 1;
    while (i < m_guestHeapBlocks.size())
    {
        GuestHeapBlock &prev = m_guestHeapBlocks[i - 1];
        GuestHeapBlock &curr = m_guestHeapBlocks[i];
        const uint64_t prevEnd = static_cast<uint64_t>(prev.addr) + static_cast<uint64_t>(prev.size);
        if (prev.free && curr.free && prevEnd == curr.addr)
        {
            prev.size += curr.size;
            m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void PS2Runtime::freeGuestBlockLocked(uint32_t guestAddr)
{
    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0)
    {
        return;
    }

    m_guestHeapBlocks[static_cast<size_t>(index)].free = true;
    coalesceGuestHeapLocked();
}

void PS2Runtime::configureGuestHeap(uint32_t guestBase, uint32_t guestLimit)
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    uint32_t normalizedBase = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    if (normalizedBase == 0u)
    {
        normalizedBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kGuestHeapDefaultBase;
    }
    m_guestHeapSuggestedBase = normalizedBase;
    resetGuestHeapLocked(normalizedBase, guestLimit);
}

uint32_t PS2Runtime::guestMalloc(uint32_t size, uint32_t alignment)
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    return allocateGuestBlockLocked(size, alignment);
}

uint32_t PS2Runtime::guestCalloc(uint32_t count, uint32_t size, uint32_t alignment)
{
    if (count == 0u || size == 0u)
    {
        return 0u;
    }
    if (count > (std::numeric_limits<uint32_t>::max() / size))
    {
        return 0u;
    }

    const uint32_t totalSize = count * size;
    const uint32_t guestAddr = guestMalloc(totalSize, alignment);
    if (guestAddr != 0u)
    {
        uint8_t *rdram = m_memory.getRDRAM();
        if (rdram)
        {
            uint32_t physAddr = guestAddr & PS2_RAM_MASK;
            if (physAddr + totalSize <= PS2_RAM_SIZE)
                std::memset(rdram + physAddr, 0, totalSize);
        }
    }

    return guestAddr;
}

uint32_t PS2Runtime::guestRealloc(uint32_t guestAddr, uint32_t newSize, uint32_t alignment)
{
    if (guestAddr == 0u)
    {
        return guestMalloc(newSize, alignment);
    }
    if (newSize == 0u)
    {
        guestFree(guestAddr);
        return 0u;
    }

    if (newSize > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u)))
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t requestedSize = alignGuestHeapValue(newSize, kGuestHeapDefaultAlignment);

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();

    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0)
    {
        return 0u;
    }

    const size_t blockIndex = static_cast<size_t>(index);
    const uint32_t oldAddr = m_guestHeapBlocks[blockIndex].addr;
    const uint32_t oldSize = m_guestHeapBlocks[blockIndex].size;

    if (requestedSize <= oldSize)
    {
        if (requestedSize < oldSize)
        {
            const uint32_t tailAddr = oldAddr + requestedSize;
            const uint32_t tailSize = oldSize - requestedSize;
            m_guestHeapBlocks[blockIndex].size = requestedSize;
            m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u),
                                     GuestHeapBlock{tailAddr, tailSize, true});
            coalesceGuestHeapLocked();
        }
        return oldAddr;
    }

    if (blockIndex + 1u < m_guestHeapBlocks.size())
    {
        GuestHeapBlock &next = m_guestHeapBlocks[blockIndex + 1u];
        const uint64_t blockEnd = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].addr) +
                                  static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size);
        if (next.free && blockEnd == next.addr)
        {
            const uint64_t combined = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size) +
                                      static_cast<uint64_t>(next.size);
            if (combined >= requestedSize)
            {
                const uint32_t extraNeeded = requestedSize - m_guestHeapBlocks[blockIndex].size;
                m_guestHeapBlocks[blockIndex].size = requestedSize;
                if (next.size == extraNeeded)
                {
                    m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u));
                }
                else
                {
                    next.addr += extraNeeded;
                    next.size -= extraNeeded;
                }
                m_guestHeapEnd = std::max(m_guestHeapEnd, oldAddr + requestedSize);
                return oldAddr;
            }
        }
    }

    const uint32_t newAddr = allocateGuestBlockLocked(newSize, normalizedAlignment);
    if (newAddr == 0u)
    {
        return 0u;
    }

    uint8_t *rdram = m_memory.getRDRAM();
    if (rdram)
    {
        const uint32_t copyBytes = std::min(oldSize, newSize);
        uint32_t dstPhys = newAddr & PS2_RAM_MASK;
        uint32_t srcPhys = oldAddr & PS2_RAM_MASK;
        if (dstPhys + copyBytes <= PS2_RAM_SIZE && srcPhys + copyBytes <= PS2_RAM_SIZE)
            std::memmove(rdram + dstPhys, rdram + srcPhys, copyBytes);
    }

    freeGuestBlockLocked(oldAddr);
    return newAddr;
}

void PS2Runtime::guestFree(uint32_t guestAddr)
{
    if (guestAddr == 0u)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    freeGuestBlockLocked(guestAddr);
}

uint32_t PS2Runtime::guestHeapBase() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapBase : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapEnd() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapEnd : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapLimit() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapLimit : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::reserveAsyncCallbackStack(uint32_t size, uint32_t alignment)
{
    if (size == 0u)
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u)
    {
        return 0u;
    }

    std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
    uint32_t top = m_asyncCallbackStackTop;
    if (top > PS2_RAM_SIZE)
    {
        top = PS2_RAM_SIZE;
    }
    top &= ~(kGuestHeapDefaultAlignment - 1u);

    if (top <= allocSize)
    {
        return 0u;
    }

    uint32_t base = top - allocSize;
    base &= ~(normalizedAlignment - 1u);
    if (base < m_asyncCallbackStackFloor || base >= top)
    {
        return 0u;
    }

    m_asyncCallbackStackTop = base;
    return top - 0x10u;
}

uint8_t PS2Runtime::Load8(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read8(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint16_t PS2Runtime::Load16(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read16(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint32_t PS2Runtime::Load32(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    {
        static const uint32_t watched = []() -> uint32_t
        {
            const char *raw = std::getenv("PS2X_WATCH_READ");
            return raw != nullptr ? static_cast<uint32_t>(std::strtoul(raw, nullptr, 0)) : 0u;
        }();
        static uint32_t readCount = 0u;
        if (watched != 0u && (vaddr & 0x1FFFFFFFu) == (watched & 0x1FFFFFFFu) &&
            readCount++ < 20u)
            std::fprintf(stderr, "[read] addr=0x%08x pc=0x%08x ra=0x%08x value=0x%08x\n",
                         vaddr, ctx->pc, getRegU32(ctx, 31),
                         vaddr < 32u * 1024u * 1024u ? Ps2FastRead32(rdram, vaddr & 0x1FFFFFFFu) : 0u);
    }
    try
    {
        return m_memory.read32(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint64_t PS2Runtime::Load64(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read64(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

__m128i PS2Runtime::Load128(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read128(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return _mm_setzero_si128();
    }
}

namespace
{
    // PS2X_TRACE_DMAC: log guest writes into the DMAC register window so we can
    // see which channels the game actually kicks (and from where).
    void traceDmacWrite(const char *kind, uint32_t vaddr, uint64_t lo, uint64_t hi, R5900Context *ctx)
    {
        static const bool enabled = std::getenv("PS2X_TRACE_DMAC") != nullptr;
        if (!enabled)
            return;
        const uint32_t phys = (vaddr & 0x80000000u) != 0u ? (vaddr & 0x1FFFFFFFu) : vaddr;
        // Track the engine's "channel busy" flag; the SIF1 kick path depends
        // on it and the boot gate waits for a kick that never happens.
        {
            const uint32_t width = (kind[1] == '1' && kind[2] == '2') ? 16u
                                 : (kind[1] == '6') ? 8u
                                 : (kind[1] == '3') ? 4u
                                 : (kind[1] == '1' && kind[2] == '6') ? 2u
                                                                    : 1u;
            if (phys <= 0x77F788u && 0x77F788u < phys + width)
            {
                static uint32_t flagCount = 0u;
                if (flagCount++ < 64u)
                    std::cerr << "[flag788] " << kind << " pc=0x" << std::hex
                              << (ctx ? ctx->pc : 0u) << " addr=0x" << phys
                              << " value=0x" << lo << std::dec << std::endl;
            }
        }
        // Only the channels that matter for the boot gate: SIF0/1/2 and VIF1.
        const bool sifRange = phys >= 0x1000C000u && phys < 0x1000D500u;
        const bool vif1Range = phys >= 0x10009000u && phys < 0x10009060u;
        if (!sifRange && !vif1Range)
            return;
        static uint32_t count = 0u;
        if (count++ >= 800u)
            return;
        std::cerr << "[dmac] " << kind << " pc=0x" << std::hex << (ctx ? ctx->pc : 0u)
                  << " addr=0x" << phys << " lo=0x" << lo << " hi=0x" << hi
                  << std::dec << std::endl;
    }
}

void PS2Runtime::Store8(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint8_t value)
{
    traceDmacWrite("w8", vaddr, value, 0u, ctx);
    ps2TraceGuestWrite(rdram, vaddr, 1u, value, 0u, "WRITE8", ctx);
    try
    {
        m_memory.write8(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store16(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint16_t value)
{
    traceDmacWrite("w16", vaddr, value, 0u, ctx);
    ps2TraceGuestWrite(rdram, vaddr, 2u, value, 0u, "WRITE16", ctx);
    try
    {
        m_memory.write16(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store32(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint32_t value)
{
    // PS2X_TRACE_GIFCHAIN: which guest pc programs the GIF channel?
    {
        static const bool traceGifChain = std::getenv("PS2X_TRACE_GIFCHAIN") != nullptr;
        static uint32_t gifRegWrites = 0u;
        if (traceGifChain && vaddr >= 0x1000A000u && vaddr < 0x1000A100u &&
            gifRegWrites++ < 24u)
            std::fprintf(stderr, "[gifreg] pc=0x%08x addr=0x%08x value=0x%08x a3=0x%08x t0=0x%08x\n",
                         ctx ? ctx->pc : 0u, vaddr, value,
                         ctx ? getRegU32(ctx, 7) : 0u, ctx ? getRegU32(ctx, 8) : 0u);
    }
    traceDmacWrite("w32", vaddr, value, 0u, ctx);
    ps2TraceGuestWrite(rdram, vaddr, 4u, value, 0u, "WRITE32", ctx);
    try
    {
        m_memory.write32(vaddr, value);
        drainCompletedDmacHandlers(rdram);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store64(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint64_t value)
{
    traceDmacWrite("w64", vaddr, value, 0u, ctx);
    ps2TraceGuestWrite(rdram, vaddr, 8u, value, 0u, "WRITE64", ctx);
    try
    {
        m_memory.write64(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store128(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, __m128i value)
{
    alignas(16) uint64_t _parts[2];
    _mm_storeu_si128(reinterpret_cast<__m128i *>(_parts), value);
    traceDmacWrite("w128", vaddr, _parts[0], _parts[1], ctx);
    ps2TraceGuestWrite(rdram, vaddr, 16u, _parts[0], _parts[1], "WRITE128", ctx);
    try
    {
        m_memory.write128(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::kickGifDmaChainFromMMIO(uint8_t *rdram,
                                         R5900Context *ctx,
                                         uint32_t dPcrValue,
                                         uint32_t dStatValue,
                                         uint32_t tadr,
                                         uint32_t chcr)
{
    constexpr uint32_t D_PCR = 0x1000E020u;
    constexpr uint32_t D_STAT = 0x1000E010u;
    constexpr uint32_t GIF_TADR = 0x1000A030u;
    constexpr uint32_t GIF_CHCR = 0x1000A000u;

    ps2TraceGuestWrite(rdram, D_PCR, 4u, dPcrValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_PCR, dPcrValue);
    ps2TraceGuestWrite(rdram, D_STAT, 4u, dStatValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_STAT, dStatValue);
    ps2TraceGuestWrite(rdram, GIF_TADR, 4u, tadr, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(GIF_TADR, tadr);
    ps2TraceGuestWrite(rdram, GIF_CHCR, 4u, chcr, 0u, "WRITE32", ctx);
    if (m_memory.tryProcessNativeGifImageUploadChain(m_gs, tadr, chcr))
    {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    if (m_memory.tryProcessNativeGifPackedChain(m_gs, tadr, chcr))
    {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    m_memory.writeIORegister(GIF_CHCR, chcr);
    m_memory.processPendingTransfers();
    drainCompletedDmacHandlers(rdram);
}

void PS2Runtime::requestStop()
{
    m_stopRequested.store(true, std::memory_order_relaxed);
    if (m_eeScheduler)
    {
        m_eeScheduler->requestStop();
    }
}

bool PS2Runtime::isStopRequested() const
{
    return m_stopRequested.load(std::memory_order_relaxed);
}

EeScheduler &PS2Runtime::eeScheduler()
{
    return *m_eeScheduler;
}

const EeScheduler &PS2Runtime::eeScheduler() const
{
    return *m_eeScheduler;
}

void PS2Runtime::postEeEvent(EeEvent event)
{
    m_eeScheduler->postEvent(event);
}

bool PS2Runtime::eeCheckpointDue(uint32_t cycles) noexcept
{
    if (m_eeScheduler->checkpointDue(cycles))
    {
        ++g_checkpointYieldEpoch;
        return true;
    }
    return false;
}

[[noreturn]] void PS2Runtime::eeWaitVSyncTicks(uint32_t ticks, uint32_t resumePc)
{
    const uint64_t currentTick = m_eeScheduler->currentVSyncTick();
    const uint64_t waitTicks = std::max<uint64_t>(1u, ticks);
    m_eeScheduler->waitVSync(currentTick + waitTicks - 1u,
                             0,
                             [resumePc](R5900Context &context)
                             {
                                 context.pc = resumePc;
                             });
}

void PS2Runtime::addEeExitHandler(int threadId, uint32_t function, uint32_t argument)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers[threadId].push_back({function, argument});
}

std::vector<PS2Runtime::EeExitHandlerRegistration> PS2Runtime::takeEeExitHandlers(int threadId)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    auto it = m_eeExitHandlers.find(threadId);
    if (it == m_eeExitHandlers.end())
    {
        return {};
    }
    auto handlers = std::move(it->second);
    m_eeExitHandlers.erase(it);
    return handlers;
}

void PS2Runtime::removeEeExitHandlers(int threadId)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers.erase(threadId);
}

bool PS2Runtime::findEeSyscallOverride(uint32_t syscallNumber, uint32_t &handler) const
{
    std::lock_guard lock(m_eeKernelStateMutex);
    const auto it = m_eeSyscallOverrides.find(syscallNumber);
    if (it == m_eeSyscallOverrides.end())
    {
        return false;
    }
    handler = it->second;
    return true;
}

void PS2Runtime::setEeSyscallOverride(uint8_t *rdram, uint32_t syscallNumber, uint32_t handler)
{
    constexpr uint32_t kTableBase = 0x80011F80u & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
    const int64_t address = static_cast<int64_t>(kTableBase) + offset;

    std::lock_guard lock(m_eeKernelStateMutex);
    if (handler == 0u)
    {
        m_eeSyscallOverrides.erase(syscallNumber);
    }
    else
    {
        m_eeSyscallOverrides[syscallNumber] = handler;
    }
    if (!rdram || address < 0 || address + 4 > kMirrorLimit)
    {
        return;
    }
    const uint32_t guestAddress = static_cast<uint32_t>(address);
    std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
    if (handler == 0u)
    {
        m_eeSyscallMirrorAddresses.erase(guestAddress);
    }
    else
    {
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::initializeEeKernelState(uint8_t *rdram)
{
    if (!rdram)
    {
        return;
    }
    constexpr uint32_t kTableGuestBase = 0x80011F80u;
    constexpr uint32_t kTableBase = kTableGuestBase & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    constexpr uint32_t kProbeBase = 0x000002F0u;

    std::lock_guard lock(m_eeKernelStateMutex);
    for (const uint32_t address : m_eeSyscallMirrorAddresses)
    {
        const uint32_t zero = 0u;
        std::memcpy(rdram + address, &zero, sizeof(zero));
    }
    m_eeSyscallMirrorAddresses.clear();
    const uint32_t high = kTableGuestBase >> 16;
    const uint32_t low = kTableGuestBase & 0xFFFFu;
    std::memcpy(rdram + kProbeBase, &high, sizeof(high));
    std::memcpy(rdram + kProbeBase + 8u, &low, sizeof(low));
    m_eeSyscallMirrorAddresses.insert(kProbeBase);
    m_eeSyscallMirrorAddresses.insert(kProbeBase + 8u);

    for (const auto &[syscallNumber, handler] : m_eeSyscallOverrides)
    {
        const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
        const int64_t address = static_cast<int64_t>(kTableBase) + offset;
        if (address < 0 || address + 4 > kMirrorLimit)
        {
            continue;
        }
        const uint32_t guestAddress = static_cast<uint32_t>(address);
        std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::HandleIntegerOverflow(R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_INTEGER_OVERFLOW);
}

void PS2Runtime::run()
{
    m_stopRequested.store(false, std::memory_order_relaxed);
    ps2_stubs::resetSifState();
    resetIop();
    ps2_stubs::resetAudioStubState();
    ps2_stubs::resetMpegStubState();
    initializeEeKernelState(m_memory.getRDRAM());
    m_cpuContext.r[4] = _mm_setzero_si128();
    m_cpuContext.r[5] = _mm_setzero_si128();
    m_cpuContext.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(PS2_RAM_SIZE - 0x10u));
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);
    m_debugRa.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)), std::memory_order_relaxed);
    m_debugSp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[29], 0)), std::memory_order_relaxed);
    m_debugGp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[28], 0)), std::memory_order_relaxed);

    RUNTIME_LOG("Starting execution at address 0x" << std::hex << m_cpuContext.pc << std::dec);

    // A blank image to use as a framebuffer
    Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, BLANK);
    Texture2D frameTex = LoadTextureFromImage(blank);
    UnloadImage(blank);

    std::atomic<bool> gameThreadFinished{false};

    std::thread gameThread([&]()
                           {
        ThreadNaming::SetCurrentThreadName("GameThread");
        try
        {
            m_eeScheduler->reset(m_memory.getRDRAM(), m_cpuContext);
            m_eeScheduler->run();
            uint32_t pc = m_debugPc.load(std::memory_order_relaxed);
            RUNTIME_LOG("Game thread returned. PC=0x" << std::hex << pc
                      << " RA=0x" << static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)) << std::dec << std::endl);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Error during program execution: " << e.what() << std::endl;
        }
        catch (...)
        {
            std::cerr << "Error during program execution: unknown exception" << std::endl;
        }
        gameThreadFinished.store(true, std::memory_order_release); });

    const std::string statePath = []() -> std::string
    {
        const char *env = std::getenv("PS2X_STATE_FILE");
        return (env != nullptr && *env != '\0') ? std::string(env) : std::string("socom_ca_slot1.ps2state");
    }();
    std::string pendingAutoLoadState;
    if (const char *loadEnv = std::getenv("PS2X_LOAD_STATE"); loadEnv != nullptr && *loadEnv != '\0')
    {
        pendingAutoLoadState = loadEnv;
    }
    std::string stateBannerText;
    bool stateBannerError = false;
    auto stateBannerUntil = std::chrono::steady_clock::time_point{};

    // A guest stuck inside one call never reaches the tick logger. The dispatch
    // ring buffer is updated on every indirect dispatch, so sampling it shows
    // where execution is orbiting.
    std::thread watchdog;
    static const bool watchdogEnabled = std::getenv("PS2X_WATCHDOG") != nullptr;
    if (g_startPcOverride.load(std::memory_order_relaxed) || watchdogEnabled)
    {
        g_watchdogStop.store(false, std::memory_order_relaxed);
        watchdog = std::thread([this]()
                               {
            std::map<uint32_t, uint32_t> histogram;
            std::map<uint32_t, uint32_t> returnAddressByPc;
            while (!g_watchdogStop.load(std::memory_order_relaxed))
            {
                for (int sample = 0; sample < 20 && !g_watchdogStop.load(std::memory_order_relaxed); ++sample)
                {
                    R5900Context *live = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
                    const uint32_t samplePc = live ? live->pc : m_cpuContext.pc;
                    const uint32_t sampleRa = live ? getRegU32(live, 31) : 0u;
                    histogram[samplePc] += 1u;
                    returnAddressByPc[samplePc] = sampleRa;
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
                std::vector<std::pair<uint32_t, uint32_t>> hot(histogram.begin(), histogram.end());
                std::partial_sort(hot.begin(), hot.begin() + std::min<size_t>(hot.size(), 5u), hot.end(),
                                  [](const auto &a, const auto &b) { return a.second > b.second; });
                std::cerr << "[watchdog] hot:";
                for (size_t i = 0; i < hot.size() && i < 5u; ++i)
                {
                    std::cerr << " 0x" << std::hex << hot[i].first
                              << "(ra=0x" << returnAddressByPc[hot[i].first] << ")" << std::dec
                              << "x" << hot[i].second;
                }
                std::cerr << " trace=" << formatDispatchHistory() << std::endl;

                // The guest is spending its time in the libkernl printf path
                // (0x186A38 accumulates, 0x186490 flushes). Dump its line
                // buffer so the message it keeps printing is visible.
                if (uint8_t *ram = m_memory.getRDRAM())
                {
                    const uint32_t buffer = 0x0090B740u;
                    std::cerr << "[watchdog] guest-stdio: \"";
                    for (uint32_t i = 0; i < 120u; ++i)
                    {
                        const char ch = static_cast<char>(ram[buffer + i]);
                        if (ch == '\0')
                            break;
                        std::cerr << (ch >= 32 && ch < 127 ? ch : '.');
                    }
                    std::cerr << "\"";
                    const uint32_t bump = *reinterpret_cast<const uint32_t *>(ram + 0x007EEE14u);
                    std::cerr << " heapPtr=0x" << std::hex << bump
                              << " heapLimit=0x" << guestHeapLimit()
                              << " arena[c38]=0x" << *reinterpret_cast<const uint32_t *>(ram + 0x007F2C38u)
                              << " arena[c40]=0x" << *reinterpret_cast<const uint32_t *>(ram + 0x007F2C40u)
                              << " arena[c58]=0x" << *reinterpret_cast<const uint32_t *>(ram + 0x007F2C58u)
                              << " arena[c78]=0x" << *reinterpret_cast<const uint32_t *>(ram + 0x007F2C78u)
                              << std::dec << std::endl;
                }

                histogram.clear();
            } });
    }

    uint64_t tick = 0;
    while (!isStopRequested() && !gameThreadFinished.load(std::memory_order_acquire))
    {
        // PS2X_PAD_AUTOCROSS: atravessa os prompts do boot (memory card /
        // intro) sem pad físico. Fora da macro de log: ela some no build rápido.
        static const char *padAutoMode = std::getenv("PS2X_PAD_AUTOCROSS");
        // PS2X_PAD_SCRIPT: sequência fixa de botões; tem precedência.
        const std::optional<PadScript> &padScript = g_padScript;
        if (padScript.has_value() || padAutoMode != nullptr)
        {
            static uint32_t padAutoTick = 0u;
            const uint32_t padTick = padAutoTick++;
            const std::optional<uint16_t> buttons = padScript.has_value()
                                                        ? padScript->buttonsAt(padTick)
                                                        : padautocross::buttonsAt(padTick, padAutoMode);
            if (buttons.has_value())
            {
                // 0x00 is the left stick pushed all the way forward.
                const bool walk = padScript.has_value() && padScript->walkingAt(padTick);
                ps2_stubs::setPadOverrideState(*buttons, 0x80u, walk ? 0x00u : 0x80u, 0x80u, 0x80u);
            }
            else
                ps2_stubs::clearPadOverrideState();
        }
        PS2_IF_AGRESSIVE_LOGS({
            tick++;
            if ((tick % 120) == 0)
            {
                uint64_t curDma = m_memory.dmaStartCount();
                uint64_t curGif = m_memory.gifCopyCount();
                uint64_t curGs = m_memory.gsWriteCount();
                uint64_t curVif = m_memory.vifWriteCount();
                const GSRegisters &gs = m_memory.gs();
                const uint32_t dbgPc = m_debugPc.load(std::memory_order_relaxed);
                const uint32_t dbgRa = m_debugRa.load(std::memory_order_relaxed);
                const uint32_t dbgSp = m_debugSp.load(std::memory_order_relaxed);
                const uint32_t dbgGp = m_debugGp.load(std::memory_order_relaxed);
                const auto eeSnapshot = m_eeScheduler->snapshot();

                RUNTIME_LOG("[run:tick] tick=" << tick
                                               << " pc=0x" << std::hex << dbgPc
                                               << " ra=0x" << dbgRa
                                               << " sp=0x" << dbgSp
                                               << " gp=0x" << dbgGp
                                               << " dispfb1=0x" << gs.dispfb1.load(std::memory_order_relaxed)
                                               << " display1=0x" << gs.display1.load(std::memory_order_relaxed)
                                               << " pmode=0x" << gs.pmode.load(std::memory_order_relaxed)
                                               << std::dec
                                               << " activeThreads=" << eeSnapshot.threads.size()
                                               << " dma=" << curDma
                                               << " gif=" << curGif
                                               << " gsw=" << curGs
                                               << " vif=" << curVif
                                               << std::endl);
                // PS2X_TRACE_THREADS: the guest's boot thread terminates itself
                // with ExitThread (syscall 4) after main returns, which is normal
                // on PS2. Whatever still runs afterwards is the real engine, so
                // list every live thread and what it waits on.
                static const bool traceThreads = std::getenv("PS2X_TRACE_THREADS") != nullptr;
                if (traceThreads && (tick <= 240u || (tick % 1200u) == 0u))
                {
                    for (const auto &thread : eeSnapshot.threads)
                    {
                        std::cerr << "[thread] id=" << thread.id
                                  << " status=" << static_cast<int>(thread.status)
                                  << " wait=" << static_cast<int>(thread.waitReason)
                                  << " waitId=" << thread.waitId
                                  << " entry=0x" << std::hex << thread.entry
                                  << " pc=0x" << thread.pc
                                  << " ra=0x" << thread.ra
                                  << " sp=0x" << thread.sp << std::dec
                                  << " prio=" << thread.currentPriority
                                  << " suspends=" << thread.suspendCount
                                  << " wakeups=" << thread.wakeupCount << std::endl;
                    }
                }
                // Once the guest stops making progress the call ring shows the
                // path that led there (main's last work before exit()).
                if (tick == 240u)
                {
                    dumpGuestCallRing("stall at tick 240");
                    dumpGuestCallHistogram("stall at tick 240");
                }
                // PS2X_DUMP_AT_TICK=<n> + PS2X_DUMP_RDRAM=<path>: one 32 MB dump
                // of guest RAM at that tick, for post-mortem string hunts.
                static const char *dumpPath = std::getenv("PS2X_DUMP_RDRAM");
                static const char *dumpTickRaw = std::getenv("PS2X_DUMP_AT_TICK");
                static const uint32_t dumpTick =
                    (dumpTickRaw != nullptr)
                        ? static_cast<uint32_t>(std::strtoul(dumpTickRaw, nullptr, 0))
                        : 0u;
                if (dumpPath != nullptr && dumpTickRaw != nullptr && tick == dumpTick &&
                    m_memory.getRDRAM() != nullptr)
                {
                    std::ofstream dump(dumpPath, std::ios::binary | std::ios::trunc);
                    if (dump)
                    {
                        dump.write(reinterpret_cast<const char *>(m_memory.getRDRAM()),
                                   PS2_RAM_SIZE);
                        std::cerr << "[dump] rdram at tick " << std::dec << tick
                                  << " -> " << dumpPath << std::endl;
                    }
                }
                // PS2X_DUMP_AT_TICK also flushes the call ring/histogram at that
                // tick, so the engine's steady-state shape is visible.
                if (dumpTickRaw != nullptr && tick == dumpTick)
                {
                    g_guestCallHistogramDumped = false;
                    g_guestCallRingDumped = false;
                    dumpGuestCallHistogram("at dump tick");
                    dumpGuestCallRing("at dump tick");
                    // Where each EE thread sits: a thread parked on a semaphore
                    // that never fires is the usual reason for a silent stall.
                    const EeKernelSnapshot kernel = m_eeScheduler->snapshot();
                    std::cerr << "[ee-state] running=" << kernel.runningThreadId
                              << " threads=" << kernel.threads.size()
                              << " semaphores=" << kernel.semaphores.size() << std::endl;
                    for (const EeThreadSnapshot &thread : kernel.threads)
                        std::cerr << "[ee-state] tid=" << thread.id
                                  << " pc=0x" << std::hex << thread.pc
                                  << " ra=0x" << thread.ra
                                  << " entry=0x" << thread.entry
                                  << std::dec << " status=" << static_cast<int>(thread.status)
                                  << " wait=" << static_cast<int>(thread.waitReason)
                                  << " waitId=" << thread.waitId
                                  << " suspend=" << thread.suspendCount << std::endl;
                    for (const EeSemaphoreSnapshot &semaphore : kernel.semaphores)
                        std::cerr << "[ee-state] sema id=" << semaphore.id
                                  << " count=" << semaphore.count
                                  << " max=" << semaphore.maxCount
                                  << " waiters=" << semaphore.waiters << std::endl;
                }
                // PS2X_DUMP_VRAM=<path>: GS VRAM at the same tick, to tell an
                // accepted texture upload from a dropped one.
                static const char *dumpVramPath = std::getenv("PS2X_DUMP_VRAM");
                if (dumpVramPath != nullptr && dumpTickRaw != nullptr && tick == dumpTick &&
                    m_memory.getGSVRAM() != nullptr)
                {
                    std::ofstream dump(dumpVramPath, std::ios::binary | std::ios::trunc);
                    if (dump)
                    {
                        dump.write(reinterpret_cast<const char *>(m_memory.getGSVRAM()),
                                   PS2_GS_VRAM_SIZE);
                        std::cerr << "[dump] vram at tick " << std::dec << tick
                                  << " -> " << dumpVramPath << std::endl;
                    }
                }
static const bool traceGuestStdio = std::getenv("PS2X_TRACE_GUEST_STDIO") != nullptr;
                if (traceGuestStdio)
                {
                    const uint8_t *ram = m_memory.getRDRAM();
                    std::cerr << "[guest-stdio] \"";
                    for (uint32_t offset = 0; offset < 200u && ram; ++offset)
                    {
                        const char ch = static_cast<char>(ram[0x0090B740u + offset]);
                        if (ch == '\0')
                        {
                            break;
                        }
                        std::cerr << (ch >= 32 && ch < 127 ? ch : '.');
                    }
                    std::cerr << "\"" << std::endl;
                }

            }
        });
        {
            std::lock_guard<std::mutex> lock(m_dbcPad2Mutex);
            uint8_t *ram = m_memory.getRDRAM();
            if (ram != nullptr && !m_dbcPad2Sockets.empty())
            {
                const uint32_t tbl = s_dbcStatusTableAddr.load(std::memory_order_acquire);
                const uint32_t tblPhys = tbl & 0x1FFFFFFFu;
                if (tbl != 0u && tblPhys + 4u <= PS2_RAM_SIZE)
                {
                    const uint32_t connected = 1u;
                    std::memcpy(ram + tblPhys, &connected, sizeof(connected));
                }
                for (auto &sock : m_dbcPad2Sockets)
                {
                    uint16_t buttons = 0xFFFFu;
                    uint8_t rx = 0x80u;
                    uint8_t ry = 0x80u;
                    uint8_t lx = 0x80u;
                    uint8_t ly = 0x80u;
                    ps2_stubs::sampleHostPadInput(static_cast<int>(sock.port), buttons, rx, ry, lx, ly);
                    const uint32_t targetAddr = (sock.seq & 1u) ? sock.buf2 : sock.buf1;
                    const uint32_t seq = ++sock.seq;
                    const uint32_t phys = targetAddr & 0x1FFFFFFFu;
                    if (targetAddr != 0u && phys + 0x80u <= PS2_RAM_SIZE)
                    {
                        uint8_t buf[0x80]{};
                        buf[0x00] = 1u;  // SCE_PAD2_STATE_READY
                        buf[0x01] = 0u;  // reqState complete
                        buf[0x02] = 18u; // libpad2 data length (no 0x00/0x79 prefix)
                        buf[0x03] = 5u;  // 5-byte button profile bitmask length
                        const uint32_t okStatus = 1u;
                        std::memcpy(buf + 0x04, &okStatus, sizeof(okStatus));
                        buf[0x1C + 0] = static_cast<uint8_t>(buttons & 0xFFu);
                        buf[0x1C + 1] = static_cast<uint8_t>((buttons >> 8) & 0xFFu);
                        buf[0x1C + 2] = rx;
                        buf[0x1C + 3] = ry;
                        buf[0x1C + 4] = lx;
                        buf[0x1C + 5] = ly;
                        buf[0x1C + 6] = ((buttons & (1u << 5)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 7] = ((buttons & (1u << 7)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 8] = ((buttons & (1u << 4)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 9] = ((buttons & (1u << 6)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 10] = ((buttons & (1u << 12)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 11] = ((buttons & (1u << 13)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 12] = ((buttons & (1u << 14)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 13] = ((buttons & (1u << 15)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 14] = ((buttons & (1u << 10)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 15] = ((buttons & (1u << 8)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 16] = ((buttons & (1u << 11)) == 0u) ? 0xFFu : 0u;
                        buf[0x1C + 17] = ((buttons & (1u << 9)) == 0u) ? 0xFFu : 0u;
                        // libpad2 profile bitmask: 5 bytes right after the
                        // 18-byte data block (FUN_001aa1c0 reads 40 bits and
                        // builds the game's 40-slot button table).
                        buf[0x1C + 18] = 0xFFu;
                        buf[0x1C + 19] = 0xFFu;
                        buf[0x1C + 20] = 0xFFu;
                        buf[0x1C + 21] = 0xFFu;
                        buf[0x1C + 22] = 0x00u;
                        static const bool traceMouse = std::getenv("PS2X_TRACE_MOUSE") != nullptr;
                        if (traceMouse && (rx != 0x80u || ry != 0x80u))
                            std::fprintf(stderr, "[mouse:pad] socks=%zu port=%u buf=%08X rx=%02X ry=%02X seq=%u\n",
                                         m_dbcPad2Sockets.size(), sock.port, targetAddr, rx, ry, seq);
                        std::memcpy(ram + phys, buf, 0x7Cu);
                        std::atomic_thread_fence(std::memory_order_release);
                        std::memcpy(ram + phys + 0x7Cu, &seq, sizeof(seq));
                    }
                }
            }
        }
        uint32_t presentWidth = FB_WIDTH;
        uint32_t presentHeight = DEFAULT_DISPLAY_HEIGHT;
        Texture2D drawTex = frameTex;
        UploadFrame(frameTex, this, presentWidth, presentHeight, drawTex);

        BeginDrawing();
        ClearBackground(BLACK);
        const float srcWidth = static_cast<float>(std::max<uint32_t>(1u, presentWidth));
        const float srcHeight = static_cast<float>(std::max<uint32_t>(1u, presentHeight));
        const float screenWidth = static_cast<float>(GetScreenWidth());
        const float screenHeight = static_cast<float>(GetScreenHeight());
        bool wide = false;
        if (ps2_widescreen::socomLoaded().load())
        {
            static const bool forceWide = ps2_widescreen::requested(std::getenv("PS2X_WIDESCREEN"));
            if (forceWide)
                ps2_widescreen::forceWide(m_memory.getRDRAM(), PS2_RAM_SIZE);
            wide = ps2_widescreen::gameIsWide(m_memory.getRDRAM(), PS2_RAM_SIZE);
            if (g_targetFps.has_value())
                ps2_target_fps::apply(m_memory.getRDRAM(), PS2_RAM_SIZE, *g_targetFps);
        }
        const ps2_widescreen::PresentRect fit =
            ps2_widescreen::presentRect(screenWidth, screenHeight, srcWidth, srcHeight, wide);
        const Rectangle srcRect{0.0f, 0.0f, srcWidth, srcHeight};
        const Rectangle dstRect{fit.x, fit.y, fit.width, fit.height};
        DrawTexturePro(drawTex, srcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        if (!pendingAutoLoadState.empty() && m_eeScheduler->snapshot().threads.size() >= 5u)
        {
            m_eeScheduler->requestLoadState(pendingAutoLoadState);
            pendingAutoLoadState.clear();
        }
        if (IsKeyPressed(KEY_F1))
        {
            m_eeScheduler->requestSaveState(statePath);
        }
        if (IsKeyPressed(KEY_F2))
        {
            m_eeScheduler->requestLoadState(statePath);
        }
        ps2_pccontrols::CameraShoulder cameraShoulder = ps2_pccontrols::CameraShoulder::Center;
        double lastShoulderChangeSec = -10.0;
        {
            static const bool pcControls = std::getenv("PS2X_PC_CONTROLS") != nullptr;
            static bool cursorLocked = pcControls;
            static bool cursorInit = false;
            if (pcControls && !cursorInit)
            {
                cursorInit = true;
                DisableCursor();
            }
            if (IsKeyPressed(KEY_F8))
            {
                cursorLocked = !cursorLocked;
                if (cursorLocked)
                    DisableCursor();
                else
                    EnableCursor();
            }
            if (pcControls)
            {
                ps2_pccontrols::getSharedShoulder(ps2_pccontrols::sharedPaceState(),
                                                  cameraShoulder, lastShoulderChangeSec);
                ps2_pccontrols::addWheelDelta(ps2_pccontrols::sharedPaceState(),
                                              static_cast<int32_t>(std::lround(GetMouseWheelMove())));
            }
            if ((pcControls || std::getenv("PS2X_MOUSE_AIM") != nullptr) && IsWindowFocused())
            {
                const Vector2 md = GetMouseDelta();
                ps2_pccontrols::addMouseDelta(ps2_pccontrols::sharedPaceState(), md.x, md.y);
            }
        }
        if (std::getenv("PS2X_PACE_METER") != nullptr)
        {
            const double nowSec = std::chrono::duration<double>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            ps2_pccontrols::PcControlsState paceSnap;
            {
                auto &shared = ps2_pccontrols::sharedPaceState();
                std::lock_guard<std::mutex> lock(shared.mutex);
                paceSnap = shared.state;
            }
            const float alpha = ps2_pccontrols::paceMeterAlpha(paceSnap, nowSec);
            const int rulerX = static_cast<int>(dstRect.x + dstRect.width * 0.045f);
            const int rulerBottom = static_cast<int>(dstRect.y + dstRect.height * 0.78f);
            if (alpha > 0.01f)
            {
                const int rulerH = std::max(72, static_cast<int>(dstRect.height * 0.24f));
                const int rulerTop = rulerBottom - rulerH;
                const unsigned char a = static_cast<unsigned char>(std::lround(alpha * 235.0f));
                const Color olive{195, 225, 140, a};
                const Color tickCol{195, 225, 140, static_cast<unsigned char>(a / 2)};
                DrawRectangle(rulerX - 1, rulerTop, 2, rulerH, olive);
                for (int i = 0; i <= 4; ++i)
                {
                    const int ty = rulerTop + (rulerH * i) / 4;
                    DrawLine(rulerX - 6, ty, rulerX + 6, ty, tickCol);
                }
                const float norm = (paceSnap.moveScale - ps2_pccontrols::kMinMoveScale) /
                                   (ps2_pccontrols::kMaxMoveScale - ps2_pccontrols::kMinMoveScale);
                const int needleY = rulerBottom - static_cast<int>(std::lround(std::clamp(norm, 0.0f, 1.0f) * rulerH));
                DrawTriangle(Vector2{static_cast<float>(rulerX + 3), static_cast<float>(needleY)},
                             Vector2{static_cast<float>(rulerX + 12), static_cast<float>(needleY + 5)},
                             Vector2{static_cast<float>(rulerX + 12), static_cast<float>(needleY - 5)},
                             olive);
                char paceBuf[16];
                std::snprintf(paceBuf, sizeof(paceBuf), "%d", static_cast<int>(std::lround(paceSnap.moveScale * 100.0f)));
                DrawText(paceBuf, rulerX + 16, needleY - 8, 16, olive);
            }
            const bool recentShoulder = (nowSec - lastShoulderChangeSec) < 1.5;
            if (recentShoulder || cameraShoulder != ps2_pccontrols::CameraShoulder::Center)
            {
                const float camAlpha = recentShoulder ? 1.0f : ps2_pccontrols::kIdlePaceAlpha;
                const unsigned char ca = static_cast<unsigned char>(std::lround(camAlpha * 235.0f));
                DrawText(ps2_pccontrols::cameraShoulderLabel(cameraShoulder), rulerX - 4, rulerBottom + 10, 14, Color{195, 225, 140, ca});
            }
        }
        if (m_eeScheduler->consumeStateBanner(stateBannerText, stateBannerError))
        {
            stateBannerUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
        }
        if (!stateBannerText.empty() && std::chrono::steady_clock::now() < stateBannerUntil)
        {
            DrawRectangle(8, 8, static_cast<int>(stateBannerText.size()) * 11 + 16, 28, Fade(BLACK, 0.75f));
            DrawText(stateBannerText.c_str(), 16, 13, 18, stateBannerError ? RED : GREEN);
        }
        // The game gives no sign that the mic is live while the button is held.
        if (const auto banner = ps2_mic::talkBanner(ps2_mic::sharedTalkIndicator()))
        {
            const int boxX = GetScreenWidth() / 2 - 100;
            const int boxY = GetScreenHeight() - 72;
            DrawRectangle(boxX, boxY, 200, 48, Fade(BLACK, 0.75f));
            DrawCircle(boxX + 22, boxY + 18, 8.0f, RED);
            DrawText(banner->text.c_str(), boxX + 42, boxY + 9, 20, RAYWHITE);
            DrawRectangle(boxX + 12, boxY + 34, std::min(banner->levelPercent * 2, 176), 6, GREEN);
        }
        if (m_debugUiInitialized && m_debugUiDrawCallback)
        {
            m_debugUiDrawCallback(*this, m_debugUiUserData);
        }
        {
            static uint64_t flipsAtWindowStart = 0u;
            static uint64_t vblanksAtWindowStart = 0u;
            static auto perfWindowStart = std::chrono::steady_clock::now();
            static double lastGuestFps = 0.0;
            static char perfOverlay[128] = "FPS: ...";
            static const std::optional<uint32_t> frameCounterOffset = guestFrameCounterOffset();
            static guestframes::FrameCounterWindow frameCounterWindow;

            const auto now = std::chrono::steady_clock::now();
            const double elapsedMs =
                std::chrono::duration<double, std::milli>(now - perfWindowStart).count();
            if (elapsedMs >= 500.0)
            {
                extern uint64_t ps2GsConsumeFinishCount();
                const uint64_t finishEvents = ps2GsConsumeFinishCount();
                const uint64_t flipTotal = m_memory.displayFlips.count();
                const uint64_t vblankTotal = m_memory.gs().vsyncTick.load(std::memory_order_acquire);
                const uint64_t guestFlips = flipTotal - flipsAtWindowStart;
                const double dtSec = elapsedMs / 1000.0;
                const std::optional<uint32_t> gameFrames = guestframes::sampleFrames(
                    frameCounterWindow, m_memory.getRDRAM(), frameCounterOffset, dtSec);
                // FINISH is the fallback: a game may send several per frame.
                const uint64_t frames = gameFrames.has_value()
                    ? *gameFrames : ((guestFlips > 0u) ? guestFlips : finishEvents);
                const char *const frameSource =
                    gameFrames.has_value() ? "game" : (guestFlips > 0u ? "flip" : "finish");
                // A savestate load rewinds the tick: report 0 for that window.
                const double vblankHz = vblankTotal >= vblanksAtWindowStart
                    ? static_cast<double>(vblankTotal - vblanksAtWindowStart) / dtSec : 0.0;
                flipsAtWindowStart = flipTotal;
                vblanksAtWindowStart = vblankTotal;
                lastGuestFps = static_cast<double>(frames) / dtSec;
                const double vu1Pct =
                    (static_cast<double>(s_perfVu1Us.exchange(0u, std::memory_order_relaxed)) / 1000.0) /
                    elapsedMs * 100.0;
                const double gifPct =
                    (static_cast<double>(s_perfGifUs.exchange(0u, std::memory_order_relaxed)) / 1000.0) /
                    elapsedMs * 100.0;
                std::snprintf(perfOverlay, sizeof(perfOverlay),
                              "FPS: %.1f %s (host %d) | VU1+GS: %.0f%% | GIF: %.0f%%",
                              lastGuestFps, frameSource, GetFPS(), vu1Pct, gifPct);
                perfWindowStart = now;
                if (std::getenv("PS2X_TRACE_FPS") != nullptr)
                {
                    // 500 ms windows hold ~2 frames at 4 FPS, so FPS above is
                    // quantized to 2.0; the cumulative ms/frame is not.
                    static uint64_t totalFrames = 0u;
                    static double totalMs = 0.0;
                    totalFrames += frames;
                    totalMs += elapsedMs;
                    std::fprintf(stderr, "[perf] %s | avg %.1f ms/frame (%llu frames) | vblank %.1f/s"
                                 " | flips %.1f/s finish %.1f/s\n",
                                 perfOverlay,
                                 totalFrames > 0u ? totalMs / static_cast<double>(totalFrames) : 0.0,
                                 static_cast<unsigned long long>(totalFrames), vblankHz,
                                 static_cast<double>(guestFlips) / dtSec,
                                 static_cast<double>(finishEvents) / dtSec);
                }
            }

            const int textW = MeasureText(perfOverlay, 18);
            const int boxX = GetScreenWidth() - textW - 24;
            DrawRectangle(boxX, 8, textW + 16, 28, Fade(BLACK, 0.75f));
            DrawText(perfOverlay, boxX + 8, 13, 18,
                     lastGuestFps >= 25.0 ? GREEN : (lastGuestFps >= 10.0 ? YELLOW : RED));
        }
        EndDrawing();

        if (WindowShouldClose() || g_hostQuitSignal != 0)
        {
            RUNTIME_LOG("[run] window close requested, breaking out of loop");
            requestStop();
            break;
        }
    }

    requestStop();
    g_watchdogStop.store(true, std::memory_order_relaxed);
    if (watchdog.joinable())
    {
        watchdog.join();
    }

    if (gameThread.joinable())
    {
        gameThread.join();
    }

    if (m_debugUiInitialized && m_debugUiShutdownCallback)
    {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }
    UnloadTexture(frameTex);
    CloseWindow();

    RUNTIME_LOG("[run] exiting loop");
}
