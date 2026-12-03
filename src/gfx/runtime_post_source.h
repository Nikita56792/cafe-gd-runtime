#pragma once
// Generated directly from the source canvas shader files.
static constexpr const char* kRuntimePostNoCasPixelShader = R"(#version 450
#extension GL_ARB_shading_language_420pack: enable
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 FragColor;
layout(binding=0) uniform sampler2D uScene;
layout(std140,binding=0) uniform PostUniforms {
 vec4 uEnvBCS; vec4 uVignette; vec4 uChannels; vec4 uPosterize; vec4 uTint;
 vec4 uSourceScale; vec4 uCas0; vec4 uCas1; vec4 uCasSizes;
 mat4 uVignetteMat;
 vec4 uPosterizeInv;
};

vec4 sourceVignette(vec4 sourceColor) {
    vec4 c = sourceColor;
    vec4 c2 = c * uTint;
    vec3 mixed = mix(c.rgb, c2.rgb, uVignette.w);
    return vec4(mat3(uVignetteMat) * mixed + uVignetteMat[3].rgb, 1.0);
}

vec4 sourcePosterization(vec4 sourceColor) {
    return vec4(floor(sourceColor.xyz * uPosterize.xyz) * uPosterizeInv.xyz, 1.0);
}

vec4 sourceCanvasBuffer(vec4 c) {return floor(clamp(c,0.0,1.0)*255.0+0.5)*(1.0/255.0);}
vec4 sourceColorChain(vec4 c) {
 float envOn=step(0.5,uEnvBCS.w);
 float envFull=step(1.5,uEnvBCS.w);
 vec3 cEnv=c.rgb*uEnvBCS.x;
 vec3 cFull=mix(vec3(0.5),cEnv,uEnvBCS.y);
 cFull=mix(vec3(dot(vec3(0.33333),cFull)),cFull,uEnvBCS.z);
 c.rgb=mix(c.rgb,mix(cEnv,cFull,envFull),envOn);
 c=sourceCanvasBuffer(c);
 vec4 vig=sourceCanvasBuffer(sourceVignette(c));
 c=mix(c,vig,step(0.5,uChannels.w));
 vec4 post=sourcePosterization(c);
 c=mix(c,post,step(0.5,uPosterize.w));
 return vec4(c.rgb,1.0);
}

void main() {
 vec4 c=texture(uScene,clamp(vUV*uSourceScale.xy,uSourceScale.zw,uSourceScale.xy-uSourceScale.zw));
 FragColor=sourceColorChain(c);
}
)";
static constexpr const char* kRuntimePostNoCasEnvOnlyPixelShader = R"(#version 450
#extension GL_ARB_shading_language_420pack: enable
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 FragColor;
layout(binding=0) uniform sampler2D uScene;
layout(std140,binding=0) uniform PostUniforms {
 vec4 uEnvBCS; vec4 uVignette; vec4 uChannels; vec4 uPosterize; vec4 uTint;
 vec4 uSourceScale; vec4 uCas0; vec4 uCas1; vec4 uCasSizes;
 mat4 uVignetteMat;
 vec4 uPosterizeInv;
};

vec4 sourceCanvasBuffer(vec4 c) {return floor(clamp(c,0.0,1.0)*255.0+0.5)*(1.0/255.0);}
vec4 sourceColorChainEnvOnly(vec4 c) {
 float envOn=step(0.5,uEnvBCS.w);
 float envFull=step(1.5,uEnvBCS.w);
 vec3 cEnv=c.rgb*uEnvBCS.x;
 vec3 cFull=mix(vec3(0.5),cEnv,uEnvBCS.y);
 cFull=mix(vec3(dot(vec3(0.33333),cFull)),cFull,uEnvBCS.z);
 c.rgb=mix(c.rgb,mix(cEnv,cFull,envFull),envOn);
 c=sourceCanvasBuffer(c);
 return vec4(c.rgb,1.0);
}

void main() {
 vec4 c=texture(uScene,clamp(vUV*uSourceScale.xy,uSourceScale.zw,uSourceScale.xy-uSourceScale.zw));
 FragColor=sourceColorChainEnvOnly(c);
}
)";
static constexpr const char* kRuntimePostPixelShader = R"(#version 450
#extension GL_ARB_shading_language_420pack: enable
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 FragColor;
layout(binding=0) uniform sampler2D uScene;
layout(std140,binding=0) uniform PostUniforms {
 vec4 uEnvBCS; vec4 uVignette; vec4 uChannels; vec4 uPosterize; vec4 uTint;
 vec4 uSourceScale; vec4 uCas0; vec4 uCas1; vec4 uCasSizes;
 mat4 uVignetteMat;
 vec4 uPosterizeInv;
};

