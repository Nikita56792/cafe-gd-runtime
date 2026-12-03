#include "node.h"
#include "core/localization.h"

#include <atomic>
#include <cstring>

// Convert quaternion to rotation matrix
Mat4 mat4_rotateQuat(const Quat& q) {
    Mat4 res = Mat4::identity();
    float xx = q.x * q.x;
    float yy = q.y * q.y;
    float zz = q.z * q.z;
    float xy = q.x * q.y;
    float xz = q.x * q.z;
    float yz = q.y * q.z;
    float wx = q.w * q.x;
    float wy = q.w * q.y;
    float wz = q.w * q.z;

    res.m[0] = 1.0f - 2.0f * (yy + zz);
    res.m[1] = 2.0f * (xy + wz);
    res.m[2] = 2.0f * (xz - wy);

    res.m[4] = 2.0f * (xy - wz);
    res.m[5] = 1.0f - 2.0f * (xx + zz);
    res.m[6] = 2.0f * (yz + wx);

    res.m[8] = 2.0f * (xz + wy);
    res.m[9] = 2.0f * (yz - wx);
    res.m[10] = 1.0f - 2.0f * (xx + yy);

    return res;
}

namespace {

Vec3 mat4BasisColumn(const Mat4& m, int column) {
    return {
        m.m[column * 4 + 0],
        m.m[column * 4 + 1],
        m.m[column * 4 + 2],
    };
}

void setMat4BasisColumn(Mat4& m, int column, const Vec3& v) {
    m.m[column * 4 + 0] = v.x;
    m.m[column * 4 + 1] = v.y;
    m.m[column * 4 + 2] = v.z;
}

Quat quatFromBasisColumns(const Vec3& x, const Vec3& y, const Vec3& z) {
    // Convert column-major basis to row-major matrix elements.
    const float m00 = x.x; const float m01 = y.x; const float m02 = z.x;
    const float m10 = x.y; const float m11 = y.y; const float m12 = z.y;
    const float m20 = x.z; const float m21 = y.z; const float m22 = z.z;

    const float trace = m00 + m11 + m22;
    Quat q = {0.0f, 0.0f, 0.0f, 1.0f};
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (m21 - m12) / s;
        q.y = (m02 - m20) / s;
        q.z = (m10 - m01) / s;
        return q;
    }

    if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (m21 - m12) / s;
        q.x = 0.25f * s;
        q.y = (m01 + m10) / s;
        q.z = (m02 + m20) / s;
        return q;
    }

    if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (m02 - m20) / s;
        q.x = (m01 + m10) / s;
        q.y = 0.25f * s;
        q.z = (m12 + m21) / s;
        return q;
    }

    const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
    q.w = (m10 - m01) / s;
    q.x = (m02 + m20) / s;
    q.y = (m12 + m21) / s;
    q.z = 0.25f * s;
    return q;
}

Quat quatNormalize(const Quat& q) {
    const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (len <= 0.000001f) {
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    const float inv = 1.0f / len;
    return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}

void decomposeOverrideMatrix(const Mat4& m, Vec3& pos, Quat& rot, Vec3& scl) {
    pos = {m.m[12], m.m[13], m.m[14]};
    Vec3 x = mat4BasisColumn(m, 0);
    Vec3 y = mat4BasisColumn(m, 1);
    Vec3 z = mat4BasisColumn(m, 2);

    scl = {x.length(), y.length(), z.length()};
    if (scl.x > 0.000001f) {
        x = x * (1.0f / scl.x);
    } else {
        x = {1.0f, 0.0f, 0.0f};
        scl.x = 0.0f;
    }
    if (scl.y > 0.000001f) {
        y = y * (1.0f / scl.y);
    } else {
        y = {0.0f, 1.0f, 0.0f};
        scl.y = 0.0f;
    }
    if (scl.z > 0.000001f) {
        z = z * (1.0f / scl.z);
    } else {
        z = {0.0f, 0.0f, 1.0f};
        scl.z = 0.0f;
    }

    rot = quatNormalize(quatFromBasisColumns(x, y, z));
}

void composeOverrideMatrix(Mat4& m, const Vec3& pos, const Quat& rot, const Vec3& scl) {
    Mat4 r = mat4_rotateQuat(quatNormalize(rot));
    Vec3 x = {r.m[0], r.m[1], r.m[2]};
    Vec3 y = {r.m[4], r.m[5], r.m[6]};
    Vec3 z = {r.m[8], r.m[9], r.m[10]};

    x = x * scl.x;
    y = y * scl.y;
    z = z * scl.z;

    setMat4BasisColumn(m, 0, x);
    setMat4BasisColumn(m, 1, y);
    setMat4BasisColumn(m, 2, z);
    m.m[12] = pos.x;
    m.m[13] = pos.y;
    m.m[14] = pos.z;
    m.m[15] = 1.0f;
}

} // namespace

