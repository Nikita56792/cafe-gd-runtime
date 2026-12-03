#include "math.h"

#include <algorithm>

Vec3 vec3_cross(Vec3 a, Vec3 b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

float vec3_dot(Vec3 a, Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Mat4 mat4_perspective(float fovy, float aspect, float near_z, float far_z) {
    float f = 1.0f / std::tan(fovy / 2.0f);
    Mat4 res = {0};
    res.m[0] = f / aspect;
    res.m[5] = f;
    // GX2 / AMD R600 (and Cemu) clip and store depth in the D3D-style [0,1] range,
    // NOT OpenGL's [-1,1]. With the old GL form (m10=(f+n)/(n-f), m14=2fn/(n-f))
    // clip-Z spans [-1,1]; the near half maps below 0 and the rest is squeezed into
    // [0,1], so gross occlusion works but coplanar/near surfaces resolve wrong
    // (z-fighting: table parts at different levels, projector plates detached from
    // their base). The [0,1] form below distributes depth correctly for hardware.
    // REVERT: if the whole scene's depth inverts on hardware, restore the two GL
    // lines (then GX2 would actually be using [-1,1]).
    res.m[10] = far_z / (near_z - far_z);
    res.m[11] = -1.0f;
    res.m[14] = (far_z * near_z) / (near_z - far_z);
    return res;
}

Mat4 mat4_lookAt(Vec3 eye, Vec3 target, Vec3 up) {
    Vec3 f = (target - eye).normalize();
    Vec3 r = vec3_cross(f, up).normalize();
    Vec3 u = vec3_cross(r, f);

    Mat4 res = Mat4::identity();
    res.m[0] = r.x; res.m[4] = r.y; res.m[8] = r.z;
    res.m[1] = u.x; res.m[5] = u.y; res.m[9] = u.z;
    res.m[2] = -f.x; res.m[6] = -f.y; res.m[10] = -f.z;
    res.m[12] = -vec3_dot(r, eye);
    res.m[13] = -vec3_dot(u, eye);
    res.m[14] = vec3_dot(f, eye);
    return res;
}

Mat4 mat4_translate(Vec3 t) {
    Mat4 res = Mat4::identity();
    res.m[12] = t.x;
    res.m[13] = t.y;
    res.m[14] = t.z;
    return res;
}

Mat4 mat4_rotate(float angle, Vec3 axis) {
    const float length=axis.length();
    if (length<=1e-12f) return Mat4::identity();
    axis=axis*(1.0f/length);
    const float x=axis.x,y=axis.y,z=axis.z,c=std::cos(angle),s=std::sin(angle),t=1-c;
    Mat4 result=Mat4::identity();
    result.m[0]=t*x*x+c; result.m[1]=t*x*y+s*z; result.m[2]=t*x*z-s*y;
    result.m[4]=t*x*y-s*z; result.m[5]=t*y*y+c; result.m[6]=t*y*z+s*x;
    result.m[8]=t*x*z+s*y; result.m[9]=t*y*z-s*x; result.m[10]=t*z*z+c;
    return result;
}

Mat4 mat4_scale(Vec3 s) {
    Mat4 res = Mat4::identity();
    res.m[0] = s.x;
    res.m[5] = s.y;
    res.m[10] = s.z;
    return res;
}

Mat4 mat4_multiply(const Mat4& a, const Mat4& b) {
    Mat4 res = {0};
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            res.m[col * 4 + row] = 
                a.m[0 * 4 + row] * b.m[col * 4 + 0] +
                a.m[1 * 4 + row] * b.m[col * 4 + 1] +
                a.m[2 * 4 + row] * b.m[col * 4 + 2] +
                a.m[3 * 4 + row] * b.m[col * 4 + 3];
        }
    }
    return res;
}

