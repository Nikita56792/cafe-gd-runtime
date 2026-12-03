#pragma once
// ─── ParticleSystem ───────────────────────────────────────────────────────────
// CPU billboard particles reproducing Godot 4's GPUParticles3D + ParticleProcessMaterial
// simulation 1:1 (Phase F). Derived directly from Godot 4.3
// scene/resources/particle_process_material.cpp (the generated process shader):
//
//   start():  TRANSFORM[3].xyz = emission_shape_pos; TRANSFORM = EMISSION_TRANSFORM*TRANSFORM
//             VELOCITY = spread_dir * rand(initial_velocity_min, initial_velocity_max)
//             VELOCITY = (EMISSION_TRANSFORM * vec4(VELOCITY,0)).xyz   // local_coords=false
//             scale    = mix(scale_min, scale_max, rand)
//   process(): force = gravity; VELOCITY += force*DELTA; damping;
//             TRANSFORM[3].xyz += VELOCITY*DELTA;
//             scale *= scale_curve(lifetime_percent);  applied to TRANSFORM basis
//             COLOR  = color * color_ramp(lifetime_percent); a *= alpha_curve(t)
//             turbulence: VELOCITY = mix(VELOCITY, curl_noise_dir*|V|, influence)
//
// local_coords (GPUParticles3D): when TRUE the whole sim runs in the emitter's LOCAL
// space (raw material units — gravity/velocity/scale in local), and the emitter's world
// transform is applied at DRAW (so a small Mixamo emitter scales the huge raw numbers
// down to a small world wisp, and the particles follow the emitter). When FALSE the
// emission transform is baked into the initial pos/velocity and gravity is world-space.
//
// Performance: one persistent MeshGPUBuffer per system, rebuilt in place each frame
// (invalidateVBO + a sub-count draw); particles are pooled (swap-pop recycle).

#include <vector>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <algorithm>

#include "mesh_gpu_buffer.h"
#include "gx2_renderer.h"
#include "../scene/special_nodes.h"
#include "../math/math.h"

struct ParticleConfig {
    // ── ParticleProcessMaterial (raw scene units) ────────────────────────────
    float  initialVelMin = 0.0f;
    float  initialVelMax = 0.0f;
    int    emissionShape = 0;                     // 0=point, 1=sphere, 3=box (Godot ParticleProcessMaterial)
    Vec3   emissionBoxExtents = {0.0f, 0.0f, 0.0f};
    float  emissionSphereRadius = 0.0f;
    Vec3   direction     = {0.0f, 1.0f, 0.0f};
    float flatness = 0.0f;
    float  spreadDeg     = 0.0f;                 // emission cone half-angle (degrees)
    Vec3   gravity       = {0.0f, 0.0f, 0.0f};
    float  damping       = 0.0f;
    float  scaleMin      = 1.0f;
    float  scaleMax      = 1.0f;
    // scale over lifetime: a small 2-point ramp matching the CurveTexture (v0 at t=0,
    // reaching v1 at tKnee, then held). Godot's smoke curves are this shape.
    float  scaleCurveV0  = 1.0f;
    float  scaleCurveV1  = 1.0f;
    float  scaleCurveKnee = 0.33f;
    Vec4   color         = {1.0f, 1.0f, 1.0f, 1.0f};
    float  baseAlpha     = 1.0f;                  // draw-pass material albedo alpha (smoke 0.055)
    float  turbulence    = 0.0f;                  // turbulence_noise_strength
    Vec3   turbulenceSpeed = {0.0f, 0.0f, 0.0f};
    float  turbulenceScale = 1.0f;                // turbulence_noise_scale (Godot default ~9)
    // ── GPUParticles3D ───────────────────────────────────────────────────────
    int    amount        = 16;
    float  lifetime      = 1.0f;
    bool   oneShot       = false;                 // explosiveness 1 burst vs continuous
    bool   localCoords   = true;
    bool shaded = true;
    std::vector<float> scaleSamples;
    float  quadHalf      = 0.5f;                  // QuadMesh size/2 (default 1x1 -> 0.5)
    std::string texture;
};

