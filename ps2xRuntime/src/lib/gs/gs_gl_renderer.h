#pragma once

#include "runtime/gs/gs_gl_backend.h"
#include "runtime/gs/gs_gl_scale.h"
#include "runtime/gs/gs_hd_textures.h"
#include "runtime/gs/gs_unclipped_clip_space.h"

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

class GSGlRenderer
{
public:
    GSGlRenderer() = default;
    ~GSGlRenderer();

    void Reset();
    PresentationFrame ExecuteAndPresent(const std::vector<GSGlCommand> &commands,
                                        const GSPresentationRequest &request,
                                        bool &outDidRender,
                                        std::vector<uint64_t> &outEvictedKeys);

private:
    struct FboTarget
    {
        uint32_t fbo = 0;
        uint32_t colorTex = 0;
        uint32_t attachedDepthRb = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t logicalWidth = 0;
        uint32_t logicalHeight = 0;
        uint32_t drawCount = 0;
        bool initialized = false;
    };

    struct DepthTarget
    {
        uint32_t rb = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        bool needsClear = true;
    };

    struct GlTextureEntry
    {
        uint32_t texId = 0;
        uint16_t width = 0;
        uint16_t height = 0;
        uint64_t lastUsedFrame = 0;
        bool isHd = false;
    };

    struct GlVertex
    {
        float x, y, z;
        float r, g, b, a;
        float s, t, q;
        float fog;
        float w;         // 1 unless the GPU clips the triangle
        float unclipped; // 1 on those triangles
        std::array<float, 5> planeDistance; // gl_ClipDistance; 1 on ordinary vertices
    };

    struct BatchKey
    {
        uint32_t fbp = 0;
        uint32_t fbw = 0;
        uint8_t psm = 0;
        uint32_t fbmsk = 0;
        uint32_t zbp = 0;
        uint8_t zpsm = 0;
        bool zmask = false;
        uint16_t scX0 = 0, scY0 = 0, scX1 = 0, scY1 = 0;
        uint64_t texKey = 0;
        uint64_t clutKey = 0;
        bool paletted = false;
        uint32_t tbp0 = 0;
        uint64_t test = 0;
        uint64_t alpha = 0;
        uint64_t clamp = 0;
        uint8_t primMode = 0; // GL_TRIANGLES, GL_LINES, GL_POINTS
        bool tme = false;
        bool fst = false;
        bool abe = false;
        bool fge = false;
        bool linear = false;
        uint8_t tfx = 0;
        uint8_t tcc = 0;
        uint16_t texW = 1;
        uint16_t texH = 1;
        uint8_t fogR = 0, fogG = 0, fogB = 0;

        bool operator==(const BatchKey &o) const;
    };

    bool EnsureInitialized();
    void DestroyResources();
    FboTarget &GetOrCreateFbo(uint32_t fbp, uint32_t minW, uint32_t minH);
    DepthTarget &GetOrCreateDepthTarget(uint32_t zbp, uint32_t minW, uint32_t minH);
    uint32_t GetOrUploadTexture(const GSGlCommand &cmd);
    uint32_t GetOrUploadPalette(const GSGlCommand &cmd);
    void EvictOldTexturesIfNeeded(std::vector<uint64_t> &outEvictedKeys);
    uint32_t CopyFboForFeedback(const FboTarget &src);

    void EmitCommandVertices(const GSGlCommand &cmd, std::vector<GlVertex> &outVerts, const FboTarget &fbo) const;
    void EmitUnclippedTriangle(const GSGlCommand &cmd, std::vector<GlVertex> &outVerts,
                               const gsunclipped::ScreenToNdc &map) const;
    void FlushBatch(const BatchKey &key, const std::vector<GlVertex> &verts);
    void DrawGpuVertexBatch(const GSGlCommand &cmd);
    void ApplyRenderState(const BatchKey &key, FboTarget &fbo);
    void ApplyFragmentUniforms(const BatchKey &key, bool flatShade, bool useGpuProgram) const;
    void ApplyBlendState(bool abe, uint64_t alphaReg);
    void ApplyDepthState(uint64_t testReg, bool zmask);

