#pragma once
// Mouse-ray picking against the scene's exported CollisionShape3D geometry
// (layout `collider` records). Implements the translated MouseRaycast /
// InteractionManager flow: Camera ray -> nearest body hit, exactly like Godot's
// PhysicsDirectSpaceState3D.intersect_ray over the original StaticBody3D set
// (box + concave trimesh shapes, world transforms with baked scale).
//
// One ray per frame over ~73 colliders (few thousand triangles total) — plain
// linear scan with a world-AABB reject is comfortably real-time on Espresso.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <functional>

#include "../content/layout_loader.h"
#include "../math/math.h"
#include "node.h"

class ScenePicking {
public:
    struct Hit {
        Node* collider = nullptr;   // the owning PhysicsBody scene node
        Vec3  position{0, 0, 0};    // world-space hit point
        Vec3  normal{0, 0, 0};      // world-space surface normal (faces the ray)
        bool  hit = false;
    };

    void clear() { colliders_.clear(); }

    // Resolve body nodes + precompute local-space transforms. Call after the
    // scene tree is built (body paths must resolve).
    void build(const content::SceneLayout& layout, Node* root) {
        colliders_.clear();
        append(layout, root);
    }
    void append(const content::SceneLayout& layout, Node* root) {
        if (!root) return;
        colliders_.reserve(layout.colliders.size());
        for (const auto& lc : layout.colliders) {
            Node* body = root->getNode(lc.bodyPath);
            if (!body) continue;
            Collider c;
            c.body = body;
            c.lifetime = body->lifetime;
            c.kind = lc.kind;
            c.shape=lc.shapePath.empty() ? nullptr : root->getNode(lc.shapePath);
            if(c.shape) c.shapeLifetime=c.shape->lifetime;
            c.world = content::transform3DToMat4(lc.transform);
            c.invWorld = affineInverse(c.world);
            c.bodyLocal = mat4_multiply(affineInverse((c.shape ? c.shape : body)->getGlobalTransform()), c.world);
            c.half = {lc.size.x * 0.5f, lc.size.y * 0.5f, lc.size.z * 0.5f};
            c.radius = lc.radius;
            c.height = lc.height;
            c.triangles = lc.triangles;   // local-space triangle soup (9 floats each)
            computeLocalAABB(c);
            if (c.kind == content::LayoutCollider::CONCAVE && c.triangles.size() >= 12u * 9u) {
                buildTriangleBvh(c);
            }
            c.cachedRenderVersion = (c.shape ? c.shape : body)->getRenderVersion();
            computeWorldAABB(c);
            colliders_.push_back(std::move(c));
        }
    }

    bool colliderCenter(Node* shape, Vec3& point) const {
        for(const auto& c:colliders_) if(c.shape==shape && !c.lifetime.expired() && !c.shapeLifetime.expired()) {
            const Mat4 world=mat4_multiply((c.shape ? c.shape : c.body)->getGlobalTransform(),c.bodyLocal);
            point=xformPoint(world,(c.localMin+c.localMax)*.5f);return true;
        }
        return false;
    }
    bool empty() const { return colliders_.empty(); }
    std::size_t size() const { return colliders_.size(); }

    // Nearest intersection of the segment [from, to] (world space).
    Hit intersectRay(const Vec3& from, const Vec3& to, const std::function<bool(Node*,Node*)>& accepts = {}) const {
        Hit best;
        float bestT = 1.0f + 1e-6f;
        const Vec3 dir = {to.x - from.x, to.y - from.y, to.z - from.z};
        const uint32_t topo = Node::getTopologyVersion();
        if (prunedTopologyVersion_ != topo) {
            prunedTopologyVersion_ = topo;
            colliders_.erase(std::remove_if(colliders_.begin(), colliders_.end(),
                [](const Collider& c) { return c.lifetime.expired(); }), colliders_.end());
        }
        for (auto& c : colliders_) {
            if (c.lifetime.expired() || c.body->is_queued_for_deletion() || c.body->collision_layer == 0 || c.body->disabled ||
                (c.shape && (c.shapeLifetime.expired() || c.shape->disabled))) continue;
            syncColliderTransform(c);
            const bool touchesCurrent = segmentTouchesAABB(from, dir, c.aabbMin, c.aabbMax, bestT);
            const bool touchesRest = c.hasRestWorld && segmentTouchesAABB(from, dir, c.restAabbMin, c.restAabbMax, bestT);
            if (!touchesCurrent && !touchesRest) continue;
            if (accepts && !accepts(c.body, c.shape)) continue;
            auto testPose = [&](const Mat4& invW) {
                float t;
                Vec3 nLocal;
                if (!intersectLocalWithInverse(c, invW, from, dir, bestT, t, nLocal) || t >= bestT) return;
                bestT = t;
                best.hit = true;
                best.collider = c.body;
                best.position = {from.x + dir.x * t, from.y + dir.y * t, from.z + dir.z * t};
                best.normal = transformNormalWithInverse(invW, nLocal, dir);
            };
            if (touchesCurrent) testPose(c.invWorld);
            if (touchesRest) testPose(c.invRestWorld);
        }
        return best;
    }

