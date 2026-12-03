#pragma once
#include "runtime_post_source.h"
static constexpr const char* kRuntimeMeshVertexShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aTexCoord0;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec3 aNormal;

layout(std140, binding = 0) uniform MeshUniforms
{
    mat4 uMVP;
    mat4 uModel;
    vec4 uModulate;
    mat4 uNormal;
};

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;
layout(location = 2) out vec3 vWorldPos;
layout(location = 3) out vec3 vWorldNormal;

void main()
{
    gl_Position = uMVP * vec4(aPosition, 1.0);
    vUV = aTexCoord0;
    vColor = aColor * uModulate;
    vec4 wp = uModel * vec4(aPosition, 1.0);
    vWorldPos = wp.xyz;
    vWorldNormal = mat3(uNormal) * aNormal;
}
)";

static constexpr const char* kRuntimeMeshPixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

// ── Dynamic lighting (Phase D) ────────────────────────────────────────────────
// 1:1 with the Godot OmniLight3D omni attenuation + Lambert diffuse, accumulated in
// linear space, then ACES tonemapped + sRGB-encoded (the 3D viewport's tonemap_mode
// = 3). All layer-mask filtering is performed on the CPU so this shader uses only a
// single uniform block (ub=1, kc1=NOP, zero integer ops, STACK_SIZE=0).
const int   OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;                       // rgb = ambient*energy, w = lightingEnable
    vec4 uParams;                        // x = light count, y = exposure, z = _, w = _
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];  // xyz = world pos (or unit dir if w < 0), w = 1/range^2 (or -1 for dir)
    vec4 uLightColA[OPENBR_MAX_LIGHTS];  // rgb = colour*energy*INV_PI, w = -0.5*(attenuation + 1)
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    // EXACT Godot tonemap_aces (tonemap_mode = 3), verbatim from the engine: exposure_bias
    // 1.8, the ACES RRT/ODT fit + matrices, white point 1.0.
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;

    // 100% branchless, zero-CF-stack (STACK_SIZE = 0) R700/Latte shader.
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);

    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb;
    for (int i = 0; i < OPENBR_MAX_LIGHTS; ++i) {
        float isOmni = step(0.0, uLightPosR[i].w);
        float dirTerm = max(dot(N, uLightPosR[i].xyz), 0.0);

        vec3 toL = uLightPosR[i].xyz - vWorldPos;
        float distSq = dot(toL, toL);
        float invR2 = max(uLightPosR[i].w, 0.0);
        float x2 = min(distSq * invR2, 1.0);
        float w = 1.0 - x2 * x2;
        float falloff = exp2(log2(max(distSq, 1e-8)) * uLightColA[i].w);
        float omniTerm = max(dot(N, toL), 0.0) * w * w * falloff;

        diffuse += uLightColA[i].rgb * mix(dirTerm, omniTerm, isOmni);
    }

    float litOn = step(0.5, uAmbient.w);
    vec3 lit = mix(lin, diffuse * lin, litOn);

    float fogOn = step(1e-7, uFogColorDensity.w);
    float amount = 1.0 - exp(-length(vWorldPos - uFogCameraHeight.xyz) * max(uFogColorDensity.w, 0.0));
    float heightAmount = 1.0 - exp(min(0.0, (vWorldPos.y - uFogCameraHeight.w) * uFogHeightDensity.x));
    lit = mix(lit, uFogColorDensity.rgb, max(amount, heightAmount) * fogOn);

    vec3 mapped = acesTonemap(lit * uParams.y);
    // Fast sqrt-chain linear->sRGB (<0.001 error, zero pow() instructions on R700).
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mix(albedo.rgb, mapped, max(litOn, fogOn)), albedo.a);
}
)";

