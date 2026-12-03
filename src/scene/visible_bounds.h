#pragma once
#include "../math/math.h"
#include <cmath>

// Reject only when all eight transformed corners lie outside the same frustum
// plane. This remains conservative under mirrored/nonuniform/sheared parents.
inline bool visibleBoundsTan(const Vec3& lower,const Vec3& upper,const Mat4& modelView,
                             float ty,float aspect,float nearClip,float farClip) {
    const float tx=ty*aspect;
    unsigned outsideEveryCorner=63;
    for (unsigned i=0;i<8;++i) {
        const Vec4 p=mat4_transformVec4(modelView,{i&1 ? upper.x:lower.x,
            i&2 ? upper.y:lower.y,i&4 ? upper.z:lower.z,1});
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return true;
        const float z=-p.z,eps=.0002f*(1+std::abs(p.x)+std::abs(p.y)+std::abs(p.z));
        const unsigned outside=(z<nearClip-eps ? 1u:0u) | (z>farClip+eps ? 2u:0u) |
            (p.x>z*tx+eps ? 4u:0u) | (-p.x>z*tx+eps ? 8u:0u) |
            (p.y>z*ty+eps ? 16u:0u) | (-p.y>z*ty+eps ? 32u:0u);
        outsideEveryCorner&=outside;
        if (outsideEveryCorner==0) return true;
    }
    return outsideEveryCorner==0;
}
inline bool visibleBounds(const Vec3& lower,const Vec3& upper,const Mat4& modelView,
                          float fovDegrees,float aspect,float nearClip,float farClip) {
    return visibleBoundsTan(lower,upper,modelView,std::tan(fovDegrees*.008726646259971648f),aspect,nearClip,farClip);
}
