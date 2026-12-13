#include "gs_gl_renderer.h"
#include "runtime/gs/gs_gl_scale.h"

#include "external/glad.h"

#include <cerrno>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

namespace
{
    const char *kVertexShaderSrc = R"(#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
layout(location = 2) in vec3 aStq;
layout(location = 3) in float aFog;
layout(location = 4) in vec2 aClip; // (w, 1 when the GPU clips the triangle)
layout(location = 5) in vec4 aPlanesA; // guest clip plane distances 0-3
layout(location = 6) in float aPlaneB; // and 4

out vec4 vColor;
flat out vec4 vFlatColor;
out vec3 vStq;
out float vFog;
noperspective out float vDepth;
out float vDepthTimesW;
flat out float vUnclipped;

void main()
{
    // aPos.xy already carries w; ordinary vertices have w = 1.
    gl_Position = vec4(aPos.xy, (clamp(aPos.z, 0.0, 1.0) * 1.998 - 0.999) * aClip.x, aClip.x);
    vColor = aColor;
    vFlatColor = aColor;
    vStq = aStq;
    vFog = aFog;
    vDepth = aPos.z;
    vDepthTimesW = aPos.z * aClip.x;
    vUnclipped = aClip.y;
    gl_ClipDistance[0] = aPlanesA.x;
    gl_ClipDistance[1] = aPlanesA.y;
    gl_ClipDistance[2] = aPlanesA.z;
    gl_ClipDistance[3] = aPlanesA.w;
    gl_ClipDistance[4] = aPlaneB;
}
)";

    const char *kGpuBatchVertexShaderSrc = R"(#version 330 core
layout(location = 0) in vec4 aPosNx;
layout(location = 1) in vec4 aUvNyz;
layout(location = 2) in vec4 aBaseColor;

uniform mat4 uMvp;
uniform vec4 uColourScale;
uniform vec4 uEmitColourScale;
uniform vec4 uFogPoint;
uniform vec4 uFogScale;
uniform vec4 uLightDir[3];
uniform vec4 uLightCol[3];
uniform vec4 uAmbient;
uniform vec4 uDetailRef;
uniform vec4 uDetailDirAlpha;
uniform vec4 uDetailProj[4];
uniform float uUvScale;
uniform int uBatchFlags;
uniform vec4 uScreenToNdc; // (offsetX, offsetY, 2 / logicalW, 2 / logicalH)

out vec4 vColor;
flat out vec4 vFlatColor;
out vec3 vStq;
out float vFog;
noperspective out float vDepth;
out float vDepthTimesW;
flat out float vUnclipped;

void main()
{
    vec4 clip = uMvp * vec4(aPosNx.xyz, 1.0);
    float w = clip.w;

    vec4 col = vec4(aBaseColor.rgb * uColourScale.xyz + vec3(uColourScale.w), aBaseColor.a);
    if ((uBatchFlags & 2) != 0)
    {
        vec3 n = vec3(aPosNx.w, aUvNyz.zw);
        vec3 lcol = uAmbient.rgb;
        for (int i = 0; i < 3; ++i)
        {
            float amt = max(0.0, dot(n, uLightDir[i].xyz));
            lcol += uLightCol[i].rgb * amt;
        }
        col.rgb += lcol;
    }
    if ((uBatchFlags & 4) != 0)
    {
        float maxRgb = max(col.r, max(col.g, col.b));
        if (maxRgb > 255.0)
            col.rgb *= (255.0 / maxRgb);
    }

    vec2 uv = aUvNyz.xy;
    if ((uBatchFlags & 8) != 0)
    {
        vec4 proj = aPosNx.x * uDetailProj[0] + aPosNx.y * uDetailProj[1] +
                    aPosNx.z * uDetailProj[2] + uDetailProj[3];
        uv = proj.xy;

        float sumCol = col.r + col.g + col.b + uDetailProj[0].w;
        float p = max(0.0, sumCol) * uDetailProj[1].w;
        vec3 toRef = uDetailRef.xyz - aPosNx.xyz;
        vec3 dir = -uDetailDirAlpha.xyz;
        float dist2 = dot(toRef, toRef) * uDetailProj[3].w;
        float viewDot = dot(toRef, dir);
        float normalDot = dot(dir, vec3(aPosNx.w, aUvNyz.zw));
        int condH = (aPosNx.y - uDetailProj[2].w < 0.0) ? 1 : 0;
        int condS = (0.5 - aUvNyz.z < 0.0) ? 1 : 0;
        int keep = (condH & condS) - ((viewDot < 0.0) ? 1 : 0);
        if (keep < 0 || normalDot < 0.0)
            col.a = 0.0;
        else
            col.a = (uDetailDirAlpha.w * p) * (1.0 - min(dist2, 1.0));
    }
    if ((uBatchFlags & 16) != 0)
        uv *= uUvScale;

    col = floor(clamp(col * uEmitColourScale, 0.0, 255.0)) / 255.0;

    float fogByte = 254.0;
    if ((uBatchFlags & 1) != 0)
    {
        float fDepth = clamp(w * uFogScale.w + uFogPoint.w, 0.0, 255.0);
        vec3 d = (aPosNx.xyz - uFogPoint.xyz) * uFogScale.xyz;
        float fRadial = clamp(d.x + d.y + d.z, 0.0, 1.0);
        fogByte = floor(clamp(fDepth * fRadial, 0.0, 255.0));
    }

    vec2 ndcXY = (clip.xy - uScreenToNdc.xy * w) * uScreenToNdc.zw - vec2(w);
    float depthTimesW = clip.z / 16777216.0;
    float ndcZ = (clamp(depthTimesW, 0.0, w) * 1.998 - 0.999 * w);
    gl_Position = vec4(ndcXY, ndcZ, w);

    vColor = col;
    vFlatColor = col;
    vStq = vec3(uv, 1.0);
    vFog = fogByte / 255.0;
    vDepth = (w != 0.0) ? (depthTimesW / w) : 0.0;
    vDepthTimesW = depthTimesW;
    vUnclipped = 1.0;
    gl_ClipDistance[0] = 1.0;
    gl_ClipDistance[1] = 1.0;
    gl_ClipDistance[2] = 1.0;
    gl_ClipDistance[3] = 1.0;
    gl_ClipDistance[4] = 1.0;
}
)";

    const char *kFragmentShaderSrc = R"(#version 330 core
in vec4 vColor;
flat in vec4 vFlatColor;
in vec3 vStq;
in float vFog;
noperspective in float vDepth;
in float vDepthTimesW;
flat in float vUnclipped;

out vec4 FragColor;

uniform int uUseTex;
uniform int uFst;
uniform int uTfx;
uniform int uTcc;
uniform vec2 uTexSize;
uniform ivec2 uClampMode;
uniform ivec4 uClampMinMax;
uniform ivec4 uAlphaTest; // (ate, atst, aref, afail)
uniform int uFge;
uniform vec3 uFogColor;
uniform int uAbe;
uniform int uLinear;
uniform float uZMax;
uniform sampler2D uTex;
uniform usampler2D uIndexTex; // PS2X_GL_PALTEX: 8-bit texel indices
uniform sampler2D uClutTex;   // 256x1 RGBA8 palette
uniform int uPaletted;
uniform int uHwSample;
uniform vec2 uSampleDenom;
uniform int uFlat;

int wrapCoord(int c, int mode, int cmin, int cmax, int size)
{
    if (mode == 0) // REPEAT
        return c & (size - 1);
    if (mode == 1) // CLAMP
        return clamp(c, 0, size - 1);
    if (mode == 2) // REGION_CLAMP
        return clamp(c, cmin, cmax);
    // REGION_REPEAT
    return ((c & cmin) | cmax) & (size - 1);
}

float wrapTexelAxis(float c, int mode, int cmin, int cmax, float size)
{
    float s = max(size, 1.0);
    if (mode == 0) // REPEAT
        return mod(c, s);
    if (mode == 1) // CLAMP
        return clamp(c, 0.5, s - 0.5);
    if (mode == 2) // REGION_CLAMP
        return clamp(c, float(cmin) + 0.5, float(cmax) + 0.5);
    // REGION_REPEAT
    int isz = max(int(s), 1);
    int ic = ((int(floor(c)) & cmin) | cmax) & (isz - 1);
    return float(ic) + 0.5;
}

bool passAlphaTest(int alpha255)
{
    if (uAlphaTest.x == 0)
        return true;
    int atst = uAlphaTest.y;
    int aref = uAlphaTest.z;
    if (atst == 0) return false;
    if (atst == 1) return true;
    if (atst == 2) return alpha255 < aref;
    if (atst == 3) return alpha255 <= aref;
    if (atst == 4) return alpha255 == aref;
    if (atst == 5) return alpha255 >= aref;
    if (atst == 6) return alpha255 > aref;
    return alpha255 != aref;
}

ivec2 sourceTexSize()
{
    return uPaletted != 0 ? textureSize(uIndexTex, 0) : textureSize(uTex, 0);
}

// The palette lookup stays per texel, before any bilinear mix, like the GS.
vec4 fetchSourceTexel(ivec2 p)
{
    if (uPaletted == 0)
        return texelFetch(uTex, p, 0);
    uint index = texelFetch(uIndexTex, p, 0).r;
    return texelFetch(uClutTex, ivec2(int(index), 0), 0);
}