    // Exposed for host parity testing (brute-force reference against BVH).
    Hit intersectRayBruteForce(const Vec3& from, const Vec3& to) const {
        Hit best;
        float bestT = 1.0f + 1e-6f;
        const Vec3 dir = {to.x - from.x, to.y - from.y, to.z - from.z};
        for (auto& c : colliders_) {
            if (c.lifetime.expired() || c.body->is_queued_for_deletion() || c.body->collision_layer == 0 || c.body->disabled || (c.shape && (c.shapeLifetime.expired() || c.shape->disabled))) continue;
            syncColliderTransform(c);
            auto testPoseBf = [&](const Mat4& invW, const Vec3& bmin, const Vec3& bmax) {
                if (!segmentTouchesAABB(from, dir, bmin, bmax, bestT)) return;
                const Vec3 lf = xformPoint(invW, from);
                const Vec3 ld = xformDir(invW, dir);
                float t = 0.0f;
                Vec3 nLocal{0, 0, 0};
                bool hit = false;
                switch (c.kind) {
                    case content::LayoutCollider::BOX:      hit = rayBox(lf, ld, c.half, t, nLocal); break;
                    case content::LayoutCollider::SPHERE:   hit = raySphere(lf, ld, c.radius, t, nLocal); break;
                    case content::LayoutCollider::CYLINDER: hit = rayCylinder(lf, ld, c.radius, c.height * 0.5f, t, nLocal); break;
                    case content::LayoutCollider::CONCAVE:  hit = rayTrianglesLinear(lf, ld, c.triangles, bestT, t, nLocal); break;
                    default: break;
                }
                if (!hit || t >= bestT) return;
                bestT = t;
                best.hit = true;
                best.collider = c.body;
                best.position = {from.x + dir.x * t, from.y + dir.y * t, from.z + dir.z * t};
                best.normal = transformNormalWithInverse(invW, nLocal, dir);
            };
            testPoseBf(c.invWorld, c.aabbMin, c.aabbMax);
            if (c.hasRestWorld) {
                testPoseBf(c.invRestWorld, c.restAabbMin, c.restAabbMax);
            }
        }
        return best;
    }

private:
    struct BvhNode {
        Vec3 bmin{0, 0, 0};
        Vec3 bmax{0, 0, 0};
        uint32_t leftOrFirst = 0; // child index (count == 0) or first tri offset (count > 0)
        uint32_t count = 0;
    };

    struct Collider {
        Node* body = nullptr;
        Node* shape = nullptr;
        std::weak_ptr<int> shapeLifetime;
        std::weak_ptr<int> lifetime;
        Mat4 bodyLocal = Mat4::identity();
        Mat4 world = Mat4::identity();
        Mat4 invWorld = Mat4::identity();
        int  kind = content::LayoutCollider::BOX;
        Vec3 half{0.5f, 0.5f, 0.5f};
        float radius = 0.5f;
        float height = 2.0f;
        std::vector<float> triangles;
        std::vector<BvhNode> bvhNodes;
        std::vector<uint32_t> bvhTriIndices;
        Vec3 localMin{0, 0, 0}, localMax{0, 0, 0};
        Vec3 aabbMin{0, 0, 0}, aabbMax{0, 0, 0};
        uint32_t cachedRenderVersion = 0;
        Vec3 cachedHoverOffset{0, 0, 0};
        bool hasRestWorld = false;
        Mat4 restWorld = Mat4::identity();
        Mat4 invRestWorld = Mat4::identity();
        Vec3 restAabbMin{0, 0, 0}, restAabbMax{0, 0, 0};
    };

