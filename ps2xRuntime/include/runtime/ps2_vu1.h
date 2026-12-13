#ifndef PS2_VU1_H
#define PS2_VU1_H

#include <array>
#include <vector>
#include <cstdint>
#include <cstring>

#include "runtime/gs/gs_unclipped_note.h"

class GS;
class PS2Memory;

struct VU1State
{
    float vf[32][4];
    int32_t vi[16];
    float acc[4];
    float q;
    float p;
    float i;
    uint32_t r;
    uint32_t pc;
    uint32_t mac;
    uint32_t clip;
    uint32_t status;
    uint64_t cycles;
    bool ebit;
    bool haltAfterDelaySlot;
    bool dBitEnabled;
    bool tBitEnabled;
    bool stoppedByD;
    bool stoppedByT;
    uint32_t top;  // VIF TOP visible to XTOP
    uint32_t itop; // VIF ITOP visible to XITOP

    bool branchPending;
    uint32_t branchTarget;
    uint32_t branchDelay;
};

class VU1Interpreter
{
public:
    enum class Unit : uint8_t
    {
        VU0,
        VU1
    };

    explicit VU1Interpreter(Unit unit = Unit::VU1);

    void reset();
    // For a caller that overwrites the whole state and then calls execute(),
    // which resets the scheduler itself: only the clock is left to rewind.
    void restartCycles() { m_cycle = 0; }

    void execute(uint8_t *vuCode, uint32_t codeSize,
                 uint8_t *vuData, uint32_t dataSize,
                 GS &gs, PS2Memory *memory = nullptr,
                 uint32_t startPC = 0, uint32_t top = 0, uint32_t itop = 0,
                 uint32_t maxCycles = 65536);

    void resume(uint8_t *vuCode, uint32_t codeSize,
                uint8_t *vuData, uint32_t dataSize,
                GS &gs, PS2Memory *memory = nullptr,
                uint32_t top = 0, uint32_t itop = 0, uint32_t maxCycles = 65536);

    // PS2X_VU1_FAST: skip per-register latency tracking (VF/VI/ACC commit at
    // issue). Q/P/FDIV/XGKICK stalls and the flag pipelines stay exact.
    void setFastTiming(bool enabled) { m_fastTiming = enabled; }

    // PS2X_VU1_FLAG_SHORTCUT: skip the long double flag math when the float
    // result already proves it (see ps2_vu1_flag_shortcut.h). Bit exact.
    void setFlagShortcut(bool enabled) { m_flagShortcut = enabled; }

    // PS2X_VU1_DOUBLE_FLAGS: classify FMAC results in double instead of the
    // slow x87 long double. Bit exact; boundary values fall back.
    void setDoubleFlags(bool enabled) { m_doubleFlags = enabled; }

    // PS2X_VU1_SIMD_FLAGS: classify the four FMAC lanes at once. Bit exact;
    // boundary values fall back to the scalar path.
    void setSimdFlags(bool enabled) { m_simdFlags = enabled; }

    // PS2X_VU1_LAZY_FLAGS: compiled FMACs whose MAC nobody can read only merge
    // their sticky bits. Generated code marks them through m_flagsUnread.
    void setLazyFlags(bool enabled) { m_lazyFlags = enabled; }
    // PS2X_VU1_SKIP_UNREAD_FLAGS: skip double/SIMD flag classification and
    // sticky status updates on unread FMACs, keeping only PS2 float clamping.
    void setSkipUnreadFlags(bool enabled)
    {
        m_skipUnreadFlags = enabled;
        if (enabled)
            m_lazyFlags = true;
    }
    void markFlagsUnread(bool unread) { m_flagsUnread = unread && m_lazyFlags; }

    // PS2X_VU1_LEAN_RESET: stop zeroing the 64 KB XGKICK buffer, whose bytes
    // are always written before they are read. Bit exact.
    void setLeanReset(bool enabled) { m_leanReset = enabled; }

    // PS2X_VU1_GPU_CLIP: compiled code skips the microprogram's clipper and
    // the GL backend clips instead (ps2_vu1_clip_pass.h). Not bit exact.
    void setClipPassThrough(bool enabled) { m_clipPassThrough = enabled; }