// Fast branchless zero-stack 8-light omni pixel shader: no fog, no directional,
// CPU-premultiplied exposure, exact exp2(log2(distSq) * -0.5*(att+1)) without RSQ.
static constexpr const char* kRuntimeMeshLitPow8PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb;
    for (int i = 0; i < 8; ++i) {
        vec3 toL = uLightPosR[i].xyz - vWorldPos;
        float distSq = dot(toL, toL);
        float x2 = min(distSq * uLightPosR[i].w, 1.0);
        float w = 1.0 - x2 * x2;
        float falloff = exp2(log2(max(distSq, 1e-8)) * uLightColA[i].w);
        diffuse += uLightColA[i].rgb * (max(dot(N, toL), 0.0) * w * w * falloff);
    }
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Fast branchless zero-stack lit pixel shader: <=4 prefiltered omni lights, decay in {1, 2},
// no fog, CPU-premultiplied exposure, zero pow()/log2()/exp2() calls, STACK_SIZE = 0.
static constexpr const char* kRuntimeMeshLitFastPixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb;
    for (int i = 0; i < 4; ++i) {
        vec3 toL = uLightPosR[i].xyz - vWorldPos;
        float distSq = dot(toL, toL);
        float x2 = min(distSq * uLightPosR[i].w, 1.0);
        float w = 1.0 - x2 * x2;
        float invDist = inversesqrt(max(distSq, 1e-8));
        float invD2 = invDist * invDist;
        float falloff = (uLightColA[i].w < -1.25) ? (invD2 * invDist) : invD2;
        diffuse += uLightColA[i].rgb * (max(dot(N, toL), 0.0) * w * w * falloff);
    }
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Specialized branchless zero-stack 4-light pixel shader supporting arbitrary decay
// exponents without fog or RSQ (STACK_SIZE = 0).
static constexpr const char* kRuntimeMeshLitPow4PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb;
    for (int i = 0; i < 4; ++i) {
        vec3 toL = uLightPosR[i].xyz - vWorldPos;
        float distSq = dot(toL, toL);
        float x2 = min(distSq * uLightPosR[i].w, 1.0);
        float w = 1.0 - x2 * x2;
        float falloff = exp2(log2(max(distSq, 1e-8)) * uLightColA[i].w);
        diffuse += uLightColA[i].rgb * (max(dot(N, toL), 0.0) * w * w * falloff);
    }
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Ultra-fast branchless zero-stack 2-light pixel shader: <=2 prefiltered omni lights,
// decay in {1, 2}, no fog, zero pow(), STACK_SIZE = 0.
static constexpr const char* kRuntimeMeshLitFast2PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb;
    for (int i = 0; i < 2; ++i) {
        vec3 toL = uLightPosR[i].xyz - vWorldPos;
        float distSq = dot(toL, toL);
        float x2 = min(distSq * uLightPosR[i].w, 1.0);
        float w = 1.0 - x2 * x2;
        float invDist = inversesqrt(max(distSq, 1e-8));
        float invD2 = invDist * invDist;
        float falloff = (uLightColA[i].w < -1.25) ? (invD2 * invDist) : invD2;
        diffuse += uLightColA[i].rgb * (max(dot(N, toL), 0.0) * w * w * falloff);
    }
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Ultra-fast branchless zero-stack 2-light pixel shader supporting arbitrary decay
// exponents without RSQ (covers menu + main bathroom at low GPRs, STACK_SIZE = 0).
static constexpr const char* kRuntimeMeshLitPow2PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb;
    for (int i = 0; i < 2; ++i) {
        vec3 toL = uLightPosR[i].xyz - vWorldPos;
        float distSq = dot(toL, toL);
        float x2 = min(distSq * uLightPosR[i].w, 1.0);
        float w = 1.0 - x2 * x2;
        float falloff = exp2(log2(max(distSq, 1e-8)) * uLightColA[i].w);
        diffuse += uLightColA[i].rgb * (max(dot(N, toL), 0.0) * w * w * falloff);
    }
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Ultra-fast branchless zero-stack 4-light pixel shader for att == 1.0 (100% of mp_main
// and mp_lobby lights): single RCP per light, zero RSQ/LOG2/EXP2, STACK_SIZE = 0.
static constexpr const char* kRuntimeMeshLitAtt1_4PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb;
    for (int i = 0; i < 4; ++i) {
        vec3 toL = uLightPosR[i].xyz - vWorldPos;
        float distSq = dot(toL, toL);
        float x2 = min(distSq * uLightPosR[i].w, 1.0);
        float w = 1.0 - x2 * x2;
        diffuse += uLightColA[i].rgb * (max(dot(N, toL), 0.0) * w * w / max(distSq, 1e-8));
    }
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Ultra-fast branchless zero-stack 2-light pixel shader for att == 1.0:
// single RCP per light, zero RSQ/LOG2/EXP2, STACK_SIZE = 0.
static constexpr const char* kRuntimeMeshLitAtt1_2PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb;
    for (int i = 0; i < 2; ++i) {
        vec3 toL = uLightPosR[i].xyz - vWorldPos;
        float distSq = dot(toL, toL);
        float x2 = min(distSq * uLightPosR[i].w, 1.0);
        float w = 1.0 - x2 * x2;
        diffuse += uLightColA[i].rgb * (max(dot(N, toL), 0.0) * w * w / max(distSq, 1e-8));
    }
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Ultra-fast branchless zero-stack 1-light pixel shader for att == 1.0 (MP walls/room).
static constexpr const char* kRuntimeMeshLitAtt1_1PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 toL = uLightPosR[0].xyz - vWorldPos;
    float distSq = dot(toL, toL);
    float x2 = min(distSq * uLightPosR[0].w, 1.0);
    float w = 1.0 - x2 * x2;
    vec3 diffuse = uAmbient.rgb + uLightColA[0].rgb * (max(dot(N, toL), 0.0) * w * w / max(distSq, 1e-8));
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Ultra-fast branchless zero-stack 5-light pixel shader for att == 1.0 (MP tabletop/items/players).
static constexpr const char* kRuntimeMeshLitAtt1_5PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb;
    for (int i = 0; i < 5; ++i) {
        vec3 toL = uLightPosR[i].xyz - vWorldPos;
        float distSq = dot(toL, toL);
        float x2 = min(distSq * uLightPosR[i].w, 1.0);
        float w = 1.0 - x2 * x2;
        diffuse += uLightColA[i].rgb * (max(dot(N, toL), 0.0) * w * w / max(distSq, 1e-8));
    }
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Ultra-fast branchless zero-stack 8-light pixel shader for att == 1.0 (MP upper club / 6-8 lights).
static constexpr const char* kRuntimeMeshLitAtt1_8PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb;
    for (int i = 0; i < 8; ++i) {
        vec3 toL = uLightPosR[i].xyz - vWorldPos;
        float distSq = dot(toL, toL);
        float x2 = min(distSq * uLightPosR[i].w, 1.0);
        float w = 1.0 - x2 * x2;
        diffuse += uLightColA[i].rgb * (max(dot(N, toL), 0.0) * w * w / max(distSq, 1e-8));
    }
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Dedicated 3-varying directional-light vertex & pixel shaders (MP exterior / single sun).
static constexpr const char* kRuntimeMeshDirVertexShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aTexCoord0;
layout(location = 2) in vec3 aNormal;
layout(location = 3) in vec4 aColor;

layout(std140, binding = 0) uniform MeshUniforms
{
    mat4 uMVP;
    mat4 uModel;
    vec4 uModulate;
    mat4 uNormal;
};

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;
layout(location = 2) out vec3 vWorldNormal;

void main()
{
    gl_Position = uMVP * vec4(aPosition, 1.0);
    vUV = aTexCoord0;
    vColor = aColor * uModulate;
    vWorldNormal = mat3(uNormal) * aNormal;
}
)";