void main()
{
    float depth = vDepth;
    if (vUnclipped > 0.5)
    {
        // Screen-linear z of a triangle with vertices behind the camera.
        depth = vDepthTimesW * gl_FragCoord.w;
    }
    gl_FragDepth = clamp(depth, 0.0, uZMax);
    vec4 outCol = (uFlat != 0) ? vFlatColor : vColor;
    if (uUseTex != 0)
    {
        vec2 tc = (uFst != 0) ? vStq.xy : (vStq.xy / max(abs(vStq.z), 1e-6)) * uTexSize;
        ivec2 texDim = sourceTexSize();
        vec4 texel;
        if (uPaletted == 0 && uHwSample != 0)
        {
            vec2 denom = max(uSampleDenom, vec2(1.0));
            vec2 baseUv = tc / denom;
            vec2 ddx = dFdx(baseUv);
            vec2 ddy = dFdy(baseUv);
            vec2 wtc = vec2(wrapTexelAxis(tc.x, uClampMode.x, uClampMinMax.x, uClampMinMax.y, uTexSize.x),
                            wrapTexelAxis(tc.y, uClampMode.y, uClampMinMax.z, uClampMinMax.w, uTexSize.y));
            texel = textureGrad(uTex, wtc / denom, ddx, ddy);
        }
        else if (uLinear != 0)
        {
            vec2 f = tc - vec2(0.5);
            vec2 fl = floor(f);
            vec2 fr = f - fl;
            int ix = int(fl.x);
            int iy = int(fl.y);
            int iu0 = clamp(wrapCoord(ix, uClampMode.x, uClampMinMax.x, uClampMinMax.y, int(uTexSize.x)), 0, max(texDim.x - 1, 0));
            int iu1 = clamp(wrapCoord(ix + 1, uClampMode.x, uClampMinMax.x, uClampMinMax.y, int(uTexSize.x)), 0, max(texDim.x - 1, 0));
            int iv0 = clamp(wrapCoord(iy, uClampMode.y, uClampMinMax.z, uClampMinMax.w, int(uTexSize.y)), 0, max(texDim.y - 1, 0));
            int iv1 = clamp(wrapCoord(iy + 1, uClampMode.y, uClampMinMax.z, uClampMinMax.w, int(uTexSize.y)), 0, max(texDim.y - 1, 0));
            vec4 t00 = fetchSourceTexel(ivec2(iu0, iv0));
            vec4 t10 = fetchSourceTexel(ivec2(iu1, iv0));
            vec4 t01 = fetchSourceTexel(ivec2(iu0, iv1));
            vec4 t11 = fetchSourceTexel(ivec2(iu1, iv1));
            texel = mix(mix(t00, t10, fr.x), mix(t01, t11, fr.x), fr.y);
        }
        else
        {
            ivec2 itc = ivec2(floor(tc));
            int iu = clamp(wrapCoord(itc.x, uClampMode.x, uClampMinMax.x, uClampMinMax.y, int(uTexSize.x)), 0, max(texDim.x - 1, 0));
            int iv = clamp(wrapCoord(itc.y, uClampMode.y, uClampMinMax.z, uClampMinMax.w, int(uTexSize.y)), 0, max(texDim.y - 1, 0));
            texel = fetchSourceTexel(ivec2(iu, iv));
        }

        if (uTfx == 0) // MODULATE
        {
            outCol.rgb = clamp(vColor.rgb * texel.rgb * (255.0 / 128.0), 0.0, 1.0);
            outCol.a = (uTcc != 0) ? clamp(vColor.a * texel.a * (255.0 / 128.0), 0.0, 1.0) : vColor.a;
        }
        else if (uTfx == 1) // DECAL
        {
            outCol.rgb = texel.rgb;
            outCol.a = (uTcc != 0) ? texel.a : vColor.a;
        }
        else // HIGHLIGHT / HIGHLIGHT2
        {
            outCol.rgb = clamp(vColor.rgb * texel.rgb * (255.0 / 128.0) + vec3(vColor.a), 0.0, 1.0);
            outCol.a = (uTcc != 0) ? clamp(vColor.a + texel.a, 0.0, 1.0) : vColor.a;
        }
    }

    int alpha255 = int(round(outCol.a * 255.0));
    if (!passAlphaTest(alpha255))
    {
        if (uAlphaTest.w == 0 || (uAlphaTest.w == 1 && alpha255 == 0))
            discard;
    }

    if (uFge != 0)
        outCol.rgb = mix(uFogColor, outCol.rgb, clamp(vFog, 0.0, 1.0));

    if (uAbe != 0)
        outCol.a = clamp(outCol.a * (255.0 / 128.0), 0.0, 1.0);

    FragColor = outCol;
}
)";

    const char *kPostVertexShaderSrc = R"(#version 330 core
out vec2 vUv;
void main()
{
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    gl_Position = vec4(pos, 0.0, 1.0);
    vUv = pos * 0.5 + 0.5;
}
)";

    const char *kPostFragmentShaderSrc = R"(#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform sampler2D uPostTex;
uniform int uPostMode;
uniform vec2 uPostTexelSize;
uniform vec2 uPostSrcScale;

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

vec3 runFxaa(vec2 uv)
{
    vec2 t = uPostTexelSize;
    vec3 cM = texture(uPostTex, uv).rgb;
    vec3 cNW = texture(uPostTex, uv + vec2(-t.x, -t.y)).rgb;
    vec3 cNE = texture(uPostTex, uv + vec2( t.x, -t.y)).rgb;
    vec3 cSW = texture(uPostTex, uv + vec2(-t.x,  t.y)).rgb;
    vec3 cSE = texture(uPostTex, uv + vec2( t.x,  t.y)).rgb;
    float lM = luma(cM), lNW = luma(cNW), lNE = luma(cNE), lSW = luma(cSW), lSE = luma(cSE);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    if (lMax - lMin < max(0.0312, lMax * 0.125))
        return cM;
    vec2 dir = vec2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));
    float dirMin = max((abs(lNW + lNE - lSW - lSE) + abs(lNW + lSW - lNE - lSE)) * 0.03125, 1e-5);
    dir = clamp(dir / dirMin, vec2(-8.0), vec2(8.0)) * t;
    vec3 a = 0.5 * (texture(uPostTex, uv + dir * (1.0/3.0 - 0.5)).rgb + texture(uPostTex, uv + dir * (2.0/3.0 - 0.5)).rgb);
    vec3 b = a * 0.5 + 0.25 * (texture(uPostTex, uv + dir * -0.5).rgb + texture(uPostTex, uv + dir * 0.5).rgb);
    float lb = luma(b);
    return (lb < lMin || lb > lMax) ? a : b;
}

vec3 runCas(vec2 uv, vec3 centerCol)
{
    vec2 t = uPostTexelSize;
    vec3 n = texture(uPostTex, uv + vec2(0.0, -t.y)).rgb;
    vec3 s = texture(uPostTex, uv + vec2(0.0,  t.y)).rgb;
    vec3 w = texture(uPostTex, uv + vec2(-t.x, 0.0)).rgb;
    vec3 e = texture(uPostTex, uv + vec2( t.x, 0.0)).rgb;
    vec3 mn = min(centerCol, min(min(n, s), min(w, e)));
    vec3 mx = max(centerCol, max(max(n, s), max(w, e)));
    vec3 amp = clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0);
    vec3 weight = sqrt(amp) * -0.14;
    return clamp((centerCol + (n + s + w + e) * weight) / (1.0 + 4.0 * weight), 0.0, 1.0);
}

void main()
{
    vec2 uv = clamp(vUv * uPostSrcScale, vec2(0.0), uPostSrcScale);
    vec3 col = ((uPostMode & 2) != 0) ? runFxaa(uv) : texture(uPostTex, uv).rgb;
    if ((uPostMode & 1) != 0)
        col = runCas(uv, col);
    FragColor = vec4(col, 1.0);
}
)";

    uint32_t compileShader(uint32_t type, const char *src)
    {
        uint32_t s = glCreateShader(type);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok)
        {
            char log[512]{};
            glGetShaderInfoLog(s, sizeof(log), nullptr, log);
            std::fprintf(stderr, "[gs-gl] shader error: %s\n", log);
            glDeleteShader(s);
            return 0;
        }
        return s;
    }

    uint32_t maskZ(double z, uint8_t psm)
    {
        if (z <= 0.0)
            return 0u;
        uint32_t zi = static_cast<uint32_t>(z);
        if (psm == GS_PSM_Z16 || psm == GS_PSM_Z16S)
            return zi & 0xFFFFu;
        if (psm == GS_PSM_Z24)
            return zi & 0xFFFFFFu;
        return std::min<uint32_t>(zi, 0xFFFFFFu);
    }

    uint32_t framePageToBlock(uint32_t fbpPages)
    {
        return fbpPages * 32u;
    }

    struct SavedGlState
    {
        GLint fbo = 0, program = 0, vao = 0, vbo = 0, tex = 0, activeTex = 0;
        GLint viewport[4]{};
        GLint scissor[4]{};
        GLboolean scissorTest = GL_FALSE, depthTest = GL_FALSE, blend = GL_FALSE, cull = GL_FALSE;
        GLboolean depthMask = GL_TRUE;
        GLboolean colorMask[4]{};

        void save()
        {
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
            glGetIntegerv(GL_CURRENT_PROGRAM, &program);
            glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
            glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &vbo);
            glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTex);
            glActiveTexture(GL_TEXTURE0);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
            glGetIntegerv(GL_VIEWPORT, viewport);
            glGetIntegerv(GL_SCISSOR_BOX, scissor);
            scissorTest = glIsEnabled(GL_SCISSOR_TEST);
            depthTest = glIsEnabled(GL_DEPTH_TEST);
            blend = glIsEnabled(GL_BLEND);
            cull = glIsEnabled(GL_CULL_FACE);
            glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
            glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
        }

        void restore() const
        {
            glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(fbo));
            glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
            glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
            if (scissorTest) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
            if (depthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
            if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
            if (cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
            glDepthMask(depthMask);
            glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex));
            glActiveTexture(static_cast<GLenum>(activeTex));
            glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(vbo));
            glBindVertexArray(static_cast<GLuint>(vao));
            glUseProgram(static_cast<GLuint>(program));
        }
    };
} // namespace

bool GSGlRenderer::BatchKey::operator==(const BatchKey &o) const
{
    return fbp == o.fbp && fbw == o.fbw && psm == o.psm && fbmsk == o.fbmsk &&
           zbp == o.zbp && zpsm == o.zpsm && zmask == o.zmask &&
           scX0 == o.scX0 && scY0 == o.scY0 && scX1 == o.scX1 && scY1 == o.scY1 &&
           texKey == o.texKey && clutKey == o.clutKey && paletted == o.paletted && tbp0 == o.tbp0 && test == o.test && alpha == o.alpha && clamp == o.clamp &&
           primMode == o.primMode && tme == o.tme && fst == o.fst && abe == o.abe &&
           fge == o.fge && linear == o.linear && tfx == o.tfx && tcc == o.tcc &&
           texW == o.texW && texH == o.texH && fogR == o.fogR && fogG == o.fogG && fogB == o.fogB;
}