    // PS2X_VU1_NATIVE: compiled code runs vertex commands as plain C++
    // (ps2_vu1_native.h). Needs SKIP_UNREAD_FLAGS.
    void setNativeVertices(bool enabled) { m_nativeVertices = enabled; }

    // PS2X_VU1_GPU_VERTICES: capture vertex batches on VU1 and run
    // transform/light/fog/clamp in the GLSL vertex shader.
    void setGpuVertices(bool enabled) { m_gpuVertices = enabled; }
    // PS2X_VU1_GPU_PASSES: also run op58 and op46 extra passes in the shader.
    void setGpuPasses(bool enabled) { m_gpuPasses = enabled; }
    bool hasPendingGpuBatch() const { return m_pendingGpuBatch.active; }
    bool runNativeCommandForTest(uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory);

    // PS2X_VU1_AOT: run pairs compiled ahead of time when the code hash matches.
    void setCompiled(bool enabled) { m_useCompiled = enabled; }
    uint64_t compiledPairs() const { return m_compiledPairs; }

    // Diverts XGKICK packets into `sink`; `submit` keeps the real GIF path.
    void setPacketCapture(std::vector<std::vector<uint8_t>> *sink, bool submit)
    {
        m_packetSink = sink;
        m_submitPackets = submit;
    }

    VU1State &state() { return m_state; }
    const VU1State &state() const { return m_state; }

private:
    enum Pipeline : uint8_t
    {
        PipelineNone = 0,
        PipelineFmac,
        PipelineLsu,
        PipelineFdiv,
        PipelineEfu,
        PipelineIalu,
        PipelineBranch,
        PipelineXgkick
    };

    struct VfAccess
    {
        uint8_t reg = 0;
        uint8_t lanes = 0;
    };

    struct InstructionUsage
    {
        std::array<VfAccess, 2> vfRead{};
        VfAccess vfWrite{};
        uint8_t vfReadCount = 0;
        uint16_t viRead = 0;
        uint16_t viWrite = 0;
        uint8_t accRead = 0;
        uint8_t accWrite = 0;
        uint8_t latency = 0;
        uint8_t vfLatency = 0;
        uint8_t viLatency = 0;
        Pipeline pipeline = PipelineNone;
        bool waitQ = false;
        bool waitP = false;
        bool readsClip = false;
        bool writesClip = false;
        bool delaysNextBranchRead = false;
        bool reserved = false;
    };

    struct DecodedInstructionPair
    {
        uint32_t lower = 0;
        uint32_t upper = 0;
        InstructionUsage lowerUsage{};
        InstructionUsage upperUsage{};
        bool iBit = false;
        bool eBit = false;
        bool mBit = false;
        bool dBit = false;
        bool tBit = false;
        uint8_t upperVfShadowReg = 0;
        uint8_t suppressedLowerVf = 0;
    };

    struct FlagPipelineEntry
    {
        uint64_t readyCycle = 0;
        uint64_t issueCycle = 0;
        uint32_t mac = 0;
        uint32_t status = 0;
        uint32_t extraSticky = 0;
        uint32_t clip = 0;
        bool valid = false;
        bool writesMac = false;
        bool writesStatus = false;
        bool writesSticky = false;
        bool writesClip = false;
    };

    struct ScalarPipelineEntry
    {
        uint64_t readyCycle = 0;
        float value = 0.0f;
        uint32_t statusDi = 0;
        bool valid = false;
    };

    struct PendingStore
    {
        uint64_t readyCycle = 0;
        uint32_t address = 0;
        std::array<uint32_t, 4> words{};
        uint8_t laneMask = 0;
        bool valid = false;
    };

    struct PendingVfWrite
    {
        uint64_t readyCycle = 0;
        uint64_t sequence = 0;
        std::array<float, 4> value{};
        uint8_t reg = 0;
        uint8_t laneMask = 0;
        bool valid = false;
    };

    struct PendingViWrite
    {
        uint64_t readyCycle = 0;
        uint64_t sequence = 0;
        int32_t value = 0;
        uint8_t reg = 0;
        bool valid = false;
    };