Vec4 mat4_transformVec4(const Mat4& m, const Vec4& v) {
    return {
        m.m[0]*v.x + m.m[4]*v.y + m.m[8]*v.z + m.m[12]*v.w,
        m.m[1]*v.x + m.m[5]*v.y + m.m[9]*v.z + m.m[13]*v.w,
        m.m[2]*v.x + m.m[6]*v.y + m.m[10]*v.z + m.m[14]*v.w,
        m.m[3]*v.x + m.m[7]*v.y + m.m[11]*v.z + m.m[15]*v.w
    };
}

Vec3 vec3_lerp(Vec3 a, Vec3 b, float t) {
    return {
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t
    };
}


Quat quat_slerp(Quat a, Quat b, float t) {
    if (t <= 0.0f) return a;
    if (t >= 1.0f) return b;
    float cosine = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (cosine < 0.0f) {
        b = {-b.x, -b.y, -b.z, -b.w};
        cosine = -cosine;
    }
    if (cosine >= 0.9995f) {
        const float from = 1.0f - t;
        Quat r{from * a.x + t * b.x, from * a.y + t * b.y,
               from * a.z + t * b.z, from * a.w + t * b.w};
        const float l2 = r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w;
        if (l2 > 1e-12f && (l2 < 0.9999f || l2 > 1.0001f)) {
            const float inv = 1.0f / std::sqrt(l2);
            r = {r.x * inv, r.y * inv, r.z * inv, r.w * inv};
        }
        return r;
    }
    const float angle = std::acos(std::clamp(cosine, 0.0f, 1.0f));
    const float inverseSin = 1.0f / std::sin(angle);
    const float from = std::sin((1.0f - t) * angle) * inverseSin;
    const float to = std::sin(t * angle) * inverseSin;
    return {from * a.x + to * b.x, from * a.y + to * b.y,
            from * a.z + to * b.z, from * a.w + to * b.w};
}

double godot_ease(double x, double curve) {
    if (x < 0.0) x = 0.0; else if (x > 1.0) x = 1.0;
    if (curve > 0.0) {
        if (curve < 1.0) return 1.0 - std::pow(1.0 - x, 1.0 / curve);
        return std::pow(x, curve);
    } else if (curve < 0.0) {
        if (x < 0.5) return std::pow(x * 2.0, -curve) * 0.5;
        return (1.0 - std::pow(1.0 - (x - 0.5) * 2.0, -curve)) * 0.5 + 0.5;
    }
    return 0.0;
}

Mat4 mat4_affineInverse(const Mat4& m) {
        // Column-major: basis columns at m[0..2], m[4..6], m[8..10]; T at m[12..14].
        const float a = m.m[0], b = m.m[1], cc = m.m[2];
        const float d = m.m[4], e = m.m[5], f = m.m[6];
        const float g = m.m[8], h = m.m[9], i = m.m[10];
        const float A = e * i - f * h, B = f * g - d * i, C = d * h - e * g;
        float det = a * A + b * B + cc * C;
        if (std::fabs(det) < 1e-20f) det = 1e-20f;
        const float inv = 1.0f / det;
        Mat4 r = Mat4::identity();
        r.m[0] = A * inv;                 r.m[4] = B * inv;                 r.m[8]  = C * inv;
        r.m[1] = (cc * h - b * i) * inv;  r.m[5] = (a * i - cc * g) * inv;  r.m[9]  = (b * g - a * h) * inv;
        r.m[2] = (b * f - cc * e) * inv;  r.m[6] = (cc * d - a * f) * inv;  r.m[10] = (a * e - b * d) * inv;
        const float tx = m.m[12], ty = m.m[13], tz = m.m[14];
        r.m[12] = -(r.m[0] * tx + r.m[4] * ty + r.m[8]  * tz);
        r.m[13] = -(r.m[1] * tx + r.m[5] * ty + r.m[9]  * tz);
        r.m[14] = -(r.m[2] * tx + r.m[6] * ty + r.m[10] * tz);
        return r;
    }