GSGlRenderer::~GSGlRenderer()
{
    DestroyResources();
}

void GSGlRenderer::Reset()
{
    DestroyResources();
}

void GSGlRenderer::DestroyResources()
{
    m_hdTextures.shutdown();
    if (!m_initialized)
        return;
    for (auto &[fbp, target] : m_fbos)
    {
        if (target.colorTex) glDeleteTextures(1, &target.colorTex);
        if (target.fbo) glDeleteFramebuffers(1, &target.fbo);
    }
    m_fbos.clear();
    for (auto &[zbp, dt] : m_depthTargets)
    {
        if (dt.rb) glDeleteRenderbuffers(1, &dt.rb);
    }
    m_depthTargets.clear();
    for (auto &[key, tex] : m_textures)
    {
        if (tex.texId) glDeleteTextures(1, &tex.texId);
    }
    m_textures.clear();
    if (m_presentTarget.colorTex) glDeleteTextures(1, &m_presentTarget.colorTex);
    if (m_presentTarget.fbo) glDeleteFramebuffers(1, &m_presentTarget.fbo);
    m_presentTarget = {};
    if (m_feedbackTarget.colorTex) glDeleteTextures(1, &m_feedbackTarget.colorTex);
    if (m_feedbackTarget.fbo) glDeleteFramebuffers(1, &m_feedbackTarget.fbo);
    m_feedbackTarget = {};
    if (m_vbo) glDeleteBuffers(1, &m_vbo);
    if (m_vao) glDeleteVertexArrays(1, &m_vao);
    if (m_program) glDeleteProgram(m_program);
    if (m_gpuEbo) glDeleteBuffers(1, &m_gpuEbo);
    if (m_gpuVbo) glDeleteBuffers(1, &m_gpuVbo);
    if (m_gpuVao) glDeleteVertexArrays(1, &m_gpuVao);
    if (m_gpuProgram) glDeleteProgram(m_gpuProgram);
    if (m_postVao) glDeleteVertexArrays(1, &m_postVao);
    if (m_postProgram) glDeleteProgram(m_postProgram);
    m_program = m_vao = m_vbo = m_gpuProgram = m_gpuVao = m_gpuVbo = m_gpuEbo = m_postProgram = m_postVao = 0;
    m_initialized = false;
    m_lastCompletedFrame = {};
}

namespace
{
    bool isFullScreenColorClear(const GSGlCommand &cmd)
    {
        if (cmd.type != GSGlCommand::Type::Sprite || cmd.state.prim.tme || cmd.state.prim.abe)
            return false;
        const auto &ctx = cmd.state.context;
        if (ctx.zbuf.zmask || ((ctx.test >> 17) & 3u) != 1u)
            return false;
        const bool zbOnlyFail = (ctx.test & 1u) != 0u &&
                                ((ctx.test >> 1) & 7u) == 0u &&
                                ((ctx.test >> 12) & 3u) == 2u;
        if (zbOnlyFail)
            return false;
        const float spanX = std::fabs(cmd.vertices[1].x - cmd.vertices[0].x);
        const float spanY = std::fabs(cmd.vertices[1].y - cmd.vertices[0].y);
        return spanX >= 512.0f && spanY >= 400.0f;
    }
}

bool GSGlRenderer::EnsureInitialized()
{
    if (m_initialized)
        return true;

    const uint32_t vs = compileShader(GL_VERTEX_SHADER, kVertexShaderSrc);
    const uint32_t fs = compileShader(GL_FRAGMENT_SHADER, kFragmentShaderSrc);
    if (!vs || !fs)
    {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    m_program = glCreateProgram();
    glAttachShader(m_program, vs);
    glAttachShader(m_program, fs);
    glLinkProgram(m_program);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(m_program, GL_LINK_STATUS, &linked);
    if (!linked)
    {
        glDeleteProgram(m_program);
        m_program = 0;
        return false;
    }

    m_uUseTex = glGetUniformLocation(m_program, "uUseTex");
    m_uFst = glGetUniformLocation(m_program, "uFst");
    m_uTfx = glGetUniformLocation(m_program, "uTfx");
    m_uTcc = glGetUniformLocation(m_program, "uTcc");
    m_uTexSize = glGetUniformLocation(m_program, "uTexSize");
    m_uClampMode = glGetUniformLocation(m_program, "uClampMode");
    m_uClampMinMax = glGetUniformLocation(m_program, "uClampMinMax");
    m_uAlphaTest = glGetUniformLocation(m_program, "uAlphaTest");
    m_uFge = glGetUniformLocation(m_program, "uFge");
    m_uFogColor = glGetUniformLocation(m_program, "uFogColor");
    m_uAbe = glGetUniformLocation(m_program, "uAbe");
    m_uLinear = glGetUniformLocation(m_program, "uLinear");
    m_uZMax = glGetUniformLocation(m_program, "uZMax");
    m_uTex = glGetUniformLocation(m_program, "uTex");
    m_uIndexTex = glGetUniformLocation(m_program, "uIndexTex");
    m_uClutTex = glGetUniformLocation(m_program, "uClutTex");
    m_uPaletted = glGetUniformLocation(m_program, "uPaletted");
    m_uHwSample = glGetUniformLocation(m_program, "uHwSample");
    m_uSampleDenom = glGetUniformLocation(m_program, "uSampleDenom");
    m_uFlat = glGetUniformLocation(m_program, "uFlat");
    m_scale = gsglscale::parseScale(std::getenv("PS2X_GL_SCALE"));
    m_aniso = gsglscale::parseAniso(std::getenv("PS2X_GL_ANISO"));
    m_postMode = gsglscale::parsePostMode(std::getenv("PS2X_GL_POST"));
    m_hdTextures.initFromEnv();

    if (m_postMode != gsglscale::PostMode::None)
    {
        uint32_t pvs = compileShader(GL_VERTEX_SHADER, kPostVertexShaderSrc);
        uint32_t pfs = compileShader(GL_FRAGMENT_SHADER, kPostFragmentShaderSrc);
        if (pvs && pfs)
        {
            m_postProgram = glCreateProgram();
            glAttachShader(m_postProgram, pvs);
            glAttachShader(m_postProgram, pfs);
            glLinkProgram(m_postProgram);
            GLint postOk = 0;
            glGetProgramiv(m_postProgram, GL_LINK_STATUS, &postOk);
            if (!postOk)
            {
                glDeleteProgram(m_postProgram);
                m_postProgram = 0;
            }
            else
            {
                m_uPostTex = glGetUniformLocation(m_postProgram, "uPostTex");
                m_uPostMode = glGetUniformLocation(m_postProgram, "uPostMode");
                m_uPostTexelSize = glGetUniformLocation(m_postProgram, "uPostTexelSize");
                m_uPostSrcScale = glGetUniformLocation(m_postProgram, "uPostSrcScale");
                glGenVertexArrays(1, &m_postVao);
            }
        }
        if (pvs) glDeleteShader(pvs);
        if (pfs) glDeleteShader(pfs);
    }
    // Samplers of different types must never share a unit, even when unused.
    glUseProgram(m_program);
    glUniform1i(m_uTex, 0);
    glUniform1i(m_uIndexTex, 1);
    glUniform1i(m_uClutTex, 2);
    glUniform1i(m_uFlat, 0);

    {
        const uint32_t gvs = compileShader(GL_VERTEX_SHADER, kGpuBatchVertexShaderSrc);
        const uint32_t gfs = compileShader(GL_FRAGMENT_SHADER, kFragmentShaderSrc);
        if (gvs && gfs)
        {
            m_gpuProgram = glCreateProgram();
            glAttachShader(m_gpuProgram, gvs);
            glAttachShader(m_gpuProgram, gfs);
            glLinkProgram(m_gpuProgram);
            GLint gpuOk = 0;
            glGetProgramiv(m_gpuProgram, GL_LINK_STATUS, &gpuOk);
            if (!gpuOk)
            {
                std::fprintf(stderr, "[gs-gl] gpu vertex program link failed\n");
                glDeleteProgram(m_gpuProgram);
                m_gpuProgram = 0;
            }
            else
            {
                m_gpuUUseTex = glGetUniformLocation(m_gpuProgram, "uUseTex");
                m_gpuUFst = glGetUniformLocation(m_gpuProgram, "uFst");
                m_gpuUTfx = glGetUniformLocation(m_gpuProgram, "uTfx");
                m_gpuUTcc = glGetUniformLocation(m_gpuProgram, "uTcc");
                m_gpuUTexSize = glGetUniformLocation(m_gpuProgram, "uTexSize");
                m_gpuUClampMode = glGetUniformLocation(m_gpuProgram, "uClampMode");
                m_gpuUClampMinMax = glGetUniformLocation(m_gpuProgram, "uClampMinMax");
                m_gpuUAlphaTest = glGetUniformLocation(m_gpuProgram, "uAlphaTest");
                m_gpuUFge = glGetUniformLocation(m_gpuProgram, "uFge");
                m_gpuUFogColor = glGetUniformLocation(m_gpuProgram, "uFogColor");
                m_gpuUAbe = glGetUniformLocation(m_gpuProgram, "uAbe");
                m_gpuULinear = glGetUniformLocation(m_gpuProgram, "uLinear");
                m_gpuUZMax = glGetUniformLocation(m_gpuProgram, "uZMax");
                m_gpuUTex = glGetUniformLocation(m_gpuProgram, "uTex");
                m_gpuUIndexTex = glGetUniformLocation(m_gpuProgram, "uIndexTex");
                m_gpuUClutTex = glGetUniformLocation(m_gpuProgram, "uClutTex");
                m_gpuUPaletted = glGetUniformLocation(m_gpuProgram, "uPaletted");
                m_gpuUHwSample = glGetUniformLocation(m_gpuProgram, "uHwSample");
                m_gpuUSampleDenom = glGetUniformLocation(m_gpuProgram, "uSampleDenom");
                m_gpuUFlat = glGetUniformLocation(m_gpuProgram, "uFlat");
                m_gpuUMvp = glGetUniformLocation(m_gpuProgram, "uMvp");
                m_gpuUColourScale = glGetUniformLocation(m_gpuProgram, "uColourScale");
                m_gpuUEmitColourScale = glGetUniformLocation(m_gpuProgram, "uEmitColourScale");
                m_gpuUFogPoint = glGetUniformLocation(m_gpuProgram, "uFogPoint");
                m_gpuUFogScale = glGetUniformLocation(m_gpuProgram, "uFogScale");
                m_gpuULightDir = glGetUniformLocation(m_gpuProgram, "uLightDir");
                m_gpuULightCol = glGetUniformLocation(m_gpuProgram, "uLightCol");
                m_gpuUAmbient = glGetUniformLocation(m_gpuProgram, "uAmbient");
                m_gpuUDetailRef = glGetUniformLocation(m_gpuProgram, "uDetailRef");
                m_gpuUDetailDirAlpha = glGetUniformLocation(m_gpuProgram, "uDetailDirAlpha");
                m_gpuUDetailProj = glGetUniformLocation(m_gpuProgram, "uDetailProj");
                m_gpuUUvScale = glGetUniformLocation(m_gpuProgram, "uUvScale");
                m_gpuUBatchFlags = glGetUniformLocation(m_gpuProgram, "uBatchFlags");
                m_gpuUScreenToNdc = glGetUniformLocation(m_gpuProgram, "uScreenToNdc");

                glUseProgram(m_gpuProgram);
                glUniform1i(m_gpuUTex, 0);
                glUniform1i(m_gpuUIndexTex, 1);
                glUniform1i(m_gpuUClutTex, 2);

                glGenVertexArrays(1, &m_gpuVao);
                glGenBuffers(1, &m_gpuVbo);
                glGenBuffers(1, &m_gpuEbo);
                glBindVertexArray(m_gpuVao);
                glBindBuffer(GL_ARRAY_BUFFER, m_gpuVbo);
                constexpr GLsizei rawStride = static_cast<GLsizei>(sizeof(gsgpubatch::RawVertex));
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, rawStride, reinterpret_cast<void *>(0));
                glEnableVertexAttribArray(1);
                glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, rawStride, reinterpret_cast<void *>(4 * sizeof(float)));
                glEnableVertexAttribArray(2);
                glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, rawStride, reinterpret_cast<void *>(8 * sizeof(float)));
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_gpuEbo);
                glUseProgram(m_program);
            }
        }
        if (gvs) glDeleteShader(gvs);
        if (gfs) glDeleteShader(gfs);
    }

    glGenVertexArrays(1, &m_vao);
    glGenBuffers(1, &m_vbo);
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    constexpr GLsizei stride = static_cast<GLsizei>(sizeof(GlVertex));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(3 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(7 * sizeof(float)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(10 * sizeof(float)));
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(11 * sizeof(float)));
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(13 * sizeof(float)));
    glEnableVertexAttribArray(6);
    glVertexAttribPointer(6, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(17 * sizeof(float)));

    m_initialized = true;
    return true;
}