namespace {

std::atomic<uint32_t> g_renderGeneration{1};
std::atomic<uint32_t> g_staticBatchMutationGeneration{1};
std::atomic<uint32_t> g_treeTopologyVersion{1};
std::atomic<uint32_t> g_propertyTrackVersion{1};
std::atomic<uint32_t> g_queuedDeletionCount{0};
bool g_propertyLookupTracking = false;
std::string g_staticBatchMutationSource;
uint32_t g_batchedDirtyDepth = 0;
uint32_t g_batchedDirtyGen = 0;
bool g_batchedStaticChanged = false;

uint32_t nextRenderGeneration() {
    return g_renderGeneration.fetch_add(1, std::memory_order_relaxed) + 1;
}

static_assert(offsetof(Node::PropertySnapshot, transparency) + sizeof(float) - offsetof(Node::PropertySnapshot, position) == 18u * sizeof(float),
              "PropertySnapshot hot sync block must be 18 contiguous floats");

} // namespace

namespace {
template<class T> bool propertyEqual(const T& a, const T& b) { return std::memcmp(&a, &b, sizeof(T)) == 0; }
Vec3 eulerDegrees(const Quat& q) {
    // Compute only the 5 rotation-matrix entries used by YXZ Euler extraction
    // (m[1], m[5], m[8], m[9], m[10]) — bit-for-bit identical to mat4_rotateQuat(q).
    const float xx = q.x * q.x;
    const float yy = q.y * q.y;
    const float zz = q.z * q.z;
    const float xy = q.x * q.y;
    const float xz = q.x * q.z;
    const float yz = q.y * q.z;
    const float wx = q.w * q.x;
    const float wy = q.w * q.y;
    const float wz = q.w * q.z;
    const float m1  = 2.0f * (xy + wz);
    const float m5  = 1.0f - 2.0f * (xx + zz);
    const float m8  = 2.0f * (xz + wy);
    const float m9  = 2.0f * (yz - wx);
    const float m10 = 1.0f - 2.0f * (xx + yy);
    constexpr float degrees = 57.29577951308232f;
    return {std::asin(std::clamp(-m9, -1.0f, 1.0f))*degrees,
            std::atan2(m8, m10)*degrees, std::atan2(m1, m5)*degrees};
}
Quat rotationFromDegrees(const Vec3& e) {
    constexpr float half = 0.008726646259971648f;
    const float x=e.x*half,y=e.y*half,z=e.z*half;
    const float cx=std::cos(x),sx=std::sin(x),cy=std::cos(y),sy=std::sin(y),cz=std::cos(z),sz=std::sin(z);
    return {cy*sx*cz+sy*cx*sz, sy*cx*cz-cy*sx*sz, cy*cx*sz-sy*sx*cz, cy*cx*cz+sy*sx*sz};
}
}
void Node::synchronizePropertiesSlow() {
    const bool eulerChanged = !propertyEqual(rotation_degrees, propertySnapshot_.euler);
    const bool rotationChanged = !propertyEqual(rotation, propertySnapshot_.rotation);
    if (eulerChanged) rotation = rotationFromDegrees(rotation_degrees);
    else if (rotationChanged && !isBoneNode) rotation_degrees = eulerDegrees(rotation);
    const bool scaleChanged = !propertyEqual(scale, propertySnapshot_.scale);
    const bool basisChanged=eulerChanged || rotationChanged || scaleChanged;
    const bool transformChanged = basisChanged || !propertyEqual(position,propertySnapshot_.position);
    const bool renderChanged = transformChanged || visible != propertySnapshot_.visible ||
        !propertyEqual(modulateColor,propertySnapshot_.modulate) || transparency != propertySnapshot_.transparency;
    if (!renderChanged) return;
    if (scaleChanged && ui.enabled && ui.typeName != "Label3D") {
        ui.scale2D = {scale.x, scale.y};
    }
    if (transformChanged && hasLocalMatrixOverride) {
        if (basisChanged) composeOverrideMatrix(localMatrixOverride,position,rotation,scale);
        else {
            // Godot transform.origin changes translation only. Rebuilding the
            // basis here loses authored reflections/shear (e.g. keyboard keys).
            localMatrixOverride.m[12]=position.x; localMatrixOverride.m[13]=position.y; localMatrixOverride.m[14]=position.z;
        }
    }
    propertySnapshot_ = {position,rotation,scale,rotation_degrees,modulateColor,transparency,visible};
    markRenderDirty(transformChanged,true);
}
void Node::synchronizeTreeProperties() {
    synchronizeProperties();
    for (auto& child : children) child->synchronizeTreeProperties();
}