class ParticleSystem {
public:
    void configure(const ParticleConfig& cfg) { cfg_ = cfg; }
    void clear() { particles_.clear(); emitting_=false; emitAccum_=0; time_=0; }

    // Emitter world transform — basis carries the world scale (the small Mixamo scale that
    // brings the raw local numbers down to a wisp), origin is the spawn point.
    void setEmitterTransform(const Mat4& m) {
        emitter_ = m;
        emitterScale_ = (colLen(m, 0) + colLen(m, 1) + colLen(m, 2)) * (1.0f / 3.0f);
    }

    void setEmitting(bool on) {
        if (on && !emitting_) {
            if (cfg_.oneShot) burst();
            else emitAccum_ = std::max(emitAccum_, 1.0f);
        }
        emitting_ = on;
    }
    bool isEmitting() const { return emitting_; }
    void trigger() { burst(); emitting_ = true; }   // restart one-shot burst
    void prewarm() {
        if (!emitting_ || cfg_.oneShot || cfg_.lifetime <= 0.0f) return;
        constexpr int kSteps = 20;
        const float stepDt = cfg_.lifetime / static_cast<float>(kSteps);
        for (int i = 0; i < kSteps; ++i) update(stepDt);
    }

    void update(float dt) {
        time_ += dt;
        if (emitting_ && !cfg_.oneShot && cfg_.lifetime > 0.0f) {
            const float rate = static_cast<float>(cfg_.amount) / cfg_.lifetime;
            emitAccum_ += rate * dt;
            while (emitAccum_ >= 1.0f &&
                   static_cast<int>(particles_.size()) < cfg_.amount * 2) {
                spawnOne(); emitAccum_ -= 1.0f;
            }
        }
        for (auto& p : particles_) {
            p.age += dt;
            // force = gravity (linear/radial accel = 0 in these materials)
            p.vel.x += cfg_.gravity.x * dt;
            p.vel.y += cfg_.gravity.y * dt;
            p.vel.z += cfg_.gravity.z * dt;
            // turbulence: blend velocity toward a curl-noise direction (Godot turbulence)
            if (cfg_.turbulence > 0.0f) {
                const float infl = std::min(cfg_.turbulence * 0.04f, 0.9f);
                const Vec3 nd = curlNoise(p.pos, p.seed);
                const float vm = vlen(p.vel);
                if (vm > 1e-4f) {
                    p.vel.x = lerp(p.vel.x, nd.x * vm, infl);
                    p.vel.y = lerp(p.vel.y, nd.y * vm, infl);
                    p.vel.z = lerp(p.vel.z, nd.z * vm, infl);
                }
            }
            if (cfg_.damping > 0.0f) {
                const float v = vlen(p.vel) - cfg_.damping * dt;
                if (v <= 0.0f) { p.vel = {0,0,0}; }
                else { const float s = v / std::max(vlen(p.vel), 1e-4f); p.vel.x*=s; p.vel.y*=s; p.vel.z*=s; }
            }
            p.pos.x += p.vel.x * dt;
            p.pos.y += p.vel.y * dt;
            p.pos.z += p.vel.z * dt;
        }
        for (std::size_t i = 0; i < particles_.size();) {
            if (particles_[i].age >= particles_[i].life) {
                particles_[i] = particles_.back(); particles_.pop_back();
            } else { ++i; }
        }
    }

    bool empty() const { return particles_.empty(); }