GSGlRenderer::FboTarget &GSGlRenderer::GetOrCreateFbo(uint32_t fbp, uint32_t minW, uint32_t minH)
{
    FboTarget &target = m_fbos[fbp];
    const uint32_t logicalW = std::max(640u, minW);
    const uint32_t logicalH = std::max(512u, minH);
    const uint32_t w = gsglscale::scaleDimension(logicalW, m_scale);
    const uint32_t h = gsglscale::scaleDimension(logicalH, m_scale);
    if (target.fbo != 0 && target.width >= w && target.height >= h)
    {
        target.logicalWidth = std::max(target.logicalWidth, logicalW);
        target.logicalHeight = std::max(target.logicalHeight, logicalH);
        return target;
    }

    if (target.colorTex) glDeleteTextures(1, &target.colorTex);
    if (target.fbo) glDeleteFramebuffers(1, &target.fbo);

    target.width = w;
    target.height = h;
    target.logicalWidth = logicalW;
    target.logicalHeight = logicalH;
    target.attachedDepthRb = 0;
    glGenFramebuffers(1, &target.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);

    glGenTextures(1, &target.colorTex);
    glBindTexture(GL_TEXTURE_2D, target.colorTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.colorTex, 0);

    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    target.initialized = true;
    return target;
}

GSGlRenderer::DepthTarget &GSGlRenderer::GetOrCreateDepthTarget(uint32_t zbp, uint32_t minW, uint32_t minH)
{
    DepthTarget &dt = m_depthTargets[zbp];
    const uint32_t w = std::max(gsglscale::scaleDimension(640u, m_scale), minW);
    const uint32_t h = std::max(gsglscale::scaleDimension(512u, m_scale), minH);
    if (dt.rb != 0 && dt.width >= w && dt.height >= h)
        return dt;

    if (dt.rb) glDeleteRenderbuffers(1, &dt.rb);
    dt.width = w;
    dt.height = h;
    dt.needsClear = true;
    glGenRenderbuffers(1, &dt.rb);
    glBindRenderbuffer(GL_RENDERBUFFER, dt.rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
    return dt;
}

void GSGlRenderer::EvictOldTexturesIfNeeded(std::vector<uint64_t> &outEvictedKeys)
{
    while (m_textures.size() > 2048u)
    {
        uint64_t oldestKey = 0;
        uint64_t oldestFrame = UINT64_MAX;
        for (const auto &[k, entry] : m_textures)
        {
            if (entry.lastUsedFrame < m_frameCounter && entry.lastUsedFrame < oldestFrame)
            {
                oldestFrame = entry.lastUsedFrame;
                oldestKey = k;
            }
        }
        if (oldestFrame == UINT64_MAX)
            break;
        glDeleteTextures(1, &m_textures[oldestKey].texId);
        m_textures.erase(oldestKey);
        outEvictedKeys.push_back(oldestKey);
    }
}

uint32_t GSGlRenderer::GetOrUploadTexture(const GSGlCommand &cmd)
{
    if (!cmd.state.prim.tme || cmd.textureKey == 0)
        return 0;
    auto it = m_textures.find(cmd.textureKey);
    if (it != m_textures.end())
    {
        it->second.lastUsedFrame = m_frameCounter;
        if (cmd.paletted)
            GetOrUploadPalette(cmd);
        return it->second.texId;
    }
    if (cmd.paletted ? (!cmd.indexPixels || cmd.indexPixels->empty())
                     : (!cmd.texturePixels || cmd.texturePixels->empty()))
        return 0;

    GLuint texId = 0;
    glGenTextures(1, &texId);
    glBindTexture(GL_TEXTURE_2D, texId);
    bool isHd = false;
    if (cmd.paletted)
    {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8UI, cmd.state.textureWidth, cmd.state.textureHeight,
                     0, GL_RED_INTEGER, GL_UNSIGNED_BYTE, cmd.indexPixels->data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    else
    {
        if (m_hdTextures.dumpingEnabled())
            m_hdTextures.dumpRgba(cmd.textureKey, cmd.state.textureWidth, cmd.state.textureHeight, cmd.texturePixels->data());

        uint32_t hdW = 0u, hdH = 0u;
        std::vector<uint8_t> hdRgba;
        if (m_hdTextures.hasReplacement(cmd.textureKey) &&
            m_hdTextures.loadReplacementRgba(cmd.textureKey, hdW, hdH, hdRgba))
        {
            isHd = true;
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(hdW), static_cast<GLsizei>(hdH),
                         0, GL_RGBA, GL_UNSIGNED_BYTE, hdRgba.data());
        }
        else
        {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, cmd.state.textureWidth, cmd.state.textureHeight,
                         0, GL_RGBA, GL_UNSIGNED_BYTE, cmd.texturePixels->data());
        }

        if (isHd || m_aniso > 1u)
        {
            glGenerateMipmap(GL_TEXTURE_2D);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            constexpr GLenum kTexMaxAnisoExt = 0x84FE;
            constexpr GLenum kMaxTexMaxAnisoExt = 0x84FF;
            float maxAniso = 1.0f;
            glGetFloatv(kMaxTexMaxAnisoExt, &maxAniso);
            const float wantAniso = isHd ? static_cast<float>(std::max(m_aniso, 16u)) : static_cast<float>(m_aniso);
            if (maxAniso >= 1.0f)
                glTexParameterf(GL_TEXTURE_2D, kTexMaxAnisoExt, std::min(wantAniso, maxAniso));
        }
        else
        {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    m_textures[cmd.textureKey] = GlTextureEntry{texId, cmd.state.textureWidth, cmd.state.textureHeight, m_frameCounter, isHd};
    if (cmd.paletted)
        GetOrUploadPalette(cmd);
    return texId;
}

// Palettes live in m_textures too, so eviction and the backend's uploaded-key
// bookkeeping treat them like any texture.
uint32_t GSGlRenderer::GetOrUploadPalette(const GSGlCommand &cmd)
{
    auto it = m_textures.find(cmd.clutKey);
    if (it != m_textures.end())
    {
        it->second.lastUsedFrame = m_frameCounter;
        return it->second.texId;
    }
    if (!cmd.clutPixels || cmd.clutPixels->size() != 256u)
        return 0;
    GLuint texId = 0;
    glGenTextures(1, &texId);
    glBindTexture(GL_TEXTURE_2D, texId);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, cmd.clutPixels->data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    m_textures[cmd.clutKey] = GlTextureEntry{texId, 256, 1, m_frameCounter};
    return texId;
}

// PS2X_VU1_GPU_CLIP: every vertex goes out with its w, and the attributes
// times w, so the GPU clips and interpolates what the guest clipper would.
void GSGlRenderer::EmitUnclippedTriangle(const GSGlCommand &cmd, std::vector<GlVertex> &outVerts,
                                         const gsunclipped::ScreenToNdc &map) const
{
    const bool flat = !cmd.state.prim.iip;
    const GSVertex &last = cmd.vertices[2];
    for (const GSVertex &vertex : cmd.vertices)
    {
        const GSVertex &colour = flat ? last : vertex;
        const gsunclipped::ClipSpaceVertex clip = gsunclipped::toClipSpace(vertex, map);
        outVerts.push_back(GlVertex{
            clip.x, clip.y, clip.depth,
            colour.r / 255.0f, colour.g / 255.0f, colour.b / 255.0f, colour.a / 255.0f,
            clip.s, clip.t, 1.0f,
            vertex.fog / 255.0f,
            clip.w, 1.0f,
            vertex.clipDistance});
    }
}

void GSGlRenderer::EmitCommandVertices(const GSGlCommand &cmd, std::vector<GlVertex> &outVerts, const FboTarget &fbo) const
{
    const auto &ctx = cmd.state.context;
    const float invHalfW = 2.0f / static_cast<float>(std::max(1u, fbo.logicalWidth));
    const float invHalfH = 2.0f / static_cast<float>(std::max(1u, fbo.logicalHeight));
    const float ofx = static_cast<float>(ctx.xyoffset.ofx >> 4);
    const float ofy = static_cast<float>(ctx.xyoffset.ofy >> 4);

    auto makeV = [&](const GSVertex &v, uint8_t r, uint8_t g, uint8_t b, uint8_t a) -> GlVertex {
        const float sx = v.x - ofx;
        const float sy = v.y - ofy;
        const float nz = static_cast<float>(v.z) / 16777216.0f;
        const float stx = cmd.state.prim.fst ? (static_cast<float>(v.u) / 16.0f) : v.s;
        const float sty = cmd.state.prim.fst ? (static_cast<float>(v.v) / 16.0f) : v.t;
        const float qVal = cmd.state.prim.fst ? 1.0f : (std::fabs(v.q) < 1e-8f ? 1.0f : std::fabs(v.q));
        return GlVertex{
            sx * invHalfW - 1.0f,
            sy * invHalfH - 1.0f,
            nz,
            r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f,
            stx, sty, qVal,
            v.fog / 255.0f,
            1.0f, 0.0f,
            {1.0f, 1.0f, 1.0f, 1.0f, 1.0f}};
    };

    if (cmd.type == GSGlCommand::Type::Triangle &&
        gsunclipped::needsGpuClip(cmd.vertices, cmd.state.prim.fst))
    {
        EmitUnclippedTriangle(cmd, outVerts, {ofx, ofy, invHalfW, invHalfH});
    }
    else if (cmd.type == GSGlCommand::Type::Triangle)
    {
        const bool flat = !cmd.state.prim.iip;
        const GSVertex &c = cmd.vertices[2];
        for (int i = 0; i < 3; ++i)
        {
            const GSVertex &v = cmd.vertices[i];
            outVerts.push_back(makeV(v, flat ? c.r : v.r, flat ? c.g : v.g, flat ? c.b : v.b, flat ? c.a : v.a));
        }
    }
    else if (cmd.type == GSGlCommand::Type::Sprite)
    {
        GSVertex v0 = cmd.vertices[0];
        GSVertex v1 = cmd.vertices[1];
        v0.z = v1.z;
        const GSVertex &c = cmd.vertices[1];
        GSVertex v01 = v0;
        v01.x = v1.x;
        v01.s = v1.s;
        v01.u = v1.u;
        GSVertex v10 = v1;
        v10.x = v0.x;
        v10.s = v0.s;
        v10.u = v0.u;
        const GlVertex a = makeV(v0, c.r, c.g, c.b, c.a);
        const GlVertex b = makeV(v01, c.r, c.g, c.b, c.a);
        const GlVertex d = makeV(v1, c.r, c.g, c.b, c.a);
        const GlVertex e = makeV(v10, c.r, c.g, c.b, c.a);
        outVerts.push_back(a);
        outVerts.push_back(b);
        outVerts.push_back(d);
        outVerts.push_back(a);
        outVerts.push_back(d);
        outVerts.push_back(e);
    }
    else if (cmd.type == GSGlCommand::Type::Line)
    {
        const bool flat = !cmd.state.prim.iip;
        const GSVertex &c = cmd.vertices[1];
        for (int i = 0; i < 2; ++i)
        {
            const GSVertex &v = cmd.vertices[i];
            outVerts.push_back(makeV(v, flat ? c.r : v.r, flat ? c.g : v.g, flat ? c.b : v.b, flat ? c.a : v.a));
        }
    }
    else if (cmd.type == GSGlCommand::Type::Point)
    {
        const GSVertex &v = cmd.vertices[0];
        outVerts.push_back(makeV(v, v.r, v.g, v.b, v.a));
    }
}

void GSGlRenderer::ApplyDepthState(uint64_t testReg, bool zmask)
{
    glDepthRange(0.0, 1.0);
    glEnable(GL_DEPTH_CLAMP);
    glEnable(GL_DEPTH_TEST);
    const bool zte = ((testReg >> 16) & 1u) != 0u;
    uint32_t ztst = static_cast<uint32_t>((testReg >> 17) & 3u);
    if (!zte)
        ztst = 1u;
    switch (ztst)
    {
    case 0: glDepthFunc(GL_NEVER); break;
    case 1: glDepthFunc(GL_ALWAYS); break;
    case 2: glDepthFunc(GL_GEQUAL); break;
    default: glDepthFunc(GL_GREATER); break;
    }
    glDepthMask(!zmask ? GL_TRUE : GL_FALSE);
}

void GSGlRenderer::ApplyBlendState(bool abe, uint64_t alphaReg)
{
    if (!abe)
    {
        glDisable(GL_BLEND);
        return;
    }
    glEnable(GL_BLEND);
    const uint32_t a = static_cast<uint32_t>(alphaReg & 3u);
    const uint32_t b = static_cast<uint32_t>((alphaReg >> 2) & 3u);
    const uint32_t c = static_cast<uint32_t>((alphaReg >> 4) & 3u);
    const uint32_t d = static_cast<uint32_t>((alphaReg >> 6) & 3u);
    const uint32_t fix = static_cast<uint32_t>((alphaReg >> 32) & 0xFFu);

    glBlendEquation(GL_FUNC_ADD);
    if (a == b)
    {
        if (d == 0)
            glBlendFunc(GL_ONE, GL_ZERO);
        else if (d == 1)
            glBlendFunc(GL_ZERO, GL_ONE);
        else
            glBlendFunc(GL_ZERO, GL_ZERO);
        return;
    }
    if (a == 0 && b == 2 && d == 1)
    {
        if (c == 2)
        {
            const float f = std::min(1.0f, static_cast<float>(fix) / 128.0f);
            glBlendColor(f, f, f, f);
            glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE);
        }
        else
        {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        }
        return;
    }
    if (a == 1 && b == 0 && d == 0)
    {
        glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        return;
    }
    if (c == 2)
    {
        const float f = std::min(1.0f, static_cast<float>(fix) / 128.0f);
        glBlendColor(f, f, f, f);
        glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
        return;
    }
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

void GSGlRenderer::ApplyRenderState(const BatchKey &key, FboTarget &fbo)
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo.fbo);
    DepthTarget &dt = GetOrCreateDepthTarget(key.zbp, fbo.width, fbo.height);
    if (fbo.attachedDepthRb != dt.rb)
    {
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, dt.rb);
        fbo.attachedDepthRb = dt.rb;
    }
    if (dt.needsClear)
    {
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_TRUE);
        glClearDepth(0.0);
        glClear(GL_DEPTH_BUFFER_BIT);
        dt.needsClear = false;
    }
    glViewport(0, 0, static_cast<GLsizei>(fbo.width), static_cast<GLsizei>(fbo.height));
    glEnable(GL_SCISSOR_TEST);
    const auto sc = gsglscale::scaleScissor(key.scX0, key.scY0, key.scX1, key.scY1, m_scale);
    glScissor(sc.x, sc.y, sc.w, sc.h);

    glDisable(GL_CULL_FACE);
    const bool ate = (key.test & 1u) != 0u;
    const int atst = static_cast<int>((key.test >> 1) & 7u);
    const int aref = static_cast<int>((key.test >> 4) & 0xFFu);
    const int afail = static_cast<int>((key.test >> 12) & 3u);
    bool cmR = (key.fbmsk & 0xFFu) != 0xFFu;
    bool cmG = ((key.fbmsk >> 8) & 0xFFu) != 0xFFu;
    bool cmB = ((key.fbmsk >> 16) & 0xFFu) != 0xFFu;
    bool cmA = ((key.fbmsk >> 24) & 0xFFu) != 0xFFu;
    bool zmaskEff = key.zmask;
    if (ate && atst == 0)
    {
        if (afail == 1) zmaskEff = true;
        else if (afail == 2) cmR = cmG = cmB = cmA = false;
        else if (afail == 3) { cmA = false; zmaskEff = true; }
    }
    glColorMask(cmR, cmG, cmB, cmA);

    ApplyDepthState(key.test, zmaskEff);
    ApplyBlendState(key.abe, key.alpha);
    ApplyFragmentUniforms(key, false, false);
}