void Node::setViewTransform(const Mat4& pose) {
    if (hasViewTransform_ && std::memcmp(viewTransform_.m, pose.m, sizeof(pose.m)) == 0) return;
    viewTransform_=pose;hasViewTransform_=true;markRenderDirty(true,false);
}
void Node::clearViewTransform() {
    if(!hasViewTransform_)return;
    hasViewTransform_=false;markRenderDirty(true,false);
}
void Node::setViewVisible(bool v) {
    hasViewVisible_ = true;
    viewVisibleValue_ = v;
}
void Node::clearViewVisible() {
    hasViewVisible_ = false;
    viewVisibleValue_ = true;
}
Mat4 Node::getLocalTransform() const {
    const_cast<Node*>(this)->synchronizeProperties();
    if(hasViewTransform_)return viewTransform_;
    if (hasLocalMatrixOverride) {
        return localMatrixOverride;
    }

    Mat4 t = mat4_translate(position);
    Mat4 r = mat4_rotateQuat(rotation);
    Mat4 s = mat4_scale(scale);
    
    // T * R * S
    return mat4_multiply(t, mat4_multiply(r, s));
}

Mat4 Node::getGlobalTransform() const {
    const_cast<Node*>(this)->synchronizeProperties();
    const Mat4 parentTransform = parent ? parent->getGlobalTransform() : Mat4::identity();
    if (globalDirty_) {
        cachedGlobalTransform_ = mat4_multiply(parentTransform,getLocalTransform());
        globalDirty_ = false;
    }
    return cachedGlobalTransform_;
}

const Mat4& Node::getGlobalTransformCached() const {
    if (!globalDirty_) return cachedGlobalTransform_;
    static const Mat4 kIdentity = Mat4::identity();
    const Mat4& parentTransform = parent ? parent->getGlobalTransformCached() : kIdentity;
    if(hasViewTransform_) {
        cachedGlobalTransform_=mat4_multiply(parentTransform,viewTransform_);
    } else if (hasLocalMatrixOverride) {
        cachedGlobalTransform_ = mat4_multiply(parentTransform, localMatrixOverride);
    } else {
        Mat4 r = mat4_rotateQuat(rotation);
        r.m[0] *= scale.x; r.m[1] *= scale.x; r.m[2] *= scale.x;
        r.m[4] *= scale.y; r.m[5] *= scale.y; r.m[6] *= scale.y;
        r.m[8] *= scale.z; r.m[9] *= scale.z; r.m[10] *= scale.z;
        r.m[12] = position.x; r.m[13] = position.y; r.m[14] = position.z;
        cachedGlobalTransform_ = mat4_multiply(parentTransform, r);
    }
    globalDirty_ = false;
    return cachedGlobalTransform_;
}

void Node::beginBatchedDirty() {
    if (g_batchedDirtyDepth++ == 0) {
        g_batchedDirtyGen = nextRenderGeneration();
        g_batchedStaticChanged = false;
    }
}