    struct PendingAccWrite
    {
        uint64_t readyCycle = 0;
        uint64_t sequence = 0;
        std::array<float, 4> value{};
        uint8_t laneMask = 0;
        bool valid = false;
    };

    struct XgkickPipeline
    {
        static constexpr uint32_t kBufferSize = 0x10000u;
        std::array<uint8_t, kBufferSize> packet{};
        uint32_t sourceAddress = 0;
        uint32_t totalBytes = 0;
        uint32_t copiedBytes = 0;
        uint32_t currentTagEnd = 0;
        uint32_t cycleCredit = 0;
        uint64_t issueCycle = 0;
        bool active = false;
        bool currentTagEop = false;

        void clearTransfer()
        {
            sourceAddress = totalBytes = copiedBytes = currentTagEnd = cycleCredit = 0u;
            issueCycle = 0u;
            active = currentTagEop = false;
        }
    };

    static constexpr uint32_t kFmacLatency = 4u;
    static constexpr uint32_t kAccForwardLatency = 1u;
    static constexpr uint32_t kMaxFlagEntries = 8u;
    static constexpr uint32_t kMaxPendingStores = 8u;
    static constexpr uint32_t kMaxPendingVfWrites = 16u;
    static constexpr uint32_t kMaxPendingViWrites = 8u;
    static constexpr uint32_t kMaxPendingAccWrites = 8u;
    static constexpr uint32_t kMaxDecodedPairs = 0x4000u / 8u;

    Unit m_unit;
    VU1State m_state;
    std::array<DecodedInstructionPair, kMaxDecodedPairs> m_decodedCodeCache{};
    const uint8_t *m_cachedVuCode = nullptr;
    const PS2Memory *m_cachedMemory = nullptr;
    uint32_t m_cachedCodeSize = 0;
    uint64_t m_cachedCodeGeneration = 0;
    bool m_decodedCodeCacheValid = false;

    std::array<FlagPipelineEntry, kMaxFlagEntries> m_flagPipeline{};
    ScalarPipelineEntry m_fdiv{};
    std::array<ScalarPipelineEntry, 2> m_efu{};
    std::array<PendingStore, kMaxPendingStores> m_storePipeline{};
    std::array<PendingVfWrite, kMaxPendingVfWrites> m_vfWritePipeline{};
    std::array<PendingViWrite, kMaxPendingViWrites> m_viWritePipeline{};
    std::array<PendingAccWrite, kMaxPendingAccWrites> m_accWritePipeline{};
    XgkickPipeline m_xgkick{};
    bool m_fastTiming = false;
    bool m_flagShortcut = false;
    bool m_doubleFlags = false;
    bool m_simdFlags = false;
    bool m_lazyFlags = false;
    bool m_skipUnreadFlags = false;
    bool m_flagsUnread = false;
    bool m_leanReset = false;
    bool m_clipPassThrough = false;
    bool m_nativeVertices = false;
    bool m_gpuVertices = false;
    bool m_gpuPasses = false;
    struct PendingGpuBatch
    {
        bool active = false;
        int32_t top = 0;
        int32_t vertexCount = 0;
        float vf1[4]{};
        float vf2[4]{};
        float vf3[4]{};
        float vf4[4]{};
        float colourScale[4]{};
        float fogPoint[4]{};
        float fogScale[4]{};
        float lightDir[3][4]{};
        float lightCol[3][4]{};
        float ambient[4]{};
        float detailRef[4]{};
        float detailDirAlpha[4]{};
        float detailProj[4][4]{};
        float uvScale = 1.0f;
        float lightIntensity = 0.0f;
        uint32_t flags = 0u;
    } m_pendingGpuBatch{};
    // The transformed buffer holds a triangle that went past the clipper;
    // m_clipPassPlanes are its clip plane distances, for every kick of it.
    bool m_clipPassLive = false;
    std::array<gsunclipped::PlaneDistances, 3> m_clipPassPlanes{};
    // The XGKICK in flight carries that triangle; m_kickNote goes ahead of it.
    bool m_kickUnclipped = false;
    gsunclipped::TriangleNote m_kickNote{};
    bool m_useCompiled = false;
    bool m_checkedCodeMatches = false;
    uint64_t m_checkedCodeGeneration = ~0ull;
    uint64_t m_checkedCodeHash = 0u;
    uint64_t m_compiledPairs = 0;
    std::vector<std::vector<uint8_t>> *m_packetSink = nullptr;
    bool m_submitPackets = true;
    // Bit i set <=> slot i of the matching pipeline is valid. Lets
    // commitReadyPipelines visit only occupied slots instead of all 51.
    uint32_t m_flagMask = 0;
    uint32_t m_storeMask = 0;
    uint32_t m_vfMask = 0;
    uint32_t m_viMask = 0;
    uint32_t m_accMask = 0;
    std::array<std::array<uint64_t, 4>, 32> m_vfReady{};
    std::array<uint64_t, 16> m_viReady{};
    std::array<uint64_t, 4> m_accReady{};
    std::array<std::array<uint64_t, 4>, 32> m_vfLatestWrite{};
    std::array<uint64_t, 16> m_viLatestWrite{};
    std::array<uint64_t, 4> m_accLatestWrite{};