void GSGlRenderer::ApplyFragmentUniforms(const BatchKey &key, bool flatShade, bool useGpuProgram) const
{
    const bool ate = (key.test & 1u) != 0u;
    const int atst = static_cast<int>((key.test >> 1) & 7u);
    const int aref = static_cast<int>((key.test >> 4) & 0xFFu);
    const int afail = static_cast<int>((key.test >> 12) & 3u);

    glUniform1i(useGpuProgram ? m_gpuUUseTex : m_uUseTex, key.tme ? 1 : 0);
    glUniform1i(useGpuProgram ? m_gpuUPaletted : m_uPaletted, 0);
    glUniform1i(useGpuProgram ? m_gpuUFst : m_uFst, key.fst ? 1 : 0);
    glUniform1i(useGpuProgram ? m_gpuUTfx : m_uTfx, key.tfx);
    glUniform1i(useGpuProgram ? m_gpuUTcc : m_uTcc, key.tcc);
    glUniform2f(useGpuProgram ? m_gpuUTexSize : m_uTexSize,
                static_cast<float>(key.texW), static_cast<float>(key.texH));
    glUniform2i(useGpuProgram ? m_gpuUClampMode : m_uClampMode,
                static_cast<GLint>(key.clamp & 3u), static_cast<GLint>((key.clamp >> 2) & 3u));
    glUniform4i(useGpuProgram ? m_gpuUClampMinMax : m_uClampMinMax,
                static_cast<GLint>((key.clamp >> 4) & 0x3FFu),
                static_cast<GLint>((key.clamp >> 14) & 0x3FFu),
                static_cast<GLint>((key.clamp >> 24) & 0x3FFu),
                static_cast<GLint>((key.clamp >> 34) & 0x3FFu));

    glUniform4i(useGpuProgram ? m_gpuUAlphaTest : m_uAlphaTest, ate ? 1 : 0, atst, aref, afail);
    glUniform1i(useGpuProgram ? m_gpuUFge : m_uFge, key.fge ? 1 : 0);
    glUniform3f(useGpuProgram ? m_gpuUFogColor : m_uFogColor,
                key.fogR / 255.0f, key.fogG / 255.0f, key.fogB / 255.0f);
    glUniform1i(useGpuProgram ? m_gpuUAbe : m_uAbe, key.abe ? 1 : 0);
    glUniform1i(useGpuProgram ? m_gpuULinear : m_uLinear, key.linear ? 1 : 0);
    const float zMax = (key.zpsm == GS_PSM_Z16 || key.zpsm == GS_PSM_Z16S)
                           ? (65535.0f / 16777216.0f)
                           : ((key.zpsm == GS_PSM_Z24) ? (16777215.0f / 16777216.0f) : 1.0f);
    glUniform1f(useGpuProgram ? m_gpuUZMax : m_uZMax, zMax);
    glUniform1i(useGpuProgram ? m_gpuUFlat : m_uFlat, flatShade ? 1 : 0);
}