void Node::endBatchedDirty() {
    if (g_batchedDirtyDepth == 0) return;
    if (--g_batchedDirtyDepth == 0) {
        if (g_batchedStaticChanged) {
            g_staticBatchMutationGeneration.fetch_add(1, std::memory_order_relaxed);
            g_batchedStaticChanged = false;
        }
        g_batchedDirtyGen = 0;
    }
}

void Node::markRenderDirtyRecursive(Node* node,
                                    uint32_t generation,
                                    bool transformDirty,
                                    bool runtimeMutation,
                                    bool& staticBatchMembershipChanged) {
    if (!node) {
        return;
    }

    // Batched-dirty subtree pruning: when a parent already dirtied this subtree
    // under the exact same generation (e.g. skeleton bone chains animated in one
    // AutoplayRuntime::process() pass), avoid O(depth * bones) redundant walks.
    if (node->renderVersion_ == generation &&
        (!transformDirty || (node->globalDirty_ && node->transformVersion_ == generation)) &&
        (!runtimeMutation || !node->staticBaselineCaptured_ || node->runtimeMutated_)) {
        return;
    }

    node->renderVersion_ = generation;
    if (transformDirty) {
        node->transformVersion_ = generation;
        node->globalDirty_ = true;
    }

    if (runtimeMutation && node->staticBaselineCaptured_ && !node->runtimeMutated_) {
        node->runtimeMutated_ = true;
        staticBatchMembershipChanged |= node->inStaticRenderBatch;
        if (node->inStaticRenderBatch) g_staticBatchMutationSource=(node->parent ? node->parent->name+"/" : "")+node->name;
    }

    for (auto& child : node->children) {
        markRenderDirtyRecursive(child.get(),
                                 generation,
                                 transformDirty,
                                 runtimeMutation,
                                 staticBatchMembershipChanged);
    }
}

void Node::markRenderDirty(bool transformDirty, bool runtimeMutation) {
    if (transformDirty) {
        ++localTransformVersion_;
    }
    if (g_batchedDirtyDepth > 0 && g_batchedDirtyGen != 0) {
        markRenderDirtyRecursive(this,
                                 g_batchedDirtyGen,
                                 transformDirty,
                                 runtimeMutation,
                                 g_batchedStaticChanged);
        return;
    }
    bool staticBatchMembershipChanged = false;
    const uint32_t generation = nextRenderGeneration();
    markRenderDirtyRecursive(this,
                             generation,
                             transformDirty,
                             runtimeMutation,
                             staticBatchMembershipChanged);
    if (staticBatchMembershipChanged) {
        g_staticBatchMutationGeneration.fetch_add(1, std::memory_order_relaxed);
    }
}

void Node::setLocalTransformMatrix(const Mat4& transform) {
    // Only retain the raw 4x4 override matrix for reflected, sheared, or
    // degenerate transforms (e.g. mirrored keyboard keys). Standard positive-scale
    // orthogonal TRS transforms (including all skeleton bones) use the fast TRS path,
    // avoiding per-frame decompose+recompose overhead during skeletal animation.
    const Vec3 cx = mat4BasisColumn(transform, 0);
    const Vec3 cy = mat4BasisColumn(transform, 1);
    const Vec3 cz = mat4BasisColumn(transform, 2);
    const float lx = cx.length(), ly = cy.length(), lz = cz.length();
    const float det = cx.x * (cy.y * cz.z - cy.z * cz.y)
                    - cy.x * (cx.y * cz.z - cx.z * cz.y)
                    + cz.x * (cx.y * cy.z - cx.z * cy.y);
    bool orthogonalPositive = (det > 0.0f && lx > 1e-6f && ly > 1e-6f && lz > 1e-6f);
    if (orthogonalPositive) {
        const float dXY = std::fabs((cx.x*cy.x + cx.y*cy.y + cx.z*cy.z) / (lx * ly));
        const float dXZ = std::fabs((cx.x*cz.x + cx.y*cz.y + cx.z*cz.z) / (lx * lz));
        const float dYZ = std::fabs((cy.x*cz.x + cy.y*cz.y + cy.z*cz.z) / (ly * lz));
        orthogonalPositive = (dXY < 1e-4f && dXZ < 1e-4f && dYZ < 1e-4f);
    }
    localMatrixOverride = transform;
    hasLocalMatrixOverride = !orthogonalPositive;
    decomposeOverrideMatrix(transform, position, rotation, scale);
    rotation_degrees = isBoneNode ? Vec3{0.0f, 0.0f, 0.0f} : eulerDegrees(rotation);
    propertySnapshot_ = {position,rotation,scale,rotation_degrees,modulateColor,transparency,visible};
    markRenderDirty(true, true);
}