static constexpr const char* kRuntimeMeshLitDir1PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec3 vWorldNormal;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 N = vWorldNormal * inversesqrt(max(dot(vWorldNormal, vWorldNormal), 1e-12));
    vec3 diffuse = uAmbient.rgb + uLightColA[0].rgb * max(dot(N, uLightPosR[0].xyz), 0.0);
    vec3 mapped = acesTonemap(diffuse * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Ambient-only 0-light lit pixel shader (pairs with MeshUnshadedVertex — 2 varyings).
static constexpr const char* kRuntimeMeshLit0PixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

const int OPENBR_MAX_LIGHTS = 8;
layout(std140, binding = 0) uniform LightBlock
{
    vec4 uAmbient;
    vec4 uParams;
    vec4 uLightPosR[OPENBR_MAX_LIGHTS];
    vec4 uLightColA[OPENBR_MAX_LIGHTS];
    vec4 uFogColorDensity;
    vec4 uFogCameraHeight;
    vec4 uFogHeightDensity;
};

vec3 acesTonemap(vec3 color)
{
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    ct *= (odt_to_rgb * invWt);
    return clamp(ct, 0.0, 1.0);
}

void main()
{
    vec4 albedo = texture(uTexture, vUV) * vColor;
    vec3 c0 = max(albedo.rgb, vec3(0.0));
    vec3 lin = c0 * (c0 * (c0 * 0.305306011 + 0.682171111) + 0.012522878);
    vec3 mapped = acesTonemap(uAmbient.rgb * lin);
    vec3 s1 = sqrt(max(mapped, vec3(0.0)));
    vec3 s2 = sqrt(s1);
    vec3 s3 = sqrt(s2);
    mapped = clamp(0.585122381 * s1 + 0.783140355 * s2 - 0.368262736 * s3, 0.0, 1.0);
    FragColor = vec4(mapped, albedo.a);
}
)";