uint32_t GSGlRenderer::CopyFboForFeedback(const FboTarget &src)
{
    if (m_feedbackTarget.fbo == 0 || m_feedbackTarget.width != src.width || m_feedbackTarget.height != src.height)
    {
        if (m_feedbackTarget.colorTex) glDeleteTextures(1, &m_feedbackTarget.colorTex);
        if (m_feedbackTarget.fbo) glDeleteFramebuffers(1, &m_feedbackTarget.fbo);
        m_feedbackTarget.width = src.width;
        m_feedbackTarget.height = src.height;
        glGenFramebuffers(1, &m_feedbackTarget.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, m_feedbackTarget.fbo);
        glGenTextures(1, &m_feedbackTarget.colorTex);
        glBindTexture(GL_TEXTURE_2D, m_feedbackTarget.colorTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(src.width), static_cast<GLsizei>(src.height), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_feedbackTarget.colorTex, 0);
    }

    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_feedbackTarget.fbo);
    glBlitFramebuffer(0, 0, static_cast<GLint>(src.width), static_cast<GLint>(src.height),
                      0, 0, static_cast<GLint>(src.width), static_cast<GLint>(src.height),
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    return m_feedbackTarget.colorTex;
}

void GSGlRenderer::FlushBatch(const BatchKey &key, const std::vector<GlVertex> &verts)
{
    if (verts.empty())
        return;
    const uint32_t minW = std::max(640u, static_cast<uint32_t>(key.scX1) + 1u);
    const uint32_t minH = std::max(512u, static_cast<uint32_t>(key.scY1) + 1u);
    FboTarget &fbo = GetOrCreateFbo(key.fbp, minW, minH);
    fbo.drawCount += static_cast<uint32_t>(verts.size());
    m_lastActiveFbp = key.fbp;

    uint32_t resolvedTex = 0;
    uint32_t resolvedClut = 0;
    bool isScaledFboTex = false;
    bool isHdTex = false;
    float sampleDenomW = static_cast<float>(std::max<uint16_t>(1u, key.texW));
    float sampleDenomH = static_cast<float>(std::max<uint16_t>(1u, key.texH));
    if (key.tme)
    {
        auto fboIt = m_fbos.find(key.tbp0);
        if (fboIt != m_fbos.end())
        {
            resolvedTex = (key.tbp0 == key.fbp) ? CopyFboForFeedback(fbo) : fboIt->second.colorTex;
            isScaledFboTex = (m_scale > 1u);
            const FboTarget &srcFbo = (key.tbp0 == key.fbp) ? fbo : fboIt->second;
            sampleDenomW = static_cast<float>(std::max(1u, srcFbo.logicalWidth));
            sampleDenomH = static_cast<float>(std::max(1u, srcFbo.logicalHeight));
            static const bool traceBadTri = std::getenv("PS2X_TRACE_BAD_TRI") != nullptr;
            if (traceBadTri)
            {
                static std::set<uint64_t> seenCol;
                const uint64_t ck = (static_cast<uint64_t>(key.fbp) << 32) |
                                    (static_cast<uint64_t>(key.tbp0) << 8) | key.psm;
                if (seenCol.size() < 30u && seenCol.insert(ck).second)
                {
                    std::fprintf(stderr,
                                 "[fbo-tex-collision] fbp=%u tbp0=%u fbw=%u sc=(%u,%u,%u,%u) abe=%d alpha=0x%llx verts=%zu\n",
                                 key.fbp, key.tbp0, key.fbw, key.scX0, key.scY0, key.scX1, key.scY1,
                                 key.abe ? 1 : 0, static_cast<unsigned long long>(key.alpha), verts.size());
                }
            }
        }
        else if (key.texKey != 0)
        {
            auto it = m_textures.find(key.texKey);
            if (it != m_textures.end())
            {
                resolvedTex = it->second.texId;
                isHdTex = it->second.isHd;
            }
            if (key.paletted && resolvedTex != 0)
            {
                auto clutIt = m_textures.find(key.clutKey);
                if (clutIt != m_textures.end())
                    resolvedClut = clutIt->second.texId;
                else
                    resolvedTex = 0;
            }
        }
    }

    static const bool traceBadTri = std::getenv("PS2X_TRACE_BAD_TRI") != nullptr;
    if (traceBadTri)
    {
        static uint64_t batchCount = 0;
        static std::map<uint32_t, uint64_t> blendHist;
        static std::map<uint32_t, uint64_t> testHist;
        const uint32_t bKey = (key.abe ? 0x10000u : 0u) |
                              (static_cast<uint32_t>(key.alpha & 0xFFu) << 8) |
                              static_cast<uint32_t>((key.alpha >> 32) & 0xFFu);
        const uint32_t tKey = static_cast<uint32_t>(key.test & 0x3FFFu);
        ++blendHist[bKey];
        ++testHist[tKey];
        ++batchCount;
        if (batchCount == 2000u || batchCount == 10000u || batchCount == 30000u)
        {
            std::fprintf(stderr, "[gs-hist] batches=%llu\n", static_cast<unsigned long long>(batchCount));
            for (const auto &kv : blendHist)
            {
                std::fprintf(stderr, "  blend abe=%u abcd=0x%02x fix=0x%02x count=%llu\n",
                             (kv.first >> 16) & 1u, (kv.first >> 8) & 0xFFu, kv.first & 0xFFu,
                             static_cast<unsigned long long>(kv.second));
            }
            for (const auto &kv : testHist)
            {
                std::fprintf(stderr, "  test ate=%u atst=%u aref=%u afail=%u count=%llu\n",
                             kv.first & 1u, (kv.first >> 1) & 7u, (kv.first >> 4) & 0xFFu, (kv.first >> 12) & 3u,
                             static_cast<unsigned long long>(kv.second));
            }
        }
    }

    ApplyRenderState(key, fbo);
    glUniform1i(m_uHwSample, (key.tme && !key.paletted && resolvedTex != 0 && (isScaledFboTex || isHdTex || m_aniso > 1u)) ? 1 : 0);
    glUniform2f(m_uSampleDenom, sampleDenomW, sampleDenomH);
    if (key.tme)
    {
        if (resolvedTex != 0 && resolvedClut != 0)
        {
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, resolvedTex);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, resolvedClut);
            glActiveTexture(GL_TEXTURE0);
            glUniform1i(m_uPaletted, 1);
        }
        else if (resolvedTex != 0)
        {
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, resolvedTex);
            glUniform1i(m_uTex, 0);
        }
        else
        {
            glUniform1i(m_uUseTex, 0);
        }
    }

    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(verts.size() * sizeof(GlVertex)), verts.data(), GL_STREAM_DRAW);
    // gl_ClipDistance: the guest's clip planes on GPU-clipped triangles.
    for (GLenum plane = 0u; plane < gsunclipped::kClipPlanes; ++plane)
        glEnable(GL_CLIP_DISTANCE0 + plane);
    glDrawArrays(key.primMode, 0, static_cast<GLsizei>(verts.size()));
    for (GLenum plane = 0u; plane < gsunclipped::kClipPlanes; ++plane)
        glDisable(GL_CLIP_DISTANCE0 + plane);
}

