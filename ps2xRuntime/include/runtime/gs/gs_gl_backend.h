#pragma once

#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_gpu_vertex_batch.h"

#include <array>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class GSGlRenderer;

struct GSGlCommand
{
    enum class Type : uint8_t
    {
        Triangle,
        Sprite,
        Line,
        Point,
        Clear,
        GpuVertexBatch,
    };

    Type type = Type::Triangle;
    std::array<GSVertex, 3> vertices{};
    GSDrawState state{};
    uint64_t textureKey = 0;
    std::shared_ptr<std::vector<uint32_t>> texturePixels;
    // PS2X_GL_PALTEX: T8/T4 textures travel as 8-bit indices (textureKey) plus
    // a 256-entry palette (clutKey), expanded by the fragment shader.
    bool paletted = false;
    uint64_t clutKey = 0;
    std::shared_ptr<std::vector<uint8_t>> indexPixels;
    std::shared_ptr<std::vector<uint32_t>> clutPixels;
    std::shared_ptr<gsgpubatch::GpuVertexBatch> gpuBatch;
    uint32_t clearRgba = 0;
};

class GSGlBackend final : public GSRasterBackend
{
public:
    GSGlBackend();
    ~GSGlBackend() override;

    void Initialize(uint8_t *vram, uint32_t vramSize) override;
    void Reset() override;

    void Submit(const GSPrimitiveBatch &batch) override;
    void SubmitGpuBatch(const gsgpubatch::GpuVertexBatch &batch) override;
    void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override;
    void BeginTransfer(const GSTransferCommand &command) override;
    void UploadImage(const uint8_t *data, uint32_t sizeBytes) override;

    void Flush() override;
    void TextureFlush() override;
    void Sync(GSSyncReason reason) override;
    PresentationFrame Present(const GSPresentationRequest &request) override;

    bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override;
    uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override;

    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override;
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override;
    void SnapshotVram(std::vector<uint8_t> &out) const override;
    GSTransferSnapshot GetTransferSnapshot() const override;

private:
    bool ShouldCullTriangle(const GSPrimitiveBatch &batch) const;
    void AttachTexture(GSGlCommand &cmd, const GSDrawState &state);
    void AttachPalettedTexture(GSGlCommand &cmd, const GSDrawState &state, uint64_t vramKey);

    GSCpuBackend m_cpu;
    mutable std::mutex m_queueMutex;
    std::vector<GSGlCommand> m_pendingCommands;
    // Swapped with the pending list each frame so neither loses its capacity.
    // Only Present touches it, and GS serializes Present.
    std::vector<GSGlCommand> m_drainedCommands;
    std::unordered_set<uint64_t> m_uploadedTexKeys;
    std::unordered_map<uint64_t, uint64_t> m_vramKeyToContentKey;
    std::unordered_map<uint64_t, std::array<uint64_t, 2>> m_vramKeyToPaletteKeys;
    std::unique_ptr<GSGlRenderer> m_renderer;
    uint32_t m_lastClearedFbp = 0;
    bool m_hasGlRender = false;
};