    static void syncColliderTransform(Collider& c) {
        Node* target = c.shape ? c.shape : c.body;
        Node* owner = c.body ? c.body->parent : nullptr;
        const Vec3 hoverOff = owner ? owner->pickingHoverOffset : Vec3{0.0f, 0.0f, 0.0f};
        const uint32_t ver = target->getRenderVersion();
        const bool hoverChanged = (hoverOff.x != c.cachedHoverOffset.x ||
                                   hoverOff.y != c.cachedHoverOffset.y ||
                                   hoverOff.z != c.cachedHoverOffset.z);
        if (ver == c.cachedRenderVersion && !hoverChanged) return;
        c.cachedRenderVersion = ver;
        c.cachedHoverOffset = hoverOff;
        c.world = mat4_multiply(target->getGlobalTransform(), c.bodyLocal);
        c.invWorld = affineInverse(c.world);
        computeWorldAABB(c);
        if (std::fabs(hoverOff.x) > 1e-5f || std::fabs(hoverOff.y) > 1e-5f || std::fabs(hoverOff.z) > 1e-5f) {
            const Mat4 parentGlobal = (owner && owner->parent) ? owner->parent->getGlobalTransform() : Mat4::identity();
            const Vec3 worldDelta = xformDir(parentGlobal, hoverOff);
            c.restWorld = c.world;
            c.restWorld.m[12] -= worldDelta.x;
            c.restWorld.m[13] -= worldDelta.y;
            c.restWorld.m[14] -= worldDelta.z;
            c.invRestWorld = affineInverse(c.restWorld);
            c.restAabbMin = {c.aabbMin.x - worldDelta.x, c.aabbMin.y - worldDelta.y, c.aabbMin.z - worldDelta.z};
            c.restAabbMax = {c.aabbMax.x - worldDelta.x, c.aabbMax.y - worldDelta.y, c.aabbMax.z - worldDelta.z};
            c.hasRestWorld = true;
        } else {
            c.hasRestWorld = false;
        }
    }

    mutable std::vector<Collider> colliders_;
    mutable uint32_t prunedTopologyVersion_ = 0u;