// Dedicated unshaded mesh vertex & pixel shaders (exact 2-varying match, no world-space normal/pos math).
static constexpr const char* kRuntimeMeshUnshadedVertexShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aTexCoord0;
layout(location = 2) in vec4 aColor;

layout(std140, binding = 0) uniform MeshUniforms
{
    mat4 uMVP;
    mat4 uModel;
    vec4 uModulate;
    mat4 uNormal;
};

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;

void main()
{
    gl_Position = uMVP * vec4(aPosition, 1.0);
    vUV = aTexCoord0;
    vColor = aColor * uModulate;
}
)";

static constexpr const char* kRuntimeMeshUnshadedPixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

void main()
{
    FragColor = texture(uTexture, vUV) * vColor;
}
)";

// Hardware 4-bone GPU vertex skinning shader (32 bones packed as 96 vec4 rows).
static constexpr const char* kRuntimeMeshSkinnedVertexShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aTexCoord0;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec3 aNormal;
layout(location = 4) in vec4 aJoints;
layout(location = 5) in vec4 aWeights;

layout(std140, binding = 0) uniform MeshUniforms
{
    mat4 uMVP;
    mat4 uModel;
    vec4 uModulate;
    mat4 uNormal;
};

layout(std140, binding = 1) uniform SkinUniforms
{
    vec4 uBones[96];
};

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;
layout(location = 2) out vec3 vWorldPos;
layout(location = 3) out vec3 vWorldNormal;

void main()
{
    int j0 = int(aJoints.x) * 3;
    int j1 = int(aJoints.y) * 3;
    int j2 = int(aJoints.z) * 3;
    int j3 = int(aJoints.w) * 3;
    vec4 r0 = uBones[j0 + 0] * aWeights.x + uBones[j1 + 0] * aWeights.y + uBones[j2 + 0] * aWeights.z + uBones[j3 + 0] * aWeights.w;
    vec4 r1 = uBones[j0 + 1] * aWeights.x + uBones[j1 + 1] * aWeights.y + uBones[j2 + 1] * aWeights.z + uBones[j3 + 1] * aWeights.w;
    vec4 r2 = uBones[j0 + 2] * aWeights.x + uBones[j1 + 2] * aWeights.y + uBones[j2 + 2] * aWeights.z + uBones[j3 + 2] * aWeights.w;

    vec4 lp = vec4(aPosition, 1.0);
    vec3 skPos = vec3(dot(r0, lp), dot(r1, lp), dot(r2, lp));
    vec3 skNormRaw = vec3(dot(r0.xyz, aNormal), dot(r1.xyz, aNormal), dot(r2.xyz, aNormal));
    // Branchless normalization (avoids CafeGLSL ternary export-elision bug on PARAM3).
    float nLenSq = dot(skNormRaw, skNormRaw);
    vec3 skNorm = skNormRaw * inversesqrt(max(nLenSq, 1e-12));

    gl_Position = uMVP * vec4(skPos, 1.0);
    vUV = aTexCoord0;
    vColor = aColor * uModulate;
    vec4 wp = uModel * vec4(skPos, 1.0);
    vWorldPos = wp.xyz;
    vWorldNormal = mat3(uNormal) * skNorm;
}
)";