void GSGlRenderer::DrawGpuVertexBatch(const GSGlCommand &cmd)
{
    if (!m_gpuProgram || !cmd.gpuBatch || cmd.gpuBatch->vertices.empty() || cmd.gpuBatch->indices.empty())
        return;

    const auto &ctx = cmd.state.context;
    BatchKey key{};
    key.fbp = framePageToBlock(ctx.frame.fbp);
    key.fbw = ctx.frame.fbw;
    key.psm = ctx.frame.psm;
    key.fbmsk = ctx.frame.fbmsk;
    key.zbp = ctx.zbuf.zbp;
    key.zpsm = ctx.zbuf.psm;
    key.zmask = ctx.zbuf.zmask;
    key.scX0 = ctx.scissor.x0;
    key.scY0 = ctx.scissor.y0;
    key.scX1 = ctx.scissor.x1;
    key.scY1 = ctx.scissor.y1;
    key.texKey = cmd.textureKey;
    key.clutKey = cmd.clutKey;
    key.paletted = cmd.paletted;
    key.tbp0 = ctx.tex0.tbp0;
    key.test = ctx.test;
    key.alpha = ctx.alpha;
    key.clamp = ctx.clamp;
    key.primMode = GL_TRIANGLES;
    key.tme = cmd.state.prim.tme;
    key.fst = cmd.state.prim.fst;
    key.abe = cmd.state.prim.abe;
    key.fge = cmd.state.prim.fge;
    key.linear = cmd.state.linearFilter;
    key.tfx = ctx.tex0.tfx;
    key.tcc = ctx.tex0.tcc;
    key.texW = cmd.state.textureWidth;
    key.texH = cmd.state.textureHeight;
    key.fogR = cmd.state.fogR;
    key.fogG = cmd.state.fogG;
    key.fogB = cmd.state.fogB;

    const uint32_t minW = std::max(640u, static_cast<uint32_t>(key.scX1) + 1u);
    const uint32_t minH = std::max(512u, static_cast<uint32_t>(key.scY1) + 1u);
    FboTarget &fbo = GetOrCreateFbo(key.fbp, minW, minH);
    fbo.drawCount += static_cast<uint32_t>(cmd.gpuBatch->indices.size());
    m_lastActiveFbp = key.fbp;

    uint32_t resolvedTex = 0;
    uint32_t resolvedClut = 0;
    bool isScaledFboTex = false;
    bool isHdTex = false;
    float sampleDenomW = static_cast<float>(std::max<uint16_t>(1u, key.texW));
    float sampleDenomH = static_cast<float>(std::max<uint16_t>(1u, key.texH));
    if (key.tme)
    {
        auto fboIt = m_fbos.find(key.tbp0);
        if (fboIt != m_fbos.end())
        {
            resolvedTex = (key.tbp0 == key.fbp) ? CopyFboForFeedback(fbo) : fboIt->second.colorTex;
            isScaledFboTex = (m_scale > 1u);
            const FboTarget &srcFbo = (key.tbp0 == key.fbp) ? fbo : fboIt->second;
            sampleDenomW = static_cast<float>(std::max(1u, srcFbo.logicalWidth));
            sampleDenomH = static_cast<float>(std::max(1u, srcFbo.logicalHeight));
        }
        else if (key.texKey != 0)
        {
            auto it = m_textures.find(key.texKey);
            if (it != m_textures.end())
            {
                resolvedTex = it->second.texId;
                isHdTex = it->second.isHd;
            }
            if (key.paletted && resolvedTex != 0)
            {
                auto clutIt = m_textures.find(key.clutKey);
                if (clutIt != m_textures.end())
                    resolvedClut = clutIt->second.texId;
                else
                    resolvedTex = 0;
            }
        }
    }

    glUseProgram(m_gpuProgram);
    ApplyRenderState(key, fbo);
    ApplyFragmentUniforms(key, !cmd.state.prim.iip, true);
    glUniform1i(m_gpuUHwSample,
                (key.tme && !key.paletted && resolvedTex != 0 && (isScaledFboTex || isHdTex || m_aniso > 1u)) ? 1 : 0);
    glUniform2f(m_gpuUSampleDenom, sampleDenomW, sampleDenomH);
    if (key.tme)
    {
        if (resolvedTex != 0 && resolvedClut != 0)
        {
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, resolvedTex);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, resolvedClut);
            glActiveTexture(GL_TEXTURE0);
            glUniform1i(m_gpuUPaletted, 1);
        }
        else if (resolvedTex != 0)
        {
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, resolvedTex);
            glUniform1i(m_gpuUTex, 0);
        }
        else
        {
            glUniform1i(m_gpuUUseTex, 0);
        }
    }

    const gsgpubatch::BatchUniforms &u = cmd.gpuBatch->uniforms;
    glUniformMatrix4fv(m_gpuUMvp, 1, GL_FALSE, &u.mvp[0][0]);
    glUniform4fv(m_gpuUColourScale, 1, u.colourScale);
    glUniform4fv(m_gpuUEmitColourScale, 1, u.emitColourScale);
    glUniform4fv(m_gpuUFogPoint, 1, u.fogPoint);
    glUniform4fv(m_gpuUFogScale, 1, u.fogScale);
    glUniform4fv(m_gpuULightDir, 3, &u.lightDir[0][0]);
    glUniform4fv(m_gpuULightCol, 3, &u.lightCol[0][0]);
    glUniform4fv(m_gpuUAmbient, 1, u.ambient);
    glUniform4fv(m_gpuUDetailRef, 1, u.detailRef);
    glUniform4fv(m_gpuUDetailDirAlpha, 1, u.detailDirAlpha);
    glUniform4fv(m_gpuUDetailProj, 4, &u.detailProj[0][0]);
    glUniform1f(m_gpuUUvScale, u.uvScale[0]);
    glUniform1i(m_gpuUBatchFlags, static_cast<GLint>(u.flags));
    const float invHalfW = 2.0f / static_cast<float>(std::max(1u, fbo.logicalWidth));
    const float invHalfH = 2.0f / static_cast<float>(std::max(1u, fbo.logicalHeight));
    const float ofx = static_cast<float>(ctx.xyoffset.ofx >> 4);
    const float ofy = static_cast<float>(ctx.xyoffset.ofy >> 4);
    glUniform4f(m_gpuUScreenToNdc, ofx, ofy, invHalfW, invHalfH);

    glBindVertexArray(m_gpuVao);
    glBindBuffer(GL_ARRAY_BUFFER, m_gpuVbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(cmd.gpuBatch->vertices.size() * sizeof(gsgpubatch::RawVertex)),
                 cmd.gpuBatch->vertices.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_gpuEbo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(cmd.gpuBatch->indices.size() * sizeof(uint16_t)),
                 cmd.gpuBatch->indices.data(), GL_STREAM_DRAW);
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(cmd.gpuBatch->indices.size()), GL_UNSIGNED_SHORT, nullptr);
    glUseProgram(m_program);
}

uint32_t GSGlRenderer::PickSourceFbp(const GSPresentationRequest &request, uint32_t &outW, uint32_t &outH, uint32_t &outDisplayFbp) const
{
    const bool en1 = (request.pmode & 1u) != 0u;
    const uint64_t dispfb = en1 ? request.dispfb1 : request.dispfb2;
    const uint64_t display = en1 ? request.display1 : request.display2;
    const uint32_t fbp = static_cast<uint32_t>(dispfb & 0x1FFu);
    const uint32_t magh = static_cast<uint32_t>((display >> 23) & 0x07u);
    const uint32_t dw = static_cast<uint32_t>((display >> 32) & 0x0FFFu);
    const uint32_t dh = static_cast<uint32_t>((display >> 44) & 0x0FFFu);
    outW = (dw + 1u) / (magh + 1u);
    outH = dh + 1u;
    if (outW < 64u || outH < 64u)
    {
        outW = 640u;
        outH = 448u;
    }
    outW = std::min<uint32_t>(outW, 640u);
    outH = std::min<uint32_t>(outH, 512u);
    outDisplayFbp = fbp;

    const uint32_t displayBlock = framePageToBlock(fbp);
    if (fbp != 0u && m_fbos.count(displayBlock))
        return displayBlock;

    uint32_t bestAnyFbp = m_lastActiveFbp;
    uint32_t bestAnyDraws = 0u;
    for (const auto &[k, f] : m_fbos)
    {
        if (f.drawCount > bestAnyDraws)
        {
            bestAnyFbp = k;
            bestAnyDraws = f.drawCount;
        }
    }
    return bestAnyFbp;
}

PresentationFrame GSGlRenderer::ReadbackPresentation(const GSPresentationRequest &request)
{
    uint32_t w = 0, h = 0, displayFbp = 0;
    const uint32_t srcFbp = PickSourceFbp(request, w, h, displayFbp);
    auto it = m_fbos.find(srcFbp);
    if (it == m_fbos.end() || w == 0 || h == 0)
        return {};

    const FboTarget &fbo = it->second;
    const uint32_t logicalReadW = std::min(w, fbo.logicalWidth);
    const uint32_t logicalReadH = std::min(h, fbo.logicalHeight);
    const uint32_t readW = gsglscale::scaleDimension(logicalReadW, m_scale);
    const uint32_t readH = gsglscale::scaleDimension(logicalReadH, m_scale);

    PresentationFrame frame{};
    frame.width = readW;
    frame.height = readH;
    frame.displayFbp = displayFbp;
    frame.sourceFbp = srcFbp;

    if (m_presentTarget.fbo == 0 || m_presentTarget.width != readW || m_presentTarget.height != readH)
    {
        if (m_presentTarget.colorTex) glDeleteTextures(1, &m_presentTarget.colorTex);
        if (m_presentTarget.fbo) glDeleteFramebuffers(1, &m_presentTarget.fbo);
        m_presentTarget.width = readW;
        m_presentTarget.height = readH;
        glGenFramebuffers(1, &m_presentTarget.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, m_presentTarget.fbo);
        glGenTextures(1, &m_presentTarget.colorTex);
        glBindTexture(GL_TEXTURE_2D, m_presentTarget.colorTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(readW), static_cast<GLsizei>(readH), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_presentTarget.colorTex, 0);
    }

    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (m_postProgram != 0 && m_postMode != gsglscale::PostMode::None)
    {
        glBindFramebuffer(GL_FRAMEBUFFER, m_presentTarget.fbo);
        glViewport(0, 0, static_cast<GLsizei>(readW), static_cast<GLsizei>(readH));
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glUseProgram(m_postProgram);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, fbo.colorTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glUniform1i(m_uPostTex, 0);
        glUniform1i(m_uPostMode, static_cast<int>(m_postMode));
        glUniform2f(m_uPostTexelSize, 1.0f / static_cast<float>(std::max(1u, fbo.width)),
                    1.0f / static_cast<float>(std::max(1u, fbo.height)));
        glUniform2f(m_uPostSrcScale, static_cast<float>(readW) / static_cast<float>(std::max(1u, fbo.width)),
                    static_cast<float>(readH) / static_cast<float>(std::max(1u, fbo.height)));
        glBindVertexArray(m_postVao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindVertexArray(m_vao);
        glUseProgram(m_program);
    }
    else
    {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo.fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_presentTarget.fbo);
        glBlitFramebuffer(0, 0, static_cast<GLint>(readW), static_cast<GLint>(readH),
                          0, 0, static_cast<GLint>(readW), static_cast<GLint>(readH),
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, m_presentTarget.fbo);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }

    frame.glTextureId = m_presentTarget.colorTex;
    frame.glTextureWidth = m_presentTarget.width;
    frame.glTextureHeight = m_presentTarget.height;

    static const bool wantDump = std::getenv("PS2X_GL_DUMP_PPM") != nullptr ||
                                 std::getenv("PS2X_GL_DUMP_PREFIX") != nullptr;
    if (wantDump)
    {
        frame.pixels.resize(static_cast<size_t>(readW) * static_cast<size_t>(readH) * 4u);
        glBindFramebuffer(GL_FRAMEBUFFER, m_presentTarget.fbo);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, static_cast<GLsizei>(readW), static_cast<GLsizei>(readH), GL_RGBA, GL_UNSIGNED_BYTE, frame.pixels.data());
        for (size_t i = 3; i < frame.pixels.size(); i += 4u)
            frame.pixels[i] = 255u;
    }
    return frame;
}