    template <typename LightFn>
    void render(GX2Renderer& gfx, const Mat4& view, const Mat4& viewProj,
                const Vec3& camRight, const Vec3& camUp,
                int viewIndex, LightFn&& evalLighting) {
        const int n = static_cast<int>(particles_.size());
        if (n <= 0) return;
        GX2TextureEntry* tex = cfg_.texture.empty()
            ? nullptr : gfx.textureCache.getOrLoad(cfg_.texture);

        const uint32_t slot = static_cast<uint32_t>(viewIndex & 1) * 3u + (gfx.resourceFrameSlot() % 3u);
        const bool discMode = cfg_.texture.empty();
        const int vertsPerParticle = discMode ? 9 : 4;
        const int idxPerParticle = discMode ? 24 : 6;
        ensureBuffer(slot, n, discMode);
        Vertex* v = verts_.data();
        static constexpr float kCos8[8] = {1.0f, 0.70710678f, 0.0f, -0.70710678f, -1.0f, -0.70710678f, 0.0f, 0.70710678f};
        static constexpr float kSin8[8] = {0.0f, 0.70710678f, 1.0f,  0.70710678f,  0.0f, -0.70710678f, -1.0f, -0.70710678f};
        const Vec3 normal = Vec3{camRight.y*camUp.z-camRight.z*camUp.y,
            camRight.z*camUp.x-camRight.x*camUp.z,camRight.x*camUp.y-camRight.y*camUp.x}.normalize();
        const Vec3 baseAlbedo = {cfg_.color.x, cfg_.color.y, cfg_.color.z};
        const float* vm = view.m;
        int emitted = 0;
        for (int i = 0; i < n; ++i) {
            const Particle& p = particles_[i];
            const float t = (p.life > 0.0f) ? std::min(p.age / p.life, 1.0f) : 1.0f;
            const float baseScale = p.scaleRand * sampleCurve(t);
            const float half = (cfg_.localCoords ? emitterScale_ : p.worldScale) * baseScale * cfg_.quadHalf;
            if (half <= 1e-4f) continue;
            Vec3 c = cfg_.localCoords ? xformPoint(emitter_, p.pos) : p.pos;
            // Frustum + behind-camera cull in view space before emitting vertices.
            const float vx = vm[0]*c.x + vm[4]*c.y + vm[8]*c.z  + vm[12];
            const float vy = vm[1]*c.x + vm[5]*c.y + vm[9]*c.z  + vm[13];
            const float vz = vm[2]*c.x + vm[6]*c.y + vm[10]*c.z + vm[14];
            const float cDepth = -vz;
            if (cDepth + half < 0.05f) continue;
            if (cDepth > 0.05f) {
                // Conservative wide-FOV frustum reject (covers up to ~110 deg horiz / ~85 deg vert).
                if (std::fabs(vx) > cDepth * 2.1f + half || std::fabs(vy) > cDepth * 1.4f + half) continue;
            }
            float nearFade = 1.0f;
            if (half > 1.0f && cDepth < 0.40f) {
                nearFade = std::clamp((cDepth - 0.05f) / 0.35f, 0.0f, 1.0f);
                if (nearFade <= 0.01f) continue;
            }
            const float a = cfg_.color.w * cfg_.baseAlpha * nearFade;
            if (a <= 0.001f) continue;
            const Vec3 rgb = cfg_.shaded ? evalLighting(c, normal, baseAlbedo) : baseAlbedo;
            const uint8_t cr = toU8(rgb.x), cg = toU8(rgb.y),
                          cb = toU8(rgb.z), ca = toU8(a);
            const Vec3 rx = {camRight.x * half, camRight.y * half, camRight.z * half};
            const Vec3 uy = {camUp.x * half,    camUp.y * half,    camUp.z * half};
            if (discMode) {
                const int b = emitted * 9;
                setV(v[b + 0], c.x, c.y, c.z, 0.5f, 0.5f, cr, cg, cb, ca);
                for (int k = 0; k < 8; ++k) {
                    const float cx = kCos8[k], sy = kSin8[k];
                    setV(v[b + 1 + k],
                         c.x + rx.x * cx + uy.x * sy,
                         c.y + rx.y * cx + uy.y * sy,
                         c.z + rx.z * cx + uy.z * sy,
                         0.5f + 0.5f * cx, 0.5f - 0.5f * sy, cr, cg, cb, ca);
                }
            } else {
                const int b = emitted * 4;
                setV(v[b+0], c.x - rx.x + uy.x, c.y - rx.y + uy.y, c.z - rx.z + uy.z, 0,0, cr,cg,cb,ca);
                setV(v[b+1], c.x + rx.x + uy.x, c.y + rx.y + uy.y, c.z + rx.z + uy.z, 1,0, cr,cg,cb,ca);
                setV(v[b+2], c.x - rx.x - uy.x, c.y - rx.y - uy.y, c.z - rx.z - uy.z, 0,1, cr,cg,cb,ca);
                setV(v[b+3], c.x + rx.x - uy.x, c.y + rx.y - uy.y, c.z + rx.z - uy.z, 1,1, cr,cg,cb,ca);
            }
            ++emitted;
        }
        if (emitted == 0) return;
        for (int i = 0; i < emitted * vertsPerParticle; ++i) verts_[i].normal = normal;
        auto& buf = buf_[slot];
        std::memcpy(buf.vboData, verts_.data(), emitted * vertsPerParticle * sizeof(Vertex));
        buf.invalidateVBO();
        buf.indexCount = static_cast<uint32_t>(emitted * idxPerParticle);
        buf.valid = true;
        // Per-particle lighting is baked into vertex colors above, so draw with the
        // 80-byte mesh-unshaded PS (2 GPRs) instead of the 3.4KB 8-light PS (14 GPRs),
        // eliminating 50-100ms fillrate stalls on large overlapping smoke/blood quads.
        gfx.drawMesh(&buf, viewProj, Mat4::identity(), {1.0f, 1.0f, 1.0f, 1.0f},
                     tex, /*hasAlpha=*/true, /*additive=*/false, /*unshaded=*/true,
                     /*noDepthTest=*/false, /*lightLayerMask=*/0xffffffffu, /*cullMode=*/2,
                     /*preuploadedMeshUBO=*/nullptr, /*alphaDepthWrite=*/false, /*textureFilter=*/3,
                     /*preuploadedLayerUBO=*/nullptr, GX2Renderer::LightShaderProfile::Full);
    }