// Unshaded 4-bone GPU vertex skinning shader (exact 2-varying match, skips normal skinning).
static constexpr const char* kRuntimeMeshSkinnedUnshadedVertexShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aTexCoord0;
layout(location = 2) in vec4 aColor;
layout(location = 4) in vec4 aJoints;
layout(location = 5) in vec4 aWeights;

layout(std140, binding = 0) uniform MeshUniforms
{
    mat4 uMVP;
    mat4 uModel;
    vec4 uModulate;
    mat4 uNormal;
};

layout(std140, binding = 1) uniform SkinUniforms
{
    vec4 uBones[96];
};

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;

void main()
{
    int j0 = int(aJoints.x) * 3;
    int j1 = int(aJoints.y) * 3;
    int j2 = int(aJoints.z) * 3;
    int j3 = int(aJoints.w) * 3;
    vec4 r0 = uBones[j0 + 0] * aWeights.x + uBones[j1 + 0] * aWeights.y + uBones[j2 + 0] * aWeights.z + uBones[j3 + 0] * aWeights.w;
    vec4 r1 = uBones[j0 + 1] * aWeights.x + uBones[j1 + 1] * aWeights.y + uBones[j2 + 1] * aWeights.z + uBones[j3 + 1] * aWeights.w;
    vec4 r2 = uBones[j0 + 2] * aWeights.x + uBones[j1 + 2] * aWeights.y + uBones[j2 + 2] * aWeights.z + uBones[j3 + 2] * aWeights.w;

    vec4 lp = vec4(aPosition, 1.0);
    vec3 skPos = vec3(dot(r0, lp), dot(r1, lp), dot(r2, lp));

    gl_Position = uMVP * vec4(skPos, 1.0);
    vUV = aTexCoord0;
    vColor = aColor * uModulate;
}
)";

static constexpr const char* kRuntimeUIVertexShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 aPosition;
layout(location = 1) in vec2 aTexCoord0;

layout(std140, binding = 0) uniform UIUniforms
{
    vec4 uScreenSize;
    vec4 uModulate;
};

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;

void main()
{
    vec2 ndc;
    ndc.x =  (aPosition.x / uScreenSize.x) * 2.0 - 1.0;
    ndc.y = -((aPosition.y / uScreenSize.y) * 2.0 - 1.0);

    gl_Position = vec4(ndc, 0.0, 1.0);
    vUV = aTexCoord0;
    vColor = uModulate;
}
)";

static constexpr const char* kRuntimeUIPixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uTexture;

void main()
{
    FragColor = texture(uTexture, vUV) * vColor;
}
)";

static constexpr const char* kRuntimeUISolidVertexShader = R"(
#version 450

layout(location = 0) in vec2 aPosition;
layout(location = 1) in vec4 aColor;

layout(location = 0) out vec4 vColor;

void main()
{
    gl_Position = vec4(aPosition, 0.0, 1.0);
    vColor = aColor;
}
)";

static constexpr const char* kRuntimeUISolidPixelShader = R"(
#version 450

layout(location = 0) in vec4 vColor;
layout(location = 0) out vec4 FragColor;

void main()
{
    FragColor = vColor;
}
)";

// ── Screen-space post-processing shaders ────────────────────────────────────────
// The 3D scene is rendered into an offscreen sampleable colour buffer; this full-
// screen pass samples it (uScene) and reproduces the original's complete screen
// colour chain, 1:1, all parameters uniform-driven (animatable, never hardcoded):
//
//   1. WorldEnvironment BCS adjustment (main.tscn Environment_2mrtu:
//      adjustment_brightness 1.49 [ANIMATED by the brightness fades], contrast 0.8,
//      saturation 0.26). Godot tonemap apply_bcs: brightness=multiply,
//      contrast around 0.5, saturation via average luma.
//   2. "opengl post processing" colour grade (vignette.gdshader, ShaderMaterial_t87el:
//      brightness 0.15 [ANIMATED on revival], contrast 1.176, saturation 0.23,
//      redVal/greenVal/blueVal 1, tint white, tint_effect 0). Exact matrix order:
//      brightness * contrast * saturation * mix(c, c*tint, tint_effect).
//   3. "posterization test" (posterization test.gdshader, ShaderMaterial_w58bp:
//      RED/GREEN/BLUE_COMPONENT 7) -> floor(c*N)/N per channel.
//
// A 3-vertex full-screen triangle (aPosition in NDC) drives it; vUV samples the
// scene render target (V flipped: NDC y=+1 = screen top = texture row 0).
static constexpr const char* kRuntimePostVertexShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 aPosition;
layout(location = 0) out vec2 vUV;