    uint64_t m_cycle = 0;
    uint64_t m_nextWriteSequence = 0;
    uint64_t m_efuResourceReady = 0;
    uint32_t m_workingClip = 0;
    uint32_t m_currentUpperInstruction = 0;
    int32_t m_viBranchBackupValue = 0;
    uint8_t m_viBranchBackupReg = 0;
    bool m_viBranchBackupValid = false;
    uint8_t *m_activeVuData = nullptr;
    uint32_t m_activeVuDataSize = 0;
    GS *m_activeGs = nullptr;
    PS2Memory *m_activeMemory = nullptr;
    bool m_stopRequested = false;
    bool m_pendingHaltD = false;
    bool m_pendingHaltT = false;

    enum class StepOutcome : uint8_t
    {
        Running,
        Stopped,
        Ended,
        NotCompiled
    };

    struct RunContext
    {
        uint32_t codeSize;
        uint8_t *vuData;
        uint32_t dataSize;
        GS &gs;
        PS2Memory *memory;
        uint64_t budgetEnd;
        bool inventoryOn;
        const uint8_t *vuCode = nullptr;
    };

    StepOutcome stepPair(const DecodedInstructionPair &decoded, const RunContext &context);
    bool passClipperThrough(const RunContext &context);
    bool runNativeCommand(const RunContext &context);
    void materializePendingGpuBatch(const RunContext &context);
    void kickWholePacket(uint32_t qword, uint32_t bytes);
    void noteUnclippedKick(uint32_t qwordAddress);
    bool submitUnclippedKick();
    // True when no state needs the per-pair work that compiled blocks skip.
    bool compiledStateReady() const
    {
        return !m_efu[0].valid && !m_efu[1].valid && compiledStateReadyBesidesP();
    }
    // --pending-p-blocks: one P in flight is fine, only interpreted pairs read
    // it. Two could reach a late commit together and land out of order.
    bool compiledStateReadyBesidesP() const
    {
        return (m_vfMask | m_viMask | m_accMask) == 0u && !(m_efu[0].valid && m_efu[1].valid) &&
               !m_state.branchPending && !m_state.ebit &&
               !m_state.haltAfterDelaySlot && !m_viBranchBackupValid && !m_stopRequested;
    }
    bool compiledCodeMatches(const uint8_t *vuCode, uint32_t codeSize, const PS2Memory *memory);

    // Defined by ps2_vu1_aot_stub.cpp, or by the generated file in an AOT build.
    static uint64_t compiledCodeHash();
    bool inventoryWanted() const;
    StepOutcome runCompiledPair(const RunContext &context);
    template <uint32_t Lower, uint32_t Upper>
    StepOutcome compiledPair(const RunContext &context);

    // VU0 holds one of several blobs: one compiled runner per code hash.
    static bool hasCompiledVu0(uint64_t hash);
    StepOutcome runCompiledVu0(uint64_t hash, const RunContext &context);
    template <uint64_t Hash>
    StepOutcome runVu0Blob(const RunContext &context);