void Node::clearLocalTransformMatrix() {
    hasLocalMatrixOverride = false;
    markRenderDirty(true, true);
}

Vec3 Node::getLocalPosition() const {
    const_cast<Node*>(this)->synchronizeProperties();
    if (hasLocalMatrixOverride) {
        return {localMatrixOverride.m[12], localMatrixOverride.m[13], localMatrixOverride.m[14]};
    }
    return position;
}

void Node::setLocalPosition(const Vec3& p) {
    if (position.x == p.x && position.y == p.y && position.z == p.z &&
        propertyEqual(propertySnapshot_.position, p)) {
        return;
    }
    position = p;
    propertySnapshot_.position = p;
    if (hasLocalMatrixOverride) {
        localMatrixOverride.m[12]=p.x;
        localMatrixOverride.m[13]=p.y;
        localMatrixOverride.m[14]=p.z;
        markRenderDirty(true, true);
        return;
    }
    markRenderDirty(true, true);
}

Quat Node::getLocalRotationQuaternion() const {
    const_cast<Node*>(this)->synchronizeProperties();
    if (hasLocalMatrixOverride) {
        Vec3 pos;
        Quat rot;
        Vec3 scl;
        decomposeOverrideMatrix(localMatrixOverride, pos, rot, scl);
        return rot;
    }
    return rotation;
}

void Node::setLocalRotationQuaternion(const Quat& q) {
    if (std::fabs(rotation.x - q.x) < 1e-6f && std::fabs(rotation.y - q.y) < 1e-6f &&
        std::fabs(rotation.z - q.z) < 1e-6f && std::fabs(rotation.w - q.w) < 1e-6f &&
        propertyEqual(propertySnapshot_.rotation, rotation)) {
        return;
    }
    rotation = q;
    if (!isBoneNode) {
        rotation_degrees = eulerDegrees(q);
        propertySnapshot_.euler = rotation_degrees;
    }
    propertySnapshot_.rotation = q;
    if (hasLocalMatrixOverride) {
        Vec3 pos;
        Quat rot;
        Vec3 scl;
        decomposeOverrideMatrix(localMatrixOverride, pos, rot, scl);
        rot = q;
        composeOverrideMatrix(localMatrixOverride, pos, rot, scl);
        markRenderDirty(true, true);
        return;
    }
    markRenderDirty(true, true);
}

Vec3 Node::getLocalScale() const {
    const_cast<Node*>(this)->synchronizeProperties();
    if (hasLocalMatrixOverride) {
        Vec3 pos;
        Quat rot;
        Vec3 scl;
        decomposeOverrideMatrix(localMatrixOverride, pos, rot, scl);
        return scl;
    }
    return scale;
}

void Node::setLocalScale(const Vec3& s) {
    if (scale.x == s.x && scale.y == s.y && scale.z == s.z &&
        propertyEqual(propertySnapshot_.scale, s)) {
        return;
    }
    scale = s; propertySnapshot_.scale = s;
    if (hasLocalMatrixOverride) {
        Vec3 pos;
        Quat rot;
        Vec3 scl;
        decomposeOverrideMatrix(localMatrixOverride, pos, rot, scl);
        scl = s;
        composeOverrideMatrix(localMatrixOverride, pos, rot, scl);
        markRenderDirty(true, true);
        return;
    }
    markRenderDirty(true, true);
}