void main()
{
    vUV = vec2(aPosition.x * 0.5 + 0.5, 0.5 - aPosition.y * 0.5);
    gl_Position = vec4(aPosition, 0.0, 1.0);
}
)";

// Fast native-resolution post pixel shader (no CAS code -> low GPR usage, max GPU occupancy).
// Replaces three per-pixel mat4 builds + mat4*mat4 multiplies (~150 ALU ops) with 4 simple ops.





static constexpr const char* kRuntimeSkyVertexShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable

layout(location = 0) in vec2 aPosition;
layout(location = 0) out vec2 vUV;

void main()
{
    vUV = vec2(aPosition.x * 0.5 + 0.5, 0.5 - aPosition.y * 0.5);
    gl_Position = vec4(aPosition, 1.0, 1.0);
}
)";

// Fast native-resolution post pixel shader (no CAS code -> low GPR usage, max GPU occupancy).
// Replaces three per-pixel mat4 builds + mat4*mat4 multiplies (~150 ALU ops) with 4 simple ops.
static constexpr const char* kRuntimeSkyPixelShader = R"(
#version 450
#extension GL_ARB_shading_language_420pack: enable
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 FragColor;
layout(binding=0) uniform sampler2D uSky;
layout(std140, binding=0) uniform SkyUniforms {
    vec4 uRight; vec4 uUp; vec4 uForward; vec4 uSkyParams;
};
vec3 acesTonemap(vec3 color)
{
    // EXACT Godot tonemap_aces (tonemap_mode = 3), verbatim from the engine: exposure_bias
    // 1.8, the ACES RRT/ODT fit + matrices, white point 1.0.
    const float exposure_bias = 1.8;
    const float A = 0.0245786;
    const float B = 0.000090537;
    const float C = 0.983729;
    const float D = 0.432951;
    const float E = 0.238081;
    const mat3 rgb_to_rrt = mat3(
        vec3(0.59719 * exposure_bias, 0.35458 * exposure_bias, 0.04823 * exposure_bias),
        vec3(0.07600 * exposure_bias, 0.90834 * exposure_bias, 0.01566 * exposure_bias),
        vec3(0.02840 * exposure_bias, 0.13383 * exposure_bias, 0.83777 * exposure_bias));
    const mat3 odt_to_rgb = mat3(
        vec3( 1.60475, -0.53108, -0.07367),
        vec3(-0.10208,  1.10813, -0.00605),
        vec3(-0.00327, -0.07276,  1.07602));
    color *= rgb_to_rrt;
    vec3 ct = (color * (color + A) - B) / (color * (C * color + D) + E);
    ct *= odt_to_rgb;
    const float white = exposure_bias;
    const float invWt = (white * (C * white + D) + E) / (white * (white + A) - B);
    return clamp(ct * invWt, 0.0, 1.0);
}

void main() {
    vec3 ray=normalize(uForward.xyz + uRight.xyz*(2.0*vUV.x-1.0) + uUp.xyz*(1.0-2.0*vUV.y));
    vec2 uv=vec2(atan(ray.x,ray.z)*0.15915494309189535+0.5, acos(clamp(ray.y,-1.0,1.0))*0.3183098861837907);
    vec3 rgb=texture(uSky,uv).rgb;
    vec3 linear=rgb*(rgb*(rgb*0.305306011+0.682171111)+0.012522878);
    vec3 mapped=acesTonemap(linear*uSkyParams.x*uSkyParams.y);
    vec3 srgb=mix(mapped*12.92,1.055*pow(max(mapped,vec3(0.0)),vec3(1.0/2.4))-0.055,step(vec3(0.0031308),mapped));
    FragColor=vec4(srgb,1.0);
}
)";