    // Affine inverse (rotation*scale + translation — no projection row).
    static Mat4 affineInverse(const Mat4& m) {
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

    static Vec3 xformPoint(const Mat4& m, const Vec3& p) {
        Vec4 r = mat4_transformVec4(m, {p.x, p.y, p.z, 1.0f});
        return {r.x, r.y, r.z};
    }
    static Vec3 xformDir(const Mat4& m, const Vec3& v) {
        Vec4 r = mat4_transformVec4(m, {v.x, v.y, v.z, 0.0f});
        return {r.x, r.y, r.z};
    }

    static void computeLocalAABB(Collider& c) {
        if (c.kind == content::LayoutCollider::CONCAVE && !c.triangles.empty()) {
            c.localMin = c.localMax = {c.triangles[0], c.triangles[1], c.triangles[2]};
            for (std::size_t i = 3; i + 2 < c.triangles.size(); i += 3) {
                c.localMin.x = std::fmin(c.localMin.x, c.triangles[i]);     c.localMax.x = std::fmax(c.localMax.x, c.triangles[i]);
                c.localMin.y = std::fmin(c.localMin.y, c.triangles[i + 1]); c.localMax.y = std::fmax(c.localMax.y, c.triangles[i + 1]);
                c.localMin.z = std::fmin(c.localMin.z, c.triangles[i + 2]); c.localMax.z = std::fmax(c.localMax.z, c.triangles[i + 2]);
            }
        } else if (c.kind == content::LayoutCollider::SPHERE) {
            c.localMin = {-c.radius, -c.radius, -c.radius};
            c.localMax = { c.radius,  c.radius,  c.radius};
        } else if (c.kind == content::LayoutCollider::CYLINDER) {
            const float halfH = c.height * 0.5f;
            c.localMin = {-c.radius, -halfH, -c.radius};
            c.localMax = { c.radius,  halfH,  c.radius};
        } else {
            c.localMin = {-c.half.x, -c.half.y, -c.half.z};
            c.localMax = { c.half.x,  c.half.y,  c.half.z};
        }
    }

    static void computeWorldAABB(Collider& c) {
        const float* const m = c.world.m;
        const Vec3 lmin = c.localMin, lmax = c.localMax;
        float x0 = m[12], x1 = m[12], y0 = m[13], y1 = m[13], z0 = m[14], z1 = m[14];
        auto accum = [](float a, float b, float& lo, float& hi) {
            if (a < b) { lo += a; hi += b; } else { lo += b; hi += a; }
        };
        accum(m[0] * lmin.x, m[0] * lmax.x, x0, x1);
        accum(m[4] * lmin.y, m[4] * lmax.y, x0, x1);
        accum(m[8] * lmin.z, m[8] * lmax.z, x0, x1);
        accum(m[1] * lmin.x, m[1] * lmax.x, y0, y1);
        accum(m[5] * lmin.y, m[5] * lmax.y, y0, y1);
        accum(m[9] * lmin.z, m[9] * lmax.z, y0, y1);
        accum(m[2] * lmin.x, m[2] * lmax.x, z0, z1);
        accum(m[6] * lmin.y, m[6] * lmax.y, z0, z1);
        accum(m[10] * lmin.z, m[10] * lmax.z, z0, z1);
        c.aabbMin = {x0, y0, z0};
        c.aabbMax = {x1, y1, z1};
    }

    static void buildTriangleBvh(Collider& c) {
        const uint32_t triCount = static_cast<uint32_t>(c.triangles.size() / 9u);
        if (triCount == 0) return;
        struct TriInfo { Vec3 bmin, bmax, centroid; };
        std::vector<TriInfo> info(triCount);
        c.bvhTriIndices.resize(triCount);
        const float* t = c.triangles.data();
        for (uint32_t i = 0; i < triCount; ++i) {
            c.bvhTriIndices[i] = i;
            const float* v = t + static_cast<std::size_t>(i) * 9u;
            Vec3 mn = {std::fmin(v[0], std::fmin(v[3], v[6])),
                       std::fmin(v[1], std::fmin(v[4], v[7])),
                       std::fmin(v[2], std::fmin(v[5], v[8]))};
            Vec3 mx = {std::fmax(v[0], std::fmax(v[3], v[6])),
                       std::fmax(v[1], std::fmax(v[4], v[7])),
                       std::fmax(v[2], std::fmax(v[5], v[8]))};
            info[i] = {mn, mx, {(mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f, (mn.z + mx.z) * 0.5f}};
        }
        c.bvhNodes.clear();
        c.bvhNodes.reserve(triCount * 2u);
        c.bvhNodes.push_back(BvhNode{});

        struct BuildTask { uint32_t nodeIdx; uint32_t start; uint32_t count; uint32_t depth; };
        std::vector<BuildTask> stack;
        stack.reserve(64);
        stack.push_back({0u, 0u, triCount, 0u});

        while (!stack.empty()) {
            const BuildTask task = stack.back();
            stack.pop_back();
            Vec3 bmin = info[c.bvhTriIndices[task.start]].bmin;
            Vec3 bmax = info[c.bvhTriIndices[task.start]].bmax;
            Vec3 cmin = info[c.bvhTriIndices[task.start]].centroid;
            Vec3 cmax = cmin;
            for (uint32_t k = 1; k < task.count; ++k) {
                const TriInfo& ti = info[c.bvhTriIndices[task.start + k]];
                bmin.x = std::fmin(bmin.x, ti.bmin.x); bmin.y = std::fmin(bmin.y, ti.bmin.y); bmin.z = std::fmin(bmin.z, ti.bmin.z);
                bmax.x = std::fmax(bmax.x, ti.bmax.x); bmax.y = std::fmax(bmax.y, ti.bmax.y); bmax.z = std::fmax(bmax.z, ti.bmax.z);
                cmin.x = std::fmin(cmin.x, ti.centroid.x); cmin.y = std::fmin(cmin.y, ti.centroid.y); cmin.z = std::fmin(cmin.z, ti.centroid.z);
                cmax.x = std::fmax(cmax.x, ti.centroid.x); cmax.y = std::fmax(cmax.y, ti.centroid.y); cmax.z = std::fmax(cmax.z, ti.centroid.z);
            }
            c.bvhNodes[task.nodeIdx].bmin = bmin;
            c.bvhNodes[task.nodeIdx].bmax = bmax;

            if (task.count <= 8u || task.depth >= 24u) {
                c.bvhNodes[task.nodeIdx].leftOrFirst = task.start;
                c.bvhNodes[task.nodeIdx].count = task.count;
                continue;
            }
            const float ex = cmax.x - cmin.x;
            const float ey = cmax.y - cmin.y;
            const float ez = cmax.z - cmin.z;
            int axis = 0;
            float maxExt = ex;
            if (ey > maxExt) { axis = 1; maxExt = ey; }
            if (ez > maxExt) { axis = 2; maxExt = ez; }
            if (maxExt < 1e-6f) {
                c.bvhNodes[task.nodeIdx].leftOrFirst = task.start;
                c.bvhNodes[task.nodeIdx].count = task.count;
                continue;
            }

            const uint32_t mid = task.count / 2u;
            auto beginIt = c.bvhTriIndices.begin() + task.start;
            std::nth_element(beginIt, beginIt + mid, beginIt + task.count,
                [&](uint32_t a, uint32_t b) {
                    const Vec3& ca = info[a].centroid;
                    const Vec3& cb = info[b].centroid;
                    return (axis == 0) ? (ca.x < cb.x) : ((axis == 1) ? (ca.y < cb.y) : (ca.z < cb.z));
                });

            const uint32_t leftIdx = static_cast<uint32_t>(c.bvhNodes.size());
            c.bvhNodes.push_back(BvhNode{});
            c.bvhNodes.push_back(BvhNode{});
            c.bvhNodes[task.nodeIdx].leftOrFirst = leftIdx;
            c.bvhNodes[task.nodeIdx].count = 0u;
            stack.push_back({leftIdx + 1u, task.start + mid, task.count - mid, task.depth + 1u});
            stack.push_back({leftIdx, task.start, mid, task.depth + 1u});
        }
    }

    static bool segmentTouchesAABB(const Vec3& from, const Vec3& dir,
                                   const Vec3& bmin, const Vec3& bmax,
                                   float maxT = 1.0f, float* outT0 = nullptr) {
        float t0 = 0.0f, t1 = maxT;
        const float f[3] = {from.x, from.y, from.z};
        const float d[3] = {dir.x, dir.y, dir.z};
        const float mn[3] = {bmin.x, bmin.y, bmin.z};
        const float mx[3] = {bmax.x, bmax.y, bmax.z};
        for (int a = 0; a < 3; ++a) {
            if (std::fabs(d[a]) < 1e-12f) {
                if (f[a] < mn[a] || f[a] > mx[a]) return false;
                continue;
            }
            const float invD = 1.0f / d[a];
            float ta = (mn[a] - f[a]) * invD;
            float tb = (mx[a] - f[a]) * invD;
            if (ta > tb) { const float tmp = ta; ta = tb; tb = tmp; }
            if (ta > t0) t0 = ta;
            if (tb < t1) t1 = tb;
            if (t0 > t1) return false;
        }
        if (outT0) *outT0 = t0;
        return true;
    }

    // Intersect in the collider's LOCAL space; returns t along the world segment
    // (identical parametrization — affine maps preserve it) + local normal.
    bool intersectLocalWithInverse(const Collider& c, const Mat4& invW, const Vec3& from, const Vec3& dir,
                                   float maxT, float& tOut, Vec3& nLocal) const {
        const Vec3 lf = xformPoint(invW, from);
        const Vec3 ld = xformDir(invW, dir);
        switch (c.kind) {
            case content::LayoutCollider::BOX:      return rayBox(lf, ld, c.half, tOut, nLocal);
            case content::LayoutCollider::SPHERE:   return raySphere(lf, ld, c.radius, tOut, nLocal);
            case content::LayoutCollider::CYLINDER: return rayCylinder(lf, ld, c.radius, c.height * 0.5f, tOut, nLocal);
            case content::LayoutCollider::CONCAVE:
                if (!c.bvhNodes.empty()) return rayTrianglesBvh(lf, ld, c, maxT, tOut, nLocal);
                return rayTrianglesLinear(lf, ld, c.triangles, maxT, tOut, nLocal);
            default: return false;   // capsule: none in the scene
        }
    }

    static bool rayBox(const Vec3& o, const Vec3& d, const Vec3& h, float& tOut, Vec3& n) {
        float t0 = 0.0f, t1 = 1.0f;
        int axis0 = -1;
        float sign0 = 0.0f;
        const float oo[3] = {o.x, o.y, o.z};
        const float dd[3] = {d.x, d.y, d.z};
        const float hh[3] = {h.x, h.y, h.z};
        for (int a = 0; a < 3; ++a) {
            if (std::fabs(dd[a]) < 1e-12f) {
                if (oo[a] < -hh[a] || oo[a] > hh[a]) return false;
                continue;
            }
            float ta = (-hh[a] - oo[a]) / dd[a];
            float tb = ( hh[a] - oo[a]) / dd[a];
            float s = -1.0f;
            if (ta > tb) { const float tmp = ta; ta = tb; tb = tmp; s = 1.0f; }
            if (ta > t0) { t0 = ta; axis0 = a; sign0 = s; }
            if (tb < t1) t1 = tb;
            if (t0 > t1) return false;
        }
        if (axis0 < 0) return false;   // origin inside the box: no entry face
        tOut = t0;
        n = {0, 0, 0};
        if (axis0 == 0) n.x = sign0;
        else if (axis0 == 1) n.y = sign0;
        else n.z = sign0;
        return true;
    }

    static bool raySphere(const Vec3& o, const Vec3& d, float r, float& tOut, Vec3& n) {
        const float A = vec3_dot(d, d);
        if (A < 1e-20f) return false;
        const float B = 2.0f * vec3_dot(o, d);
        const float C = vec3_dot(o, o) - r * r;
        const float disc = B * B - 4.0f * A * C;
        if (disc < 0.0f) return false;
        const float t = (-B - std::sqrt(disc)) / (2.0f * A);
        if (t < 0.0f || t > 1.0f) return false;
        tOut = t;
        n = {o.x + d.x * t, o.y + d.y * t, o.z + d.z * t};
        return true;
    }

    static bool rayCylinder(const Vec3& o, const Vec3& d, float r, float halfH, float& tOut, Vec3& n) {
        if (r <= 0.0f || halfH <= 0.0f) return false;
        float tY0 = -1e30f, tY1 = 1e30f;
        float signY = 0.0f;
        if (std::fabs(d.y) < 1e-12f) {
            if (o.y < -halfH || o.y > halfH) return false;
        } else {
            float ta = (-halfH - o.y) / d.y;
            float tb = ( halfH - o.y) / d.y;
            signY = -1.0f;
            if (ta > tb) { const float tmp = ta; ta = tb; tb = tmp; signY = 1.0f; }
            tY0 = ta;
            tY1 = tb;
        }
        float tC0 = -1e30f, tC1 = 1e30f;
        const float a = d.x * d.x + d.z * d.z;
        const float c = o.x * o.x + o.z * o.z - r * r;
        if (a < 1e-12f) {
            if (c > 0.0f) return false;
        } else {
            const float b = 2.0f * (o.x * d.x + o.z * d.z);
            const float disc = b * b - 4.0f * a * c;
            if (disc < 0.0f) return false;
            const float sqrtD = std::sqrt(disc);
            tC0 = (-b - sqrtD) / (2.0f * a);
            tC1 = (-b + sqrtD) / (2.0f * a);
        }
        const float tEnter = std::fmax(tY0, tC0);
        const float tExit  = std::fmin(tY1, tC1);
        if (tEnter > tExit || tEnter < 0.0f || tEnter > 1.0f) return false;
        tOut = tEnter;
        if (tY0 >= tC0) {
            n = {0.0f, signY, 0.0f};
        } else {
            n = {o.x + d.x * tEnter, 0.0f, o.z + d.z * tEnter};
        }
        return true;
    }

    static void testOneTriangle(const Vec3& o, const Vec3& d, const float* v,
                                float& best, Vec3& bestN, bool& any) {
        const Vec3 v0 = {v[0], v[1], v[2]};
        const Vec3 e1 = {v[3] - v0.x, v[4] - v0.y, v[5] - v0.z};
        const Vec3 e2 = {v[6] - v0.x, v[7] - v0.y, v[8] - v0.z};
        const Vec3 p = vec3_cross(d, e2);
        const float det = vec3_dot(e1, p);
        if (std::fabs(det) < 1e-12f) return;   // parallel (double-sided test)
        const float inv = 1.0f / det;
        const Vec3 s = {o.x - v0.x, o.y - v0.y, o.z - v0.z};
        const float u = vec3_dot(s, p) * inv;
        if (u < 0.0f || u > 1.0f) return;
        const Vec3 q = vec3_cross(s, e1);
        const float vv = vec3_dot(d, q) * inv;
        if (vv < 0.0f || u + vv > 1.0f) return;
        const float t = vec3_dot(e2, q) * inv;
        if (t < 0.0f || t > 1.0f || t >= best) return;
        best = t;
        bestN = vec3_cross(e1, e2);
        any = true;
    }

    static bool rayTrianglesLinear(const Vec3& o, const Vec3& d,
                                   const std::vector<float>& tris, float maxT,
                                   float& tOut, Vec3& n) {
        bool any = false;
        float best = std::fmin(2.0f, maxT);
        Vec3 bestN{0, 0, 0};
        const float* data = tris.data();
        for (std::size_t i = 0; i + 8 < tris.size(); i += 9) {
            testOneTriangle(o, d, data + i, best, bestN, any);
        }
        if (!any) return false;
        tOut = best;
        n = bestN;
        return true;
    }

    static bool rayTrianglesBvh(const Vec3& o, const Vec3& d, const Collider& c,
                                float maxT, float& tOut, Vec3& n) {
        bool any = false;
        float best = std::fmin(2.0f, maxT);
        Vec3 bestN{0, 0, 0};
        const float* tris = c.triangles.data();
        const BvhNode* nodes = c.bvhNodes.data();
        const uint32_t* indices = c.bvhTriIndices.data();

        float rootT = 0.0f;
        if (!segmentTouchesAABB(o, d, nodes[0].bmin, nodes[0].bmax, best, &rootT)) {
            return false;
        }
        uint32_t stack[64];
        int sp = 0;
        stack[sp++] = 0u;

        while (sp > 0) {
            const BvhNode& node = nodes[stack[--sp]];
            if (node.count > 0u) {
                const uint32_t end = node.leftOrFirst + node.count;
                for (uint32_t k = node.leftOrFirst; k < end; ++k) {
                    testOneTriangle(o, d, tris + static_cast<std::size_t>(indices[k]) * 9u, best, bestN, any);
                }
            } else {
                const uint32_t li = node.leftOrFirst;
                const uint32_t ri = li + 1u;
                float lt = 0.0f, rt = 0.0f;
                const bool hitL = segmentTouchesAABB(o, d, nodes[li].bmin, nodes[li].bmax, best, &lt);
                const bool hitR = segmentTouchesAABB(o, d, nodes[ri].bmin, nodes[ri].bmax, best, &rt);
                if (hitL && hitR) {
                    // Push farther child first so nearer child is popped first and tightens `best`.
                    if (lt <= rt) {
                        stack[sp++] = ri;
                        stack[sp++] = li;
                    } else {
                        stack[sp++] = li;
                        stack[sp++] = ri;
                    }
                } else if (hitL) {
                    stack[sp++] = li;
                } else if (hitR) {
                    stack[sp++] = ri;
                }
            }
        }
        if (!any) return false;
        tOut = best;
        n = bestN;
        return true;
    }

    // Local normal -> world (inverse-transpose = transpose(invWorld) 3x3), flipped
    // to face the incoming ray, normalized.
    static Vec3 transformNormalWithInverse(const Mat4& invW, const Vec3& nLocal, const Vec3& rayDir) {
        // transpose(invW) applied to nLocal: rows of invW basis.
        Vec3 n = {
            invW.m[0] * nLocal.x + invW.m[1] * nLocal.y + invW.m[2]  * nLocal.z,
            invW.m[4] * nLocal.x + invW.m[5] * nLocal.y + invW.m[6]  * nLocal.z,
            invW.m[8] * nLocal.x + invW.m[9] * nLocal.y + invW.m[10] * nLocal.z,
        };
        const float len = std::sqrt(vec3_dot(n, n));
        if (len > 1e-12f) { n.x /= len; n.y /= len; n.z /= len; }
        if (vec3_dot(n, rayDir) > 0.0f) { n.x = -n.x; n.y = -n.y; n.z = -n.z; }
        return n;
    }
};