vec4 sourceVignette(vec4 sourceColor) {
    vec4 c = sourceColor;
    vec4 c2 = c * uTint;
    vec3 mixed = mix(c.rgb, c2.rgb, uVignette.w);
    return vec4(mat3(uVignetteMat) * mixed + uVignetteMat[3].rgb, 1.0);
}

vec4 sourcePosterization(vec4 sourceColor) {
    return vec4(floor(sourceColor.xyz * uPosterize.xyz) * uPosterizeInv.xyz, 1.0);
}

vec4 sourceCanvasBuffer(vec4 c) {return floor(clamp(c,0.0,1.0)*255.0+0.5)*(1.0/255.0);}
vec4 sourceColorChain(vec4 c) {
 float envOn=step(0.5,uEnvBCS.w);
 float envFull=step(1.5,uEnvBCS.w);
 vec3 cEnv=c.rgb*uEnvBCS.x;
 vec3 cFull=mix(vec3(0.5),cEnv,uEnvBCS.y);
 cFull=mix(vec3(dot(vec3(0.33333),cFull)),cFull,uEnvBCS.z);
 c.rgb=mix(c.rgb,mix(cEnv,cFull,envFull),envOn);
 c=sourceCanvasBuffer(c);
 vec4 vig=sourceCanvasBuffer(sourceVignette(c));
 c=mix(c,vig,step(0.5,uChannels.w));
 vec4 post=sourcePosterization(c);
 c=mix(c,post,step(0.5,uPosterize.w));
 return vec4(c.rgb,1.0);
}

// CAS_IMPLEMENTATION
void main() {
 vec3 rgb;
 CasFilter(rgb.r,rgb.g,rgb.b,uvec2(vUV*uCasSizes.zw),floatBitsToUint(uCas0),floatBitsToUint(uCas1),false);
 FragColor=sourceColorChain(vec4(sqrt(max(rgb,vec3(0.0))),1.0));
}
)";
static constexpr const char* kRuntimePostLightCasPixelShader = R"(#version 450
#extension GL_ARB_shading_language_420pack: enable
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 FragColor;
layout(binding=0) uniform sampler2D uScene;
layout(std140,binding=0) uniform PostUniforms {
 vec4 uEnvBCS; vec4 uVignette; vec4 uChannels; vec4 uPosterize; vec4 uTint;
 vec4 uSourceScale; vec4 uCas0; vec4 uCas1; vec4 uCasSizes;
 mat4 uVignetteMat;
 vec4 uPosterizeInv;
};

vec4 sourceVignette(vec4 sourceColor) {
    vec4 c = sourceColor;
    vec4 c2 = c * uTint;
    vec3 mixed = mix(c.rgb, c2.rgb, uVignette.w);
    return vec4(mat3(uVignetteMat) * mixed + uVignetteMat[3].rgb, 1.0);
}

vec4 sourcePosterization(vec4 sourceColor) {
    return vec4(floor(sourceColor.xyz * uPosterize.xyz) * uPosterizeInv.xyz, 1.0);
}

vec4 sourceCanvasBuffer(vec4 c) {return floor(clamp(c,0.0,1.0)*255.0+0.5)*(1.0/255.0);}
vec4 sourceColorChain(vec4 c) {
 float envOn=step(0.5,uEnvBCS.w);
 float envFull=step(1.5,uEnvBCS.w);
 vec3 cEnv=c.rgb*uEnvBCS.x;
 vec3 cFull=mix(vec3(0.5),cEnv,uEnvBCS.y);
 cFull=mix(vec3(dot(vec3(0.33333),cFull)),cFull,uEnvBCS.z);
 c.rgb=mix(c.rgb,mix(cEnv,cFull,envFull),envOn);
 c=sourceCanvasBuffer(c);
 vec4 vig=sourceCanvasBuffer(sourceVignette(c));
 c=mix(c,vig,step(0.5,uChannels.w));
 vec4 post=sourcePosterization(c);
 c=mix(c,post,step(0.5,uPosterize.w));
 return vec4(c.rgb,1.0);
}