PresentationFrame GSGlRenderer::ExecuteAndPresent(const std::vector<GSGlCommand> &commands,
                                                  const GSPresentationRequest &request,
                                                  bool &outDidRender,
                                                  std::vector<uint64_t> &outEvictedKeys)
{
    outDidRender = false;
    if (!EnsureInitialized())
        return {};

    SavedGlState saved{};
    saved.save();
    glUseProgram(m_program);
    ++m_frameCounter;

    BatchKey activeKey{};
    bool hasActive = false;
    m_batchVerts.clear();

    for (const GSGlCommand &cmd : commands)
    {
        if (cmd.type == GSGlCommand::Type::Clear)
        {
            FlushBatch(activeKey, m_batchVerts);
            m_batchVerts.clear();
            hasActive = false;

            const auto &ctx = cmd.state.context;
            const uint32_t fbp = framePageToBlock(ctx.frame.fbp);
            FboTarget &fbo = GetOrCreateFbo(fbp, std::max(640u, ctx.frame.fbw * 64u), 512u);
            m_lastActiveFbp = fbp;
            glBindFramebuffer(GL_FRAMEBUFFER, fbo.fbo);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDepthMask(GL_TRUE);
            glClearColor((cmd.clearRgba & 0xFFu) / 255.0f,
                         ((cmd.clearRgba >> 8) & 0xFFu) / 255.0f,
                         ((cmd.clearRgba >> 16) & 0xFFu) / 255.0f,
                         ((cmd.clearRgba >> 24) & 0xFFu) / 255.0f);
            glClearDepth(0.0);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            continue;
        }

        if (isFullScreenColorClear(cmd))
        {
            if (hasActive)
            {
                FlushBatch(activeKey, m_batchVerts);
                m_batchVerts.clear();
                hasActive = false;
            }
            const uint32_t targetFbp = framePageToBlock(cmd.state.context.frame.fbp);
            uint32_t pw = 0, ph = 0, pdisp = 0;
            const uint32_t mainFbp = PickSourceFbp(request, pw, ph, pdisp);
            auto fit = m_fbos.find(targetFbp);
            if (targetFbp == mainFbp && fit != m_fbos.end() && fit->second.drawCount >= 1000u)
            {
                PresentationFrame snap = ReadbackPresentation(request);
                if (snap)
                {
                    static const char *seqPrefix = std::getenv("PS2X_GL_DUMP_PREFIX");
                    static uint32_t seqDumps = 0u;
                    if (seqPrefix && m_frameCounter >= 120u && seqDumps < 4u)
                    {
                        size_t nonBlack = 0;
                        for (size_t i = 0; i < snap.pixels.size(); i += 4u)
                            if ((snap.pixels[i] | snap.pixels[i + 1] | snap.pixels[i + 2]) != 0u)
                                ++nonBlack;
                        std::fprintf(stderr,
                                     "[gs-gl] seq=%u targetFbp=%u srcFbp=%u dispFbp=%u clearRgba=(%u,%u,%u,%u) nonblack=%zu\n",
                                     seqDumps, targetFbp, snap.sourceFbp, snap.displayFbp,
                                     cmd.vertices[1].r, cmd.vertices[1].g, cmd.vertices[1].b, cmd.vertices[1].a, nonBlack);
                        char pathBuf[256]{};
                        std::snprintf(pathBuf, sizeof(pathBuf), "%s_%u.ppm", seqPrefix, seqDumps);
                        if (FILE *fp = std::fopen(pathBuf, "wb"))
                        {
                            std::fprintf(fp, "P6\n%u %u\n255\n", snap.width, snap.height);
                            for (size_t i = 0; i < snap.pixels.size(); i += 4u)
                                std::fwrite(&snap.pixels[i], 1, 3, fp);
                            std::fclose(fp);
                        }
                        ++seqDumps;
                    }
                    m_lastCompletedFrame = std::move(snap);
                }
            }
        }

        if (cmd.state.prim.tme)
            GetOrUploadTexture(cmd);

        if (cmd.type == GSGlCommand::Type::GpuVertexBatch)
        {
            if (hasActive)
            {
                FlushBatch(activeKey, m_batchVerts);
                m_batchVerts.clear();
                hasActive = false;
            }
            DrawGpuVertexBatch(cmd);
            continue;
        }

        const auto &ctx = cmd.state.context;
        BatchKey key{};
        key.fbp = framePageToBlock(ctx.frame.fbp);
        key.fbw = ctx.frame.fbw;
        key.psm = ctx.frame.psm;
        key.fbmsk = ctx.frame.fbmsk;
        key.zbp = ctx.zbuf.zbp;
        key.zpsm = ctx.zbuf.psm;
        key.zmask = ctx.zbuf.zmask;
        key.scX0 = ctx.scissor.x0;
        key.scY0 = ctx.scissor.y0;
        key.scX1 = ctx.scissor.x1;
        key.scY1 = ctx.scissor.y1;
        key.texKey = cmd.textureKey;
        key.clutKey = cmd.clutKey;
        key.paletted = cmd.paletted;
        key.tbp0 = ctx.tex0.tbp0;
        key.test = ctx.test;
        key.alpha = ctx.alpha;
        key.clamp = ctx.clamp;
        key.primMode = (cmd.type == GSGlCommand::Type::Line) ? GL_LINES
                       : (cmd.type == GSGlCommand::Type::Point ? GL_POINTS : GL_TRIANGLES);
        key.tme = cmd.state.prim.tme;
        key.fst = cmd.state.prim.fst;
        key.abe = cmd.state.prim.abe;
        key.fge = cmd.state.prim.fge;
        key.linear = cmd.state.linearFilter;
        key.tfx = ctx.tex0.tfx;
        key.tcc = ctx.tex0.tcc;
        key.texW = cmd.state.textureWidth;
        key.texH = cmd.state.textureHeight;
        key.fogR = cmd.state.fogR;
        key.fogG = cmd.state.fogG;
        key.fogB = cmd.state.fogB;

        if (hasActive && !(key == activeKey))
        {
            FlushBatch(activeKey, m_batchVerts);
            m_batchVerts.clear();
        }
        activeKey = key;
        hasActive = true;
        const uint32_t minW = std::max(640u, static_cast<uint32_t>(key.scX1) + 1u);
        const uint32_t minH = std::max(512u, static_cast<uint32_t>(key.scY1) + 1u);
        const FboTarget &fbo = GetOrCreateFbo(key.fbp, minW, minH);
        EmitCommandVertices(cmd, m_batchVerts, fbo);
    }

    if (hasActive)
    {
        FlushBatch(activeKey, m_batchVerts);
        m_batchVerts.clear();
    }

    outDidRender = !m_fbos.empty();
    PresentationFrame frame = m_lastCompletedFrame ? m_lastCompletedFrame : ReadbackPresentation(request);

    static uint32_t s_drawFrames = 0u;
    if (commands.size() > 100u)
        ++s_drawFrames;
    static const char *dumpPath = std::getenv("PS2X_GL_DUMP_PPM");
    // PS2X_GL_DUMP_PPM_FRAME=<n>[,<n>...]: take the picture at presented
    // frame n, for screens too light to count as draw frames (menus). With
    // more than one frame each goes to "<path>.<n>.ppm".
    static std::vector<uint32_t> dumpFrames = [] {
        std::vector<uint32_t> frames;
        const char *text = std::getenv("PS2X_GL_DUMP_PPM_FRAME");
        while (text != nullptr && *text != '\0')
        {
            char *end = nullptr;
            const unsigned long value = std::strtoul(text, &end, 10);
            if (end == text)
                break;
            frames.push_back(static_cast<uint32_t>(value));
            text = *end == ',' ? end + 1 : end;
        }
        return frames;
    }();
    static const bool dumpByFrame = !dumpFrames.empty();
    static const bool dumpSeries = dumpFrames.size() > 1u;
    static bool dumped = false;
    const bool dumpDue = dumpByFrame ? (!dumpFrames.empty() && m_frameCounter >= dumpFrames.front())
                                     : (!dumped && s_drawFrames >= 10u);
    if (dumpPath && dumpDue && frame)
    {
        dumped = true;
        std::string dumpFile = dumpPath;
        if (dumpByFrame)
        {
            if (dumpSeries)
                dumpFile += "." + std::to_string(dumpFrames.front()) + ".ppm";
            dumpFrames.erase(dumpFrames.begin());
        }
        size_t nonBlack = 0;
        for (size_t i = 0; i < frame.pixels.size(); i += 4u)
            if ((frame.pixels[i] | frame.pixels[i + 1] | frame.pixels[i + 2]) != 0u)
                ++nonBlack;
        const GLenum glErr = glGetError();
        std::fprintf(stderr,
                     "[gs-gl] dump drawFrame=%u cmds=%zu srcFbp=%u dispFbp=%u size=%ux%u nonblack=%zu glErr=0x%x fbos=[",
                     s_drawFrames, commands.size(), frame.sourceFbp, frame.displayFbp,
                     frame.width, frame.height, nonBlack, static_cast<unsigned>(glErr));
        for (const auto &[k, f] : m_fbos)
            std::fprintf(stderr, "%u(%ux%u,d=%u),", k, f.width, f.height, f.drawCount);
        std::fprintf(stderr, "]\n");
        if (FILE *fp = std::fopen(dumpFile.c_str(), "wb"))
        {
            std::fprintf(fp, "P6\n%u %u\n255\n", frame.width, frame.height);
            for (size_t i = 0; i < frame.pixels.size(); i += 4u)
                std::fwrite(&frame.pixels[i], 1, 3, fp);
            std::fclose(fp);
        }
        else
        {
            std::fprintf(stderr, "[gs-gl] PS2X_GL_DUMP_PPM: não consegui criar '%s': %s\n",
                         dumpFile.c_str(), std::strerror(errno));
        }
    }

    EvictOldTexturesIfNeeded(outEvictedKeys);
    saved.restore();
    return frame;
}