void Node::setVisible(bool v) {
    if (visible == v && propertySnapshot_.visible == v) {
        return;
    }
    visible = v;
    propertySnapshot_.visible = v;
    markRenderDirty(false, true);
}

void Node::setModulateColor(const Vec4& c) {
    if (modulateColor.x == c.x &&
        modulateColor.y == c.y &&
        modulateColor.z == c.z &&
        modulateColor.w == c.w &&
        propertyEqual(propertySnapshot_.modulate, c)) {
        return;
    }
    modulateColor = c;
    propertySnapshot_.modulate = c;
    markRenderDirty(false, true);
}

void Node::setModulateAlpha(float a) {
    if (modulateColor.w == a) {
        return;
    }
    modulateColor.w = a;
    markRenderDirty(false, true);
}

void Node::captureStaticBaseline() {
    staticBaselineCaptured_ = true;
    runtimeMutated_ = false;
    for (auto& child : children) {
        child->captureStaticBaseline();
    }
}

const std::string& Node::getStaticBatchMutationSource() { return g_staticBatchMutationSource; }

uint32_t Node::getStaticBatchMutationGeneration() {
    return g_staticBatchMutationGeneration.load(std::memory_order_relaxed);
}

uint32_t Node::getTopologyVersion() {
    return g_treeTopologyVersion.load(std::memory_order_relaxed);
}

void Node::notifyTopologyChanged() {
    g_treeTopologyVersion.fetch_add(1, std::memory_order_relaxed);
}

bool Node::hasQueuedDeletions() {
    return g_queuedDeletionCount.load(std::memory_order_relaxed) != 0;
}

void Node::clearQueuedDeletions() {
    g_queuedDeletionCount.store(0, std::memory_order_relaxed);
}

void Node::addChild(std::unique_ptr<Node> child) {
    if(scriptHost) { scriptHost->addChild(std::move(child)); return; }
    child->parent = this;
    if (child->ui.enabled || child->hasUiSubtree) child->markUiSubtree();
    if (child->ui.typeName == "Label3D" || child->hasLabel3DSubtree) child->markLabel3DSubtree();
    if (staticBaselineCaptured_) {
        child->captureStaticBaseline();
    }
    child->markRenderDirty(true, staticBaselineCaptured_);
    children.push_back(std::move(child));
    g_treeTopologyVersion.fetch_add(1, std::memory_order_relaxed);
    children.back()->ready();
    children.back()->notifyAttached();
}