    void render(GX2Renderer& gfx, const Mat4& viewProj,
                const Vec3& camRight, const Vec3& camUp,
                int viewIndex = 0) {
        render(gfx, Mat4::identity(), viewProj, camRight, camUp, viewIndex,
               [](const Vec3&, const Vec3&, const Vec3& albedo) { return albedo; });
    }

private:
    struct Particle { Vec3 pos, vel; float age, life, seed, scaleRand, worldScale; };

    static float colLen(const Mat4& m, int c) {
        const int o = c * 4;
        return std::sqrt(m.m[o]*m.m[o] + m.m[o+1]*m.m[o+1] + m.m[o+2]*m.m[o+2]);
    }
    static Vec3 xformPoint(const Mat4& m, const Vec3& v) {
        return { m.m[0]*v.x + m.m[4]*v.y + m.m[8]*v.z  + m.m[12],
                 m.m[1]*v.x + m.m[5]*v.y + m.m[9]*v.z  + m.m[13],
                 m.m[2]*v.x + m.m[6]*v.y + m.m[10]*v.z + m.m[14] };
    }
    static Vec3 basisXform(const Mat4& m, const Vec3& v) {
        return { m.m[0]*v.x + m.m[4]*v.y + m.m[8]*v.z,
                 m.m[1]*v.x + m.m[5]*v.y + m.m[9]*v.z,
                 m.m[2]*v.x + m.m[6]*v.y + m.m[10]*v.z };
    }
    static float vlen(const Vec3& v) { return std::sqrt(v.x*v.x + v.y*v.y + v.z*v.z); }
    static float lerp(float a, float b, float t) { return a + (b - a) * t; }
    static uint8_t toU8(float f) {
        if (f <= 0.0f) return 0; if (f >= 1.0f) return 255;
        return static_cast<uint8_t>(f * 255.0f + 0.5f);
    }
    static void setV(Vertex& vt, float x, float y, float z, float u, float vv,
                     uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        vt.pos = {x, y, z}; vt.uv = {u, vv}; vt.normal = {0.0f, 0.0f, 1.0f};
        vt.color[0]=r; vt.color[1]=g; vt.color[2]=b; vt.color[3]=a;
    }
    // Godot scale_curve: ramp v0 -> v1 reaching v1 at the knee, then held.
    float sampleCurve(float t) const {
        if (!cfg_.scaleSamples.empty()) {
            const float x=std::clamp(t,0.0f,1.0f)*(cfg_.scaleSamples.size()-1);
            const size_t lo=size_t(x), hi=std::min(lo+1,cfg_.scaleSamples.size()-1);
            return lerp(cfg_.scaleSamples[lo],cfg_.scaleSamples[hi],x-lo);
        }
        if (t >= cfg_.scaleCurveKnee || cfg_.scaleCurveKnee <= 0.0f) return cfg_.scaleCurveV1;
        const float k = t / cfg_.scaleCurveKnee;
        return cfg_.scaleCurveV0 + (cfg_.scaleCurveV1 - cfg_.scaleCurveV0) * k;
    }
    // Divergence-free curl of cheap value-noise (approximates Godot's curl_3d Perlin turbulence).
    Vec3 curlNoise(const Vec3& pos, float seed) const {
        const float s = cfg_.turbulenceScale * 0.15f;
        Vec3 q = { pos.x * s + cfg_.turbulenceSpeed.x * time_ + seed,
                   pos.y * s + cfg_.turbulenceSpeed.y * time_,
                   pos.z * s + cfg_.turbulenceSpeed.z * time_ };
        const float e = 0.25f;
        auto pot = [](const Vec3& p) -> Vec3 {
            return { std::sin(p.y*1.7f) + std::cos(p.z*1.3f),
                     std::sin(p.z*1.9f) + std::cos(p.x*1.1f),
                     std::sin(p.x*2.1f) + std::cos(p.y*1.5f) };
        };
        Vec3 px1=pot({q.x+e,q.y,q.z}), px0=pot({q.x-e,q.y,q.z});
        Vec3 py1=pot({q.x,q.y+e,q.z}), py0=pot({q.x,q.y-e,q.z});
        Vec3 pz1=pot({q.x,q.y,q.z+e}), pz0=pot({q.x,q.y,q.z-e});
        Vec3 c = { (py1.z-py0.z) - (pz1.y-pz0.y),
                   (pz1.x-pz0.x) - (px1.z-px0.z),
                   (px1.y-px0.y) - (py1.x-py0.x) };
        const float l = vlen(c);
        return (l > 1e-4f) ? Vec3{c.x/l, c.y/l, c.z/l} : Vec3{0,1,0};
    }

