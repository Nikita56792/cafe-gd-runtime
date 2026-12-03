#pragma once
#include "node.h"
#include "../math/math.h"

// Camera3D::get_camera_transform: orthonormalize the global basis, then apply
// h_offset/v_offset in camera space. Rendering and pointer unprojection share it.
inline Mat4 cameraWorldTransform(const Node& camera) {
    Mat4 m=camera.getGlobalTransform();
    Vec3 x{m.m[0],m.m[1],m.m[2]},y{m.m[4],m.m[5],m.m[6]},z{m.m[8],m.m[9],m.m[10]};
    x=x.normalize();
    y=(y-x*vec3_dot(x,y)).normalize();
    z=(z-x*vec3_dot(x,z)-y*vec3_dot(y,z)).normalize();
    const Vec3 axes[]{x,y,z};
    for(unsigned i=0;i<3;++i) {
        m.m[4*i]=axes[i].x; m.m[4*i+1]=axes[i].y; m.m[4*i+2]=axes[i].z;
    }
    m.m[12]+=x.x*camera.h_offset+y.x*camera.v_offset;
    m.m[13]+=x.y*camera.h_offset+y.y*camera.v_offset;
    m.m[14]+=x.z*camera.h_offset+y.z*camera.v_offset;
    return m;
}

inline Vec3 cameraProjectPosition(const Node& camera,Vec2 screen,float depth,float width=960.f,float height=540.f) {
    const Mat4 m=cameraWorldTransform(camera);
    const float tanHalf=std::tan(camera.fov*0.008726646259971648f);
    const Vec4 p=mat4_transformVec4(m,{(2.f*screen.x/width-1.f)*tanHalf*(width/height)*depth,
        (1.f-2.f*screen.y/height)*tanHalf*depth,-depth,1.f});
    return {p.x,p.y,p.z};
}