// Lightweight 5-tap contrast-adaptive sharpen used strictly in 2-screen MP on TV:
// preserves sharpness and exact sourceColorChain() grading without full FP32 FFX CAS ALU/sqrt cost.
void main() {
 vec2 uvMin=uSourceScale.zw;
 vec2 uvMax=uSourceScale.xy-uSourceScale.zw;
 vec2 uv=clamp(vUV*uSourceScale.xy,uvMin,uvMax);
 vec2 stepUV=uSourceScale.zw*2.0;
 vec3 c=texture(uScene,uv).rgb;
 vec3 n=texture(uScene,clamp(uv+vec2(0.0,-stepUV.y),uvMin,uvMax)).rgb;
 vec3 s=texture(uScene,clamp(uv+vec2(0.0, stepUV.y),uvMin,uvMax)).rgb;
 vec3 w=texture(uScene,clamp(uv+vec2(-stepUV.x,0.0),uvMin,uvMax)).rgb;
 vec3 e=texture(uScene,clamp(uv+vec2( stepUV.x,0.0),uvMin,uvMax)).rgb;
 vec3 mn=min(c,min(min(n,s),min(w,e)));
 vec3 mx=max(c,max(max(n,s),max(w,e)));
 float lMin=min(mn.g,min(mn.r,mn.b));
 float lMax=max(mx.g,max(mx.r,mx.b));
 float amp=clamp(min(lMin,1.0-lMax)/max(lMax,0.0001),0.0,1.0);
 float wPeak=-0.147*amp;
 vec3 sharp=(c+(n+s+w+e)*wPeak)/(1.0+4.0*wPeak);
 FragColor=sourceColorChain(vec4(clamp(sharp,0.0,1.0),1.0));
}
)";
static constexpr const char* kRuntimePostLightCasEnvOnlyPixelShader = R"(#version 450
#extension GL_ARB_shading_language_420pack: enable
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 FragColor;
layout(binding=0) uniform sampler2D uScene;
layout(std140,binding=0) uniform PostUniforms {
 vec4 uEnvBCS; vec4 uVignette; vec4 uChannels; vec4 uPosterize; vec4 uTint;
 vec4 uSourceScale; vec4 uCas0; vec4 uCas1; vec4 uCasSizes;
 mat4 uVignetteMat;
 vec4 uPosterizeInv;
};

vec4 sourceCanvasBuffer(vec4 c) {return floor(clamp(c,0.0,1.0)*255.0+0.5)*(1.0/255.0);}
vec4 sourceColorChainEnvOnly(vec4 c) {
 float envOn=step(0.5,uEnvBCS.w);
 float envFull=step(1.5,uEnvBCS.w);
 vec3 cEnv=c.rgb*uEnvBCS.x;
 vec3 cFull=mix(vec3(0.5),cEnv,uEnvBCS.y);
 cFull=mix(vec3(dot(vec3(0.33333),cFull)),cFull,uEnvBCS.z);
 c.rgb=mix(c.rgb,mix(cEnv,cFull,envFull),envOn);
 c=sourceCanvasBuffer(c);
 return vec4(c.rgb,1.0);
}

void main() {
 vec2 uvMin=uSourceScale.zw;
 vec2 uvMax=uSourceScale.xy-uSourceScale.zw;
 vec2 uv=clamp(vUV*uSourceScale.xy,uvMin,uvMax);
 vec2 stepUV=uSourceScale.zw*2.0;
 vec3 c=texture(uScene,uv).rgb;
 vec3 n=texture(uScene,clamp(uv+vec2(0.0,-stepUV.y),uvMin,uvMax)).rgb;
 vec3 s=texture(uScene,clamp(uv+vec2(0.0, stepUV.y),uvMin,uvMax)).rgb;
 vec3 w=texture(uScene,clamp(uv+vec2(-stepUV.x,0.0),uvMin,uvMax)).rgb;
 vec3 e=texture(uScene,clamp(uv+vec2( stepUV.x,0.0),uvMin,uvMax)).rgb;
 vec3 mn=min(c,min(min(n,s),min(w,e)));
 vec3 mx=max(c,max(max(n,s),max(w,e)));
 float lMin=min(mn.g,min(mn.r,mn.b));
 float lMax=max(mx.g,max(mx.r,mx.b));
 float amp=clamp(min(lMin,1.0-lMax)/max(lMax,0.0001),0.0,1.0);
 float wPeak=-0.147*amp;
 vec3 sharp=(c+(n+s+w+e)*wPeak)/(1.0+4.0*wPeak);
 FragColor=sourceColorChainEnvOnly(vec4(clamp(sharp,0.0,1.0),1.0));
}
)";