    void spawnOne() {
        Particle p;
        // local_coords: spawn at local origin (point emission); world mode bakes the emitter.
        Vec3 dir = cfg_.direction;
        const float dl = vlen(dir); if (dl > 1e-5f) { dir.x/=dl; dir.y/=dl; dir.z/=dl; }
        if (cfg_.spreadDeg > 0.0f) {
            const float sr=cfg_.spreadDeg*0.01745329252f;
            const float a=frand(-sr,sr), b=frand(-sr,sr)*(1-cfg_.flatness);
            const float z=std::cos(b)/std::max(.0001f,std::sqrt(std::abs(std::cos(b))));
            const Vec3 spread{std::sin(a)*z,std::sin(b),std::cos(a)*z};
            Vec3 binormal{dir.z,0,-dir.x};
            if (vlen(binormal)<.0001f) binormal={0,0,1};
            binormal=binormal.normalize();
            const Vec3 normal{binormal.y*dir.z-binormal.z*dir.y,
                binormal.z*dir.x-binormal.x*dir.z,binormal.x*dir.y-binormal.y*dir.x};
            dir=(binormal*spread.x+normal*spread.y+dir*spread.z).normalize();
        }
        Vec3 localSpawn = {0.0f, 0.0f, 0.0f};
        if (cfg_.emissionShape == 3) {
            const float ex = std::fabs(cfg_.emissionBoxExtents.x);
            const float ey = std::fabs(cfg_.emissionBoxExtents.y);
            const float ez = std::fabs(cfg_.emissionBoxExtents.z);
            localSpawn = {frand(-ex, ex), frand(-ey, ey), frand(-ez, ez)};
        } else if (cfg_.emissionShape == 1 && cfg_.emissionSphereRadius > 0.0f) {
            Vec3 d = {frand(-1.0f, 1.0f), frand(-1.0f, 1.0f), frand(-1.0f, 1.0f)};
            const float l = vlen(d);
            const float r = cfg_.emissionSphereRadius * std::cbrt(frand(0.0f, 1.0f));
            if (l > 1e-4f) localSpawn = {d.x / l * r, d.y / l * r, d.z / l * r};
        }
        const float speed = frand(cfg_.initialVelMin, cfg_.initialVelMax);
        if (cfg_.localCoords) {
            p.pos = localSpawn;
            p.vel = {dir.x*speed, dir.y*speed, dir.z*speed};
        } else {
            p.pos = xformPoint(emitter_, localSpawn);
            Vec3 wv = basisXform(emitter_, {dir.x*speed, dir.y*speed, dir.z*speed});
            p.vel = wv;
        }
        p.worldScale=emitterScale_;
        p.age = 0.0f;
        p.life = cfg_.lifetime;
        p.seed = frand(0.0f, 6.2831f);
        p.scaleRand = frand(cfg_.scaleMin, cfg_.scaleMax);
        particles_.push_back(p);
    }
    void burst() {
        particles_.clear();
        for (int i = 0; i < cfg_.amount; ++i) spawnOne();
    }
    void ensureBuffer(uint32_t slot, int n, bool discMode) {
        const int cap = std::max(n, (cfg_.oneShot ? cfg_.amount : cfg_.amount * 2) + 4);
        const int vpp = discMode ? 9 : 4;
        const int ipp = discMode ? 24 : 6;
        if (static_cast<int>(verts_.size()) < cap * vpp) {
            verts_.resize(cap * vpp);
        }
        if (bufCap_[slot] < cap || bufDisc_[slot] != discMode || !buf_[slot].valid) {
            std::vector<uint16_t> idx(cap * ipp);
            if (discMode) {
                for (int q = 0; q < cap; ++q) {
                    const uint16_t b = static_cast<uint16_t>(q * 9);
                    for (int k = 0; k < 8; ++k) {
                        idx[q*24 + k*3 + 0] = b;
                        idx[q*24 + k*3 + 1] = static_cast<uint16_t>(b + 1 + k);
                        idx[q*24 + k*3 + 2] = static_cast<uint16_t>(b + 1 + ((k + 1) & 7));
                    }
                }
            } else {
                for (int q = 0; q < cap; ++q) {
                    const uint16_t b = static_cast<uint16_t>(q * 4);
                    idx[q*6+0]=b; idx[q*6+1]=b+1; idx[q*6+2]=b+2;
                    idx[q*6+3]=b+2; idx[q*6+4]=b+1; idx[q*6+5]=b+3;
                }
            }
            buf_[slot].upload(verts_.data(), cap*vpp*sizeof(Vertex), sizeof(Vertex),
                              idx.data(), cap*ipp*sizeof(uint16_t), cap*ipp);
            bufCap_[slot] = cap;
            bufDisc_[slot] = discMode;
        }
    }
    static float frand(float a, float b) {
        return a + (b - a) * (static_cast<float>(std::rand()) / static_cast<float>(RAND_MAX));
    }

    ParticleConfig cfg_;
    Mat4  emitter_ = Mat4::identity();
    float emitterScale_ = 1.0f;
    float time_ = 0.0f;
    std::vector<Particle> particles_;
    std::vector<Vertex> verts_;
    MeshGPUBuffer buf_[6];
    int bufCap_[6]{0, 0, 0, 0, 0, 0};
    bool bufDisc_[6]{false, false, false, false, false, false};
    bool  emitting_ = false;
    float emitAccum_ = 0.0f;
};