    void run(uint8_t *vuCode, uint32_t codeSize,
             uint8_t *vuData, uint32_t dataSize,
             GS &gs, PS2Memory *memory, uint32_t maxCycles);

    InstructionUsage decodeUpperUsage(uint32_t upper) const;
    InstructionUsage decodeLowerUsage(uint32_t lower) const;
    static void addVfRead(InstructionUsage &usage, uint8_t reg, uint8_t lanes);
    static void addVfWrite(InstructionUsage &usage, uint8_t reg, uint8_t lanes);
    static uint8_t vfReadLanes(const InstructionUsage &usage, uint8_t reg);
    DecodedInstructionPair decodeInstructionPair(const uint8_t *vuCode, uint32_t pc) const;
    DecodedInstructionPair getDecodedInstructionPairForPc(const uint8_t *vuCode, uint32_t codeSize, PS2Memory *memory, uint32_t pc);
    void rebuildDecodedCodeCache(const uint8_t *vuCode, uint32_t codeSize, const PS2Memory *memory, uint64_t generation);

    void execUpper(uint32_t instr);
    void execLower(uint32_t instr, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upperInstr);

    void applyDest(float *dst, const float *result, uint8_t dest);
    void applyDestAcc(const float *result, uint8_t dest);
    void applyFmacDest(float *dst, float *result, uint8_t dest);
    void applyFmacDestAcc(float *result, uint8_t dest);
    void normalizeFmacResult(float *result, uint8_t dest, uint8_t laneFlags[4]);
    template <class Wide>
    bool calculateFmacExactResult(uint32_t component, Wide &result) const;
    template <class Wide>
    uint8_t normalizeFmacExactResult(float &value, Wide exactResult) const;
    bool classifyFmacInDouble(uint32_t component, float &value, uint8_t &flags) const;
    uint32_t calculateFmacProductSticky(uint8_t dest) const;
    void updateFmacFlags(const uint8_t laneFlags[4], uint8_t dest, uint32_t extraSticky);
    void queueFmacFlags(uint32_t mac, uint32_t status, uint32_t extraSticky);
    void resolveFmacFlags(float *result, uint8_t dest);
    void queueFsset(uint16_t immediate);
    void clearXgkick();
    void queueClip(uint32_t clip);
    void queueFcset(uint32_t clip);
    void queueQ(float value, uint32_t latency, uint32_t statusDi);
    void queueP(float value, uint32_t latency);
    void queueStore(uint32_t address, const uint32_t words[4], uint8_t laneMask);
    void queueVfWrite(uint8_t reg, uint8_t laneMask, const float value[4], uint32_t latency);
    void queueViWrite(uint8_t reg, int32_t value, uint32_t latency);
    void queueAccWrite(uint8_t laneMask, const float value[4], uint32_t latency);
    void startXgkick(uint32_t qwordAddress);

    void resetScheduler();
    void commitReadyPipelines();
    uint64_t applyUnitReadyCycle(const DecodedInstructionPair &decoded, uint64_t ready) const;
    void advanceOneCycle();
    void advanceTo(uint64_t targetCycle);
    void advanceQuietTo(uint64_t targetCycle);
    void flushPipelines();
    void progressXgkick();
    void finishXgkick();
    uint64_t calculatePairReadyCycle(const DecodedInstructionPair &decoded) const;
    void markPairWrites(const DecodedInstructionPair &decoded);
    bool pipelinesPending() const;

    float normalizeOperand(float value) const;
    float normalizeResult(float value, uint32_t &laneFlags) const;
    uint32_t microAddressMask() const;
    int32_t readBranchVi(uint8_t reg) const;
    void recordViWriteForBranch(uint8_t reg, int32_t oldValue);
    void reportReservedInstruction(bool upper, uint32_t instruction);
    float broadcast(const float *vf, uint8_t bc);
};

// Inline: called several times per FMAC instruction from another TU.
inline float VU1Interpreter::normalizeOperand(float value) const
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t exponent = (bits >> 23) & 0xFFu;
    if (exponent == 0u)
    {
        bits &= 0x80000000u;
    }
    else if (exponent == 0xFFu)
    {
        bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
    }
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

#endif