    PresentationFrame ReadbackPresentation(const GSPresentationRequest &request);
    uint32_t PickSourceFbp(const GSPresentationRequest &request, uint32_t &outW, uint32_t &outH, uint32_t &outDisplayFbp) const;

    bool m_initialized = false;
    uint32_t m_program = 0;
    uint32_t m_vao = 0;
    uint32_t m_vbo = 0;
    uint64_t m_frameCounter = 0;
    uint32_t m_lastActiveFbp = 0;
    uint32_t m_scale = 1;
    uint32_t m_aniso = 1;
    gsglscale::PostMode m_postMode = gsglscale::PostMode::None;
    uint32_t m_postProgram = 0;
    uint32_t m_postVao = 0;
    int32_t m_uPostTex = -1;
    int32_t m_uPostMode = -1;
    int32_t m_uPostTexelSize = -1;
    int32_t m_uPostSrcScale = -1;

    int32_t m_uUseTex = -1;
    int32_t m_uFst = -1;
    int32_t m_uTfx = -1;
    int32_t m_uTcc = -1;
    int32_t m_uTexSize = -1;
    int32_t m_uClampMode = -1;
    int32_t m_uClampMinMax = -1;
    int32_t m_uAlphaTest = -1;
    int32_t m_uFge = -1;
    int32_t m_uFogColor = -1;
    int32_t m_uAbe = -1;
    int32_t m_uLinear = -1;
    int32_t m_uZMax = -1;
    int32_t m_uTex = -1;
    int32_t m_uIndexTex = -1;
    int32_t m_uClutTex = -1;
    int32_t m_uPaletted = -1;
    int32_t m_uHwSample = -1;
    int32_t m_uSampleDenom = -1;
    int32_t m_uFlat = -1;

    // PS2X_VU1_GPU_VERTICES: GPU vertex transform/light/fog program.
    uint32_t m_gpuProgram = 0;
    uint32_t m_gpuVao = 0;
    uint32_t m_gpuVbo = 0;
    uint32_t m_gpuEbo = 0;
    int32_t m_gpuUUseTex = -1;
    int32_t m_gpuUFst = -1;
    int32_t m_gpuUTfx = -1;
    int32_t m_gpuUTcc = -1;
    int32_t m_gpuUTexSize = -1;
    int32_t m_gpuUClampMode = -1;
    int32_t m_gpuUClampMinMax = -1;
    int32_t m_gpuUAlphaTest = -1;
    int32_t m_gpuUFge = -1;
    int32_t m_gpuUFogColor = -1;
    int32_t m_gpuUAbe = -1;
    int32_t m_gpuULinear = -1;
    int32_t m_gpuUZMax = -1;
    int32_t m_gpuUTex = -1;
    int32_t m_gpuUIndexTex = -1;
    int32_t m_gpuUClutTex = -1;
    int32_t m_gpuUPaletted = -1;
    int32_t m_gpuUHwSample = -1;
    int32_t m_gpuUSampleDenom = -1;
    int32_t m_gpuUFlat = -1;
    int32_t m_gpuUMvp = -1;
    int32_t m_gpuUColourScale = -1;
    int32_t m_gpuUEmitColourScale = -1;
    int32_t m_gpuUFogPoint = -1;
    int32_t m_gpuUFogScale = -1;
    int32_t m_gpuULightDir = -1;
    int32_t m_gpuULightCol = -1;
    int32_t m_gpuUAmbient = -1;
    int32_t m_gpuUDetailRef = -1;
    int32_t m_gpuUDetailDirAlpha = -1;
    int32_t m_gpuUDetailProj = -1;
    int32_t m_gpuUUvScale = -1;
    int32_t m_gpuUBatchFlags = -1;
    int32_t m_gpuUScreenToNdc = -1;

    std::unordered_map<uint32_t, FboTarget> m_fbos;
    std::unordered_map<uint32_t, DepthTarget> m_depthTargets;
    std::unordered_map<uint64_t, GlTextureEntry> m_textures;
    std::vector<GlVertex> m_batchVerts;
    FboTarget m_presentTarget{};
    FboTarget m_feedbackTarget{};
    PresentationFrame m_lastCompletedFrame{};
    gshdtex::GsHdTextureManager m_hdTextures;
};
