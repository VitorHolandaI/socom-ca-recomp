#pragma once

#include "runtime/gs/gs_types.h"
#include "runtime/gs/gs_unclipped_note.h"

#include <array>
#include <cmath>

// Homogeneous form of a triangle the guest did not clip (GSVertex::unclipped),
// so the GPU clips it instead. w comes from Q = 1/w, which STQ already carries.
namespace gsunclipped
{
    struct ScreenToNdc
    {
        float offsetX; // XYOFFSET in pixels
        float offsetY;
        float scaleX; // 2 / target width
        float scaleY;
    };

    struct ClipSpaceVertex
    {
        float x, y; // NDC times w
        float depth; // z / 2^24, still divided by w
        float w;
        float s, t; // texture coordinate times w: plain s, t
    };

    // Any vertex outside the fixed-point range sends the whole triangle to the
    // GPU clipper; q must be usable on all three to rebuild w (zero, denormal,
    // infinite and NaN are not: 1/q would not be a finite float).
    inline bool needsGpuClip(const std::array<GSVertex, 3> &vertices, bool fst)
    {
        bool anyUnclipped = false;
        for (const GSVertex &vertex : vertices)
        {
            if (!std::isnormal(vertex.q))
                return false;
            anyUnclipped = anyUnclipped || vertex.unclipped;
        }
        return anyUnclipped && !fst;
    }

    inline ClipSpaceVertex toClipSpace(const GSVertex &vertex, const ScreenToNdc &map)
    {
        const double w = 1.0 / static_cast<double>(vertex.q);
        const double ndcX = (static_cast<double>(vertex.x) - map.offsetX) * map.scaleX - 1.0;
        const double ndcY = (static_cast<double>(vertex.y) - map.offsetY) * map.scaleY - 1.0;
        return ClipSpaceVertex{static_cast<float>(ndcX * w), static_cast<float>(ndcY * w),
                               static_cast<float>(vertex.z / 16777216.0), static_cast<float>(w),
                               static_cast<float>(vertex.s * w), static_cast<float>(vertex.t * w)};
    }
}