void Node::removeChild(Node* child) {
    for (auto it = children.begin(); it != children.end(); ++it) {
        if (it->get() == child) {
            it->release();
            child->parent = nullptr;
            child->markRenderDirty(true,true);
            children.erase(it);
            g_treeTopologyVersion.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}

void Node::queueFree() {
    if (!isQueuedForDeletion) {
        isQueuedForDeletion = true;
        g_queuedDeletionCount.fetch_add(1, std::memory_order_relaxed);
    }
}

void Node::markPropertyTracked() {
    if (!propertyTracked_) {
        propertyTracked_ = true;
        g_propertyTrackVersion.fetch_add(1, std::memory_order_relaxed);
    }
}

uint32_t Node::getPropertyTrackVersion() {
    return g_propertyTrackVersion.load(std::memory_order_relaxed);
}

void Node::setPropertyLookupTracking(bool enabled) {
    g_propertyLookupTracking = enabled;
}

bool Node::isPropertyLookupTracking() {
    return g_propertyLookupTracking;
}

Node* Node::getNode(const std::string& path) {
    if (scriptHost) return scriptHost->getNode(path);
    Node* current = this;
    size_t offset = 0;
    if (!path.empty() && path.front() == '/') {
        while (current->parent) current = current->parent;
        offset = 1;
        if (path.compare(offset, 5, "root/") == 0) offset += 5;
        const size_t slash = path.find('/', offset);
        const std::string scene = path.substr(offset, slash - offset);
        // Runtime scene root represents Godot /root/<scene>.
        if (scene == current->name || scene == "main" || scene == "menu" ||
            scene == "win" || scene == "death" || scene == "heaven" ||
            scene == "mp_lobby" || scene == "mp_main")
            offset = slash == std::string::npos ? path.size() : slash + 1;
    }
    while (offset < path.size()) {
        const size_t slash = path.find('/', offset);
        const std::string part = path.substr(offset, slash - offset);
        if (part == "..") { current = current->parent; if (!current) return nullptr; }
        else if (!part.empty() && part != ".") {
            Node* found = nullptr;
            for (auto& child : current->children) if (child->name == part) { found = child.get(); break; }
            if (!found) return nullptr;
            current = found;
        }
        if (slash == std::string::npos) break;
        offset = slash + 1;
    }
    if (current && g_propertyLookupTracking) current->markPropertyTracked();
    return current;
}

Node* Node::findChild(const std::string& search_name) {
    for (auto& child : children) {
        if (child->name == search_name) {
            if (g_propertyLookupTracking) child->markPropertyTracked();
            return child.get();
        }
        Node* found = child->findChild(search_name);
        if (found) return found;
    }
    return nullptr;
}

SceneManager* Node::getSceneManager() {
    // In a full implementation, we'd traverse up to a root node that knows the SceneManager
    return nullptr; 
}

// Camera3D ray helpers — route to the real camera bridges (main.cpp). Declared
// here (not inline) so node.h needs no dependency on godot_compat/main.
Vec3 gd_camera_ray_origin(const Vec2& screen);
Vec3 gd_camera_project_position(const Vec2& screen, float depth);

Vec3 Node::project_ray_origin(const Vec2& p) const {
    return gd_camera_ray_origin(p);
}

Vec3 Node::project_ray_normal(const Vec2& p) const {
    const Vec3 o = gd_camera_ray_origin(p);
    const Vec3 q = gd_camera_project_position(p, 1.0f);
    Vec3 d = {q.x - o.x, q.y - o.y, q.z - o.z};
    const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (len > 1e-12f) { d.x /= len; d.y /= len; d.z /= len; }
    return d;
}

void Node::grab_focus() {
    Node* previous = focus_runtime::get();
    if (previous == this) return;
    focus_runtime::focused = this;
    focus_runtime::lifetime = lifetime;
    if (previous) previous->emit_signal("focus_exited");
    emit_signal("focus_entered");
    focus_runtime::changed.emit();
}
void Node::release_focus() {
    if (!has_focus()) return;
    focus_runtime::focused = nullptr;
    focus_runtime::lifetime.reset();
    emit_signal("focus_exited");
    focus_runtime::changed.emit();
}

float Node::get_visible_ratio() const {
    if (visible_characters < 0) return visible_ratio;
    size_t count = 0;
    for (unsigned char ch : localization::translate(text)) if ((ch & 0xc0) != 0x80) ++count;
    if (!count) return 1.0f;
    return std::clamp(static_cast<float>(visible_characters) / count, 0.0f, 1.0f);
}

void Node::setGlobalTransform(const Mat4& transform) {
    if (scriptHost) { scriptHost->setGlobalTransform(transform); return; }
    setLocalTransformMatrix(parent ? mat4_multiply(mat4_affineInverse(parent->getGlobalTransform()),transform) : transform);
}
void Node::setGlobalPosition(const Vec3& position) {
    Mat4 matrix = getGlobalTransform();
    matrix.m[12]=position.x; matrix.m[13]=position.y; matrix.m[14]=position.z;
    setGlobalTransform(matrix);
}

// Untyped GDScript arrays retain actual Node references in Variant. Calls on
// those values must reach the node, including deferred deletion after a track.
Node* Variant::get_child(int index) const {
    Node* node = static_cast<Node*>(*this);
    return node ? node->get_child(index) : nullptr;
}
int Variant::get_child_count() const {
    Node* node = static_cast<Node*>(*this);
    return node ? node->get_child_count() : 0;
}
GdArray<Variant> Variant::getChildrenArray() const {
    GdArray<Variant> result;
    if (Node* node = static_cast<Node*>(*this))
        for (Node* child : node->getChildrenArray()) result.push_back(Variant(child));
    return result;
}
void Variant::queueFree() {
    if (Node* node = static_cast<Node*>(*this)) node->queueFree();
}
