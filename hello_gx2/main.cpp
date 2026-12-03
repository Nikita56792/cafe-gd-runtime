#include <coreinit/time.h>
#include <coreinit/cache.h>
#include <gx2/clear.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/shaders.h>
#include <gx2/state.h>
#include <gx2/surface.h>
#include <gx2r/buffer.h>
#include <gx2r/draw.h>
#include <vpad/input.h>
#include <whb/gfx.h>
#include <whb/log.h>
#include <whb/log_cafe.h>
#include <whb/proc.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

#include "openbr_gx2_hello_shader_build_id.h"
#include "../src/gfx/cafeglsl_compiler.h"
#include "embedded_mesh_gsh.h"

namespace {

static constexpr const char* kDiagnosticBuildTag = "upstream-whbgfx-triangle-2026-04-28";

struct LogSink {
    FILE* files[3] = {nullptr, nullptr, nullptr};

    void open() {
        const char* paths[] = {
            "/vol/external01/openbr_gx2_hello.log",
            "/vol/save/openbr_gx2_hello.log",
            "openbr_gx2_hello.log",
        };
        for (uint32_t i = 0; i < 3; ++i) {
            files[i] = std::fopen(paths[i], "w");
            WHBLogPrintf("GX2Hello: log path %s -> %s", paths[i], files[i] ? "OK" : "FAILED");
        }
        print("GX2Hello: log opened");
    }

    void close() {
        print("GX2Hello: log closing");
        for (FILE*& file : files) {
            if (file) {
                std::fclose(file);
                file = nullptr;
            }
        }
    }

    void print(const char* fmt, ...) {
        char buffer[1024];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buffer, sizeof(buffer), fmt, ap);
        va_end(ap);

        WHBLogPrintf("%s", buffer);
        for (FILE* file : files) {
            if (file) {
                std::fprintf(file, "%s\n", buffer);
                std::fflush(file);
            }
        }
    }
};

LogSink gLog;

struct ShaderResource {
    WHBGfxShaderGroup group{};
    bool loaded = false;
    bool glslCompilerOwned = false;
    bool usesAttributeBuffers = true;
    bool usesFetchShader = true;
    const char* drawPath = "unset";

    void destroy() {
        if (loaded) {
            WHBGfxFreeShaderGroup(&group);
            loaded = false;
        }
        glslCompilerOwned = false;
        usesAttributeBuffers = true;
        usesFetchShader = true;
        drawPath = "unset";
        std::memset(&group, 0, sizeof(group));
    }
};

struct TriangleBuffers {
    GX2RBuffer positions{};
    GX2RBuffer colors{};

    void destroy() {
        if (GX2RBufferExists(&positions)) {
            GX2RDestroyBufferEx(&positions, GX2R_RESOURCE_BIND_NONE);
        }
        if (GX2RBufferExists(&colors)) {
            GX2RDestroyBufferEx(&colors, GX2R_RESOURCE_BIND_NONE);
        }
        std::memset(&positions, 0, sizeof(positions));
        std::memset(&colors, 0, sizeof(colors));
    }
};

bool readWholeFile(const char* path, void*& outData, long& outSize) {
    outData = nullptr;
    outSize = 0;

    FILE* fp = std::fopen(path, "rb");
    if (!fp) {
        return false;
    }
    std::fseek(fp, 0, SEEK_END);
    const long size = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (size <= 0) {
        std::fclose(fp);
        return false;
    }

    void* data = std::malloc(static_cast<std::size_t>(size));
    if (!data) {
        std::fclose(fp);
        return false;
    }
    const std::size_t got = std::fread(data, 1, static_cast<std::size_t>(size), fp);
    std::fclose(fp);
    if (got != static_cast<std::size_t>(size)) {
        std::free(data);
        return false;
    }

    outData = data;
    outSize = size;
    return true;
}

void logFileProbe(const char* label, const char* path) {
    FILE* fp = std::fopen(path, "rb");
    if (!fp) {
        gLog.print("GX2Hello: file probe %s missing path=%s", label, path);
        return;
    }
    std::fseek(fp, 0, SEEK_END);
    const long size = std::ftell(fp);
    std::fclose(fp);
    gLog.print("GX2Hello: file probe %s size=%ld path=%s", label, size, path);
}

long getFileSize(const char* path) {
    FILE* fp = std::fopen(path, "rb");
    if (!fp) {
        return -1;
    }
    std::fseek(fp, 0, SEEK_END);
    const long size = std::ftell(fp);
    std::fclose(fp);
    return size;
}

bool copyFile(const char* srcPath, const char* dstPath) {
    FILE* src = std::fopen(srcPath, "rb");
    if (!src) {
        gLog.print("GX2Hello: copyFile source open failed: %s", srcPath);
        return false;
    }

    FILE* dst = std::fopen(dstPath, "wb");
    if (!dst) {
        gLog.print("GX2Hello: copyFile dest open failed: %s", dstPath);
        std::fclose(src);
        return false;
    }

    uint8_t buffer[64 * 1024];
    bool ok = true;
    while (true) {
        const std::size_t got = std::fread(buffer, 1, sizeof(buffer), src);
        if (got > 0) {
            if (std::fwrite(buffer, 1, got, dst) != got) {
                ok = false;
                break;
            }
        }
        if (got < sizeof(buffer)) {
            if (std::ferror(src)) {
                ok = false;
            }
            break;
        }
    }

    std::fflush(dst);
    std::fclose(dst);
    std::fclose(src);
    gLog.print("GX2Hello: copyFile %s -> %s ok=%d", srcPath, dstPath, ok ? 1 : 0);
    return ok;
}

void ensureCafeGLSLOnSd() {
    static constexpr const char* kContentRpl = "/vol/content/glslcompiler.rpl";
    static constexpr const char* kSdWiiU = "/vol/external01/wiiu";
    static constexpr const char* kSdLibs = "/vol/external01/wiiu/libs";
    static constexpr const char* kSdRpl = "/vol/external01/wiiu/libs/glslcompiler.rpl";

    const long srcSize = getFileSize(kContentRpl);
    if (srcSize <= 0) {
        gLog.print("GX2Hello: CafeGLSL self-install skipped, content RPL missing");
        return;
    }

    const long dstSize = getFileSize(kSdRpl);
    if (dstSize == srcSize) {
        gLog.print("GX2Hello: CafeGLSL self-install skipped, SD RPL already present size=%ld", dstSize);
        return;
    }

    mkdir(kSdWiiU, 0777);
    mkdir(kSdLibs, 0777);
    const bool copied = copyFile(kContentRpl, kSdRpl);
    const long finalSize = getFileSize(kSdRpl);
    gLog.print("GX2Hello: CafeGLSL self-install copied=%d srcSize=%ld dstSize=%ld",
               copied ? 1 : 0,
               srcSize,
               finalSize);
}

void logShaderReflection(const ShaderResource& shader) {
    GX2VertexShader* vs = shader.group.vertexShader;
    GX2PixelShader* ps = shader.group.pixelShader;
    gLog.print("GX2Hello: VS attribVarCount=%u uniformVarCount=%u samplerVarCount=%u",
               vs ? vs->attribVarCount : 0,
               vs ? vs->uniformVarCount : 0,
               vs ? vs->samplerVarCount : 0);
    if (vs) {
        for (uint32_t i = 0; i < vs->attribVarCount; ++i) {
            const GX2AttribVar& var = vs->attribVars[i];
            gLog.print("GX2Hello: VS attrib[%u] name=%s type=%u count=%u location=%u",
                       i, var.name ? var.name : "<null>", var.type, var.count, var.location);
        }
        for (uint32_t i = 0; i < vs->uniformVarCount; ++i) {
            const GX2UniformVar& var = vs->uniformVars[i];
            gLog.print("GX2Hello: VS uniform[%u] name=%s type=%u count=%u offset=%u",
                       i, var.name ? var.name : "<null>", var.type, var.count, var.offset);
        }
    }

    gLog.print("GX2Hello: PS uniformVarCount=%u samplerVarCount=%u",
               ps ? ps->uniformVarCount : 0,
               ps ? ps->samplerVarCount : 0);
    if (ps) {
        for (uint32_t i = 0; i < ps->uniformVarCount; ++i) {
            const GX2UniformVar& var = ps->uniformVars[i];
            gLog.print("GX2Hello: PS uniform[%u] name=%s type=%u count=%u offset=%u",
                       i, var.name ? var.name : "<null>", var.type, var.count, var.offset);
        }
        for (uint32_t i = 0; i < ps->samplerVarCount; ++i) {
            const GX2SamplerVar& var = ps->samplerVars[i];
            gLog.print("GX2Hello: PS sampler[%u] name=%s type=%u location=%u",
                       i, var.name ? var.name : "<null>", var.type, var.location);
        }
    }
}

void logFetchAttributes(const ShaderResource& shader) {
    gLog.print("GX2Hello: fetch attributes num=%u",
               shader.group.numAttributes);
    for (uint32_t i = 0; i < shader.group.numAttributes; ++i) {
        const GX2AttribStream& attr = shader.group.attributes[i];
        gLog.print("GX2Hello: fetch attr[%u] loc=%u buf=%u off=%u fmt=%u type=%u mask=0x%08x swap=%u",
                   i,
                   attr.location,
                   attr.buffer,
                   attr.offset,
                   static_cast<unsigned>(attr.format),
                   static_cast<unsigned>(attr.type),
                   attr.mask,
                   static_cast<unsigned>(attr.endianSwap));
    }
}

bool finishShaderSetup(ShaderResource& shader, const char* label) {
    const bool posOk = WHBGfxInitShaderAttribute(
        &shader.group, "aPosition", 0, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32);
    const bool colorOk = WHBGfxInitShaderAttribute(
        &shader.group, "aColor", 1, 0, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32);
    gLog.print("GX2Hello: %s WHBGfxInitShaderAttribute pos=%d color=%d",
               label, posOk ? 1 : 0, colorOk ? 1 : 0);
    if (!posOk || !colorOk) {
        shader.destroy();
        return false;
    }

    const BOOL fetchOk = WHBGfxInitFetchShader(&shader.group);
    gLog.print("GX2Hello: %s WHBGfxInitFetchShader ok=%d numAttributes=%u fetchSize=%u fetchProgram=%p",
               label,
               fetchOk ? 1 : 0,
               shader.group.numAttributes,
               shader.group.fetchShader.size,
               shader.group.fetchShader.program);
    if (!fetchOk) {
        shader.destroy();
        return false;
    }
    if (shader.group.fetchShader.program && shader.group.fetchShader.size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      shader.group.fetchShader.program,
                      shader.group.fetchShader.size);
    }
    gLog.print("GX2Hello: %s fetch shader invalidated size=%u",
               label, shader.group.fetchShader.size);
    logFetchAttributes(shader);
    return true;
}

bool finishEmptyFetchShader(ShaderResource& shader, const char* label) {
    shader.group.numAttributes = 0;
    const BOOL fetchOk = WHBGfxInitFetchShader(&shader.group);
    gLog.print("GX2Hello: %s WHBGfxInitFetchShader(empty) ok=%d numAttributes=%u fetchSize=%u fetchProgram=%p",
               label,
               fetchOk ? 1 : 0,
               shader.group.numAttributes,
               shader.group.fetchShader.size,
               shader.group.fetchShader.program);
    if (!fetchOk) {
        return false;
    }
    if (shader.group.fetchShader.program && shader.group.fetchShader.size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      shader.group.fetchShader.program,
                      shader.group.fetchShader.size);
    }
    gLog.print("GX2Hello: %s empty fetch shader invalidated size=%u",
               label, shader.group.fetchShader.size);
    return true;
}

bool compileRuntimeShader(ShaderResource& shader) {
    static constexpr const char* kVertexShader = R"(
#version 400 core

layout(location = 0) in vec4 aColor;
layout(location = 1) in vec4 aPosition;

out vec4 vColor;

void main()
{
    gl_Position = vec4(aPosition);
    vColor = aColor;
}
)";

    static constexpr const char* kPixelShader = R"(
#version 400 core

in vec4 vColor;
out vec4 FragColor;

void main()
{
    FragColor = vColor;
}
)";

    if (!GLSL_Init()) {
        gLog.print("GX2Hello: CafeGLSL unavailable (glslcompiler.rpl missing or failed to init)");
        return false;
    }

    char errorLog[1024] = {};
    GX2VertexShader* vertexShader =
        GLSL_CompileVertexShader(kVertexShader, errorLog, sizeof(errorLog),
                                 GLSL_COMPILER_FLAG_NONE);
    if (!vertexShader) {
        gLog.print("GX2Hello: CafeGLSL vertex compile failed: %s", errorLog);
        GLSL_Shutdown();
        return false;
    }

    std::memset(errorLog, 0, sizeof(errorLog));
    GX2PixelShader* pixelShader =
        GLSL_CompilePixelShader(kPixelShader, errorLog, sizeof(errorLog),
                                GLSL_COMPILER_FLAG_NONE);
    if (!pixelShader) {
        gLog.print("GX2Hello: CafeGLSL pixel compile failed: %s", errorLog);
        GLSL_FreeVertexShader(vertexShader);
        GLSL_Shutdown();
        return false;
    }

    std::memset(&shader.group, 0, sizeof(shader.group));
    shader.group.vertexShader = vertexShader;
    shader.group.pixelShader = pixelShader;
    shader.loaded = true;
    shader.glslCompilerOwned = true;
    shader.usesAttributeBuffers = true;
    shader.usesFetchShader = true;
    shader.drawPath = "cafeglsl-attribute-vbo";

    if (shader.group.vertexShader && shader.group.vertexShader->program && shader.group.vertexShader->size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      shader.group.vertexShader->program,
                      shader.group.vertexShader->size);
    }
    if (shader.group.pixelShader && shader.group.pixelShader->program && shader.group.pixelShader->size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      shader.group.pixelShader->program,
                      shader.group.pixelShader->size);
    }

    gLog.print("GX2Hello: CafeGLSL runtime compile OK VS=%u PS=%u vsMode=%u psMode=%u",
               shader.group.vertexShader ? shader.group.vertexShader->size : 0u,
               shader.group.pixelShader ? shader.group.pixelShader->size : 0u,
               shader.group.vertexShader ? static_cast<unsigned>(shader.group.vertexShader->mode) : 0u,
               shader.group.pixelShader ? static_cast<unsigned>(shader.group.pixelShader->mode) : 0u);
    logShaderReflection(shader);
    if (!finishShaderSetup(shader, "CafeGLSL")) {
        gLog.print("GX2Hello: CafeGLSL shader setup failed after successful compile");
        return false;
    }
    return true;
}

bool compileHardcodedRuntimeShader(ShaderResource& shader) {
    static constexpr const char* kVertexShader = R"(
#version 400 core

out vec4 vColor;

void main()
{
    vec2 pos;
    if (gl_VertexID == 0) {
        pos = vec2(-1.0, -1.0);
        vColor = vec4(1.0, 0.10, 0.05, 1.0);
    } else if (gl_VertexID == 1) {
        pos = vec2(3.0, -1.0);
        vColor = vec4(0.05, 1.0, 0.20, 1.0);
    } else {
        pos = vec2(-1.0, 3.0);
        vColor = vec4(0.15, 0.35, 1.0, 1.0);
    }
    gl_Position = vec4(pos, 0.0, 1.0);
}
)";

    static constexpr const char* kPixelShader = R"(
#version 400 core

in vec4 vColor;
out vec4 FragColor;

void main()
{
    FragColor = vColor;
}
)";

    if (!GLSL_Init()) {
        gLog.print("GX2Hello: hardcoded CafeGLSL unavailable (glslcompiler.rpl missing or failed to init)");
        return false;
    }

    char errorLog[1024] = {};
    GX2VertexShader* vertexShader =
        GLSL_CompileVertexShader(kVertexShader, errorLog, sizeof(errorLog),
                                 GLSL_COMPILER_FLAG_NONE);
    if (!vertexShader) {
        gLog.print("GX2Hello: hardcoded CafeGLSL vertex compile failed: %s", errorLog);
        GLSL_Shutdown();
        return false;
    }

    std::memset(errorLog, 0, sizeof(errorLog));
    GX2PixelShader* pixelShader =
        GLSL_CompilePixelShader(kPixelShader, errorLog, sizeof(errorLog),
                                GLSL_COMPILER_FLAG_NONE);
    if (!pixelShader) {
        gLog.print("GX2Hello: hardcoded CafeGLSL pixel compile failed: %s", errorLog);
        GLSL_FreeVertexShader(vertexShader);
        GLSL_Shutdown();
        return false;
    }

    std::memset(&shader.group, 0, sizeof(shader.group));
    shader.group.vertexShader = vertexShader;
    shader.group.pixelShader = pixelShader;
    shader.loaded = true;
    shader.glslCompilerOwned = true;
    shader.usesAttributeBuffers = false;
    shader.usesFetchShader = true;
    shader.drawPath = "cafeglsl-hardcoded-gl_vertexid";

    if (shader.group.vertexShader && shader.group.vertexShader->program && shader.group.vertexShader->size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      shader.group.vertexShader->program,
                      shader.group.vertexShader->size);
    }
    if (shader.group.pixelShader && shader.group.pixelShader->program && shader.group.pixelShader->size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      shader.group.pixelShader->program,
                      shader.group.pixelShader->size);
    }

    gLog.print("GX2Hello: hardcoded CafeGLSL runtime compile OK VS=%u PS=%u vsMode=%u psMode=%u",
               shader.group.vertexShader ? shader.group.vertexShader->size : 0u,
               shader.group.pixelShader ? shader.group.pixelShader->size : 0u,
               shader.group.vertexShader ? static_cast<unsigned>(shader.group.vertexShader->mode) : 0u,
               shader.group.pixelShader ? static_cast<unsigned>(shader.group.pixelShader->mode) : 0u);
    logShaderReflection(shader);
    if (!finishEmptyFetchShader(shader, "hardcoded CafeGLSL")) {
        gLog.print("GX2Hello: hardcoded CafeGLSL empty fetch setup failed");
        return false;
    }
    gLog.print("GX2Hello: hardcoded CafeGLSL uses empty fetch shader and no vertex buffers");
    return true;
}

bool loadEmbeddedShader(ShaderResource& shader) {
    std::memset(&shader.group, 0, sizeof(shader.group));
    const BOOL ok = WHBGfxLoadGFDShaderGroup(&shader.group, 0, content_shaders_mesh_gsh);
    gLog.print("GX2Hello: embedded WHBGfxLoadGFDShaderGroup size=%u ok=%d",
               content_shaders_mesh_gsh_len,
               ok ? 1 : 0);
    if (!ok) {
        return false;
    }

    shader.loaded = true;
    shader.usesAttributeBuffers = true;
    shader.usesFetchShader = true;
    shader.drawPath = "embedded-gfd-attribute-vbo";
    if (shader.group.vertexShader && shader.group.vertexShader->program && shader.group.vertexShader->size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      shader.group.vertexShader->program,
                      shader.group.vertexShader->size);
    }
    if (shader.group.pixelShader && shader.group.pixelShader->program && shader.group.pixelShader->size) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                      shader.group.pixelShader->program,
                      shader.group.pixelShader->size);
    }
    gLog.print("GX2Hello: embedded shader cache invalidated VS=%u PS=%u",
               shader.group.vertexShader ? shader.group.vertexShader->size : 0u,
               shader.group.pixelShader ? shader.group.pixelShader->size : 0u);
    gLog.print("GX2Hello: embedded shader modes vs=%u ps=%u",
               shader.group.vertexShader ? static_cast<unsigned>(shader.group.vertexShader->mode) : 0u,
               shader.group.pixelShader ? static_cast<unsigned>(shader.group.pixelShader->mode) : 0u);
    logShaderReflection(shader);
    if (!finishShaderSetup(shader, "embedded GFD")) {
        gLog.print("GX2Hello: embedded shader setup failed after successful load");
        return false;
    }
    return true;
}

bool loadShader(ShaderResource& shader) {
    const char* candidates[] = {
        "/vol/content/shaders/mesh.gsh",
        "/vol/content/content/shaders/mesh.gsh",
        "content/shaders/mesh.gsh",
        "./content/shaders/mesh.gsh",
        "shaders/mesh.gsh",
        "./shaders/mesh.gsh",
        "mesh.gsh",
        "./mesh.gsh",
        "ports/wiiu/hello_gx2/content/shaders/mesh.gsh",
        "ports/wiiu/build/title/OpenBR_GX2_Hello/content/shaders/mesh.gsh",
    };

    for (const char* path : candidates) {
        void* gsh = nullptr;
        long gshSize = 0;
        if (!readWholeFile(path, gsh, gshSize)) {
            gLog.print("GX2Hello: shader candidate failed: %s", path);
            continue;
        }

        const BOOL ok = WHBGfxLoadGFDShaderGroup(&shader.group, 0, gsh);
        std::free(gsh);
        gLog.print("GX2Hello: WHBGfxLoadGFDShaderGroup path=%s size=%ld ok=%d",
                   path, gshSize, ok ? 1 : 0);
        if (!ok) {
            continue;
        }

        shader.loaded = true;
        shader.usesAttributeBuffers = true;
        shader.usesFetchShader = true;
        shader.drawPath = "file-gfd-attribute-vbo";
        if (shader.group.vertexShader && shader.group.vertexShader->program && shader.group.vertexShader->size) {
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                          shader.group.vertexShader->program,
                          shader.group.vertexShader->size);
        }
        if (shader.group.pixelShader && shader.group.pixelShader->program && shader.group.pixelShader->size) {
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER,
                          shader.group.pixelShader->program,
                          shader.group.pixelShader->size);
        }
        gLog.print("GX2Hello: shader cache invalidated path=%s VS=%u PS=%u",
                   path,
                   shader.group.vertexShader ? shader.group.vertexShader->size : 0u,
                   shader.group.pixelShader ? shader.group.pixelShader->size : 0u);
        gLog.print("GX2Hello: shader modes vs=%u ps=%u",
                   shader.group.vertexShader ? static_cast<unsigned>(shader.group.vertexShader->mode) : 0u,
                   shader.group.pixelShader ? static_cast<unsigned>(shader.group.pixelShader->mode) : 0u);

        logShaderReflection(shader);

        if (finishShaderSetup(shader, "GFD")) {
            return true;
        }
    }

    return false;
}

bool createVertexBuffer(GX2RBuffer& buffer,
                        uint32_t elemSize,
                        uint32_t elemCount,
                        const void* src,
                        const char* label) {
    std::memset(&buffer, 0, sizeof(buffer));
    buffer.flags = GX2R_RESOURCE_BIND_VERTEX_BUFFER |
                   GX2R_RESOURCE_USAGE_CPU_READ |
                   GX2R_RESOURCE_USAGE_CPU_WRITE |
                   GX2R_RESOURCE_USAGE_GPU_READ;
    buffer.elemSize = elemSize;
    buffer.elemCount = elemCount;
    if (!GX2RCreateBuffer(&buffer)) {
        gLog.print("GX2Hello: GX2RCreateBuffer failed for %s", label);
        return false;
    }

    void* upload = GX2RLockBufferEx(&buffer, GX2R_RESOURCE_BIND_NONE);
    if (!upload) {
        gLog.print("GX2Hello: GX2RLockBufferEx failed for %s", label);
        GX2RDestroyBufferEx(&buffer, GX2R_RESOURCE_BIND_NONE);
        std::memset(&buffer, 0, sizeof(buffer));
        return false;
    }

    std::memcpy(upload, src, elemSize * elemCount);
    DCFlushRange(upload, elemSize * elemCount);
    GX2RUnlockBufferEx(&buffer, GX2R_RESOURCE_BIND_NONE);
    GX2RInvalidateBuffer(&buffer, GX2R_RESOURCE_BIND_VERTEX_BUFFER);
    gLog.print("GX2Hello: %s uploaded elemSize=%u elemCount=%u gpuPtr=%p",
               label,
               elemSize,
               elemCount,
               buffer.buffer);
    return true;
}

void setRenderState() {
    GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
    GX2SetAlphaTest(GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
    GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA,
                             GX2_CHANNEL_MASK_RGBA,
                             GX2_CHANNEL_MASK_RGBA,
                             GX2_CHANNEL_MASK_RGBA,
                             GX2_CHANNEL_MASK_RGBA,
                             GX2_CHANNEL_MASK_RGBA,
                             GX2_CHANNEL_MASK_RGBA,
                             GX2_CHANNEL_MASK_RGBA);
    GX2SetColorControl(GX2_LOGIC_OP_COPY, GX2_ENABLE, GX2_DISABLE, GX2_ENABLE);
    GX2SetBlendControl(GX2_RENDER_TARGET_0,
        GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD,
        GX2_DISABLE,
        GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD);
    GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, GX2_DISABLE, GX2_DISABLE);
}

void drawTriangle(const ShaderResource& shader,
                  TriangleBuffers& buffers,
                  float clearR,
                  float clearG,
                  float clearB) {
    WHBGfxClearColor(clearR, clearG, clearB, 1.0f);
    if (shader.usesFetchShader) {
        GX2SetFetchShader(&shader.group.fetchShader);
    }
    GX2SetVertexShader(shader.group.vertexShader);
    GX2SetPixelShader(shader.group.pixelShader);
    if (shader.usesAttributeBuffers) {
        GX2RSetAttributeBuffer(&buffers.positions, 0, buffers.positions.elemSize, 0);
        GX2RSetAttributeBuffer(&buffers.colors, 1, buffers.colors.elemSize, 0);
    }
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 3, 0, 1);
}

// ── DEPTH EXPERIMENT ────────────────────────────────────────────────────────────
// Decisive on-hardware test for whether the GX2 depth buffer + depth test work in
// this binary. Draws a small RED triangle (near, z=0.25) FIRST, then a large GREEN
// triangle (far, z=0.75) that fully contains it, drawn SECOND.
//   • depthEnabled + working depth  -> far GREEN fails LEQUAL where near already
//     wrote z=0.25, so the RED triangle stays visible on top of the GREEN one.
//   • depthEnabled but corrupts pass -> black screen (the historical symptom).
//   • depthEnabled ignored / depth off -> GREEN (drawn last) covers RED entirely.
// Caller renders TV with depth ON and DRC with depth OFF, so one run distinguishes
// all three outcomes side by side.
void renderDepthTest(const ShaderResource& shader,
                     TriangleBuffers& nearTri,
                     TriangleBuffers& farTri,
                     GX2ColorBuffer* color,
                     GX2DepthBuffer* depth,
                     GX2ContextState* ctx,
                     float clearR, float clearG, float clearB,
                     bool depthEnabled) {
    WHBGfxClearColor(clearR, clearG, clearB, 1.0f);

    const bool useDepth = depthEnabled && depth && depth->surface.image;
    if (useDepth) {
        GX2ClearDepthStencilEx(depth, 1.0f, 0, GX2_CLEAR_FLAGS_DEPTH);
        // Both clears clobber context/target state — re-assert the full render
        // target set (colour + depth + viewport + scissor) before drawing.
        if (ctx) {
            GX2SetContextState(ctx);
        }
        GX2SetColorBuffer(color, GX2_RENDER_TARGET_0);
        GX2SetDepthBuffer(depth);
        GX2SetViewport(0.0f, 0.0f,
                       static_cast<float>(color->surface.width),
                       static_cast<float>(color->surface.height),
                       0.0f, 1.0f);
        GX2SetScissor(0, 0, color->surface.width, color->surface.height);
        GX2SetDepthOnlyControl(GX2_ENABLE, GX2_ENABLE, GX2_COMPARE_FUNC_LEQUAL);
    } else {
        GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
    }
    GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, GX2_DISABLE, GX2_DISABLE);

    if (shader.usesFetchShader) {
        GX2SetFetchShader(&shader.group.fetchShader);
    }
    GX2SetVertexShader(shader.group.vertexShader);
    GX2SetPixelShader(shader.group.pixelShader);

    // NEAR (red, z=0.25) first.
    GX2RSetAttributeBuffer(&nearTri.positions, 0, nearTri.positions.elemSize, 0);
    GX2RSetAttributeBuffer(&nearTri.colors, 1, nearTri.colors.elemSize, 0);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 3, 0, 1);

    // FAR (green, z=0.75) second — should be occluded where it overlaps NEAR iff
    // depth works.
    GX2RSetAttributeBuffer(&farTri.positions, 0, farTri.positions.elemSize, 0);
    GX2RSetAttributeBuffer(&farTri.colors, 1, farTri.colors.elemSize, 0);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 3, 0, 1);
}

} // namespace

int main(int, char**) {
    WHBProcInit();
    WHBLogCafeInit();
    gLog.open();
    gLog.print("GX2Hello: startup");
    gLog.print("GX2Hello: build=%s", OPENBR_GX2_HELLO_SHADER_BUILD_ID);
    gLog.print("GX2Hello: diagnostic-build=%s", kDiagnosticBuildTag);
    gLog.print("GX2Hello: diagnostic path = upstream CafeGLSL WHBGfx triangle loop, fallback to GFD mesh.gsh");
    gLog.print("GX2Hello: draw state = WHBGfxClearColor + fetch/VS/PS/VBO + GX2DrawEx + WHBGfxFinishRender only");

    VPADInit();

    if (!WHBGfxInit()) {
        gLog.print("GX2Hello: WHBGfxInit failed");
        gLog.close();
        WHBProcShutdown();
        return -1;
    }
    gLog.print("GX2Hello: WHBGfxInit OK");
    logFileProbe("glslcompiler-content", "/vol/content/glslcompiler.rpl");
    logFileProbe("glslcompiler-code", "/vol/code/glslcompiler.rpl");
    logFileProbe("glslcompiler-sd", "/vol/external01/wiiu/libs/glslcompiler.rpl");
    logFileProbe("glslcompiler-relative", "glslcompiler.rpl");
    ensureCafeGLSLOnSd();
    logFileProbe("glslcompiler-sd-after-install", "/vol/external01/wiiu/libs/glslcompiler.rpl");

    ShaderResource shader;
    TriangleBuffers buffersNear;
    TriangleBuffers buffersFar;

    // NEAR: small RED triangle at z=0.25 (closer to camera).
    const float positionsNear[12] = {
        -0.35f, -0.35f, 0.25f, 1.0f,
         0.00f,  0.45f, 0.25f, 1.0f,
         0.35f, -0.35f, 0.25f, 1.0f,
    };
    const float colorsNear[12] = {
        1.0f, 0.15f, 0.15f, 1.0f,
        1.0f, 0.15f, 0.15f, 1.0f,
        1.0f, 0.15f, 0.15f, 1.0f,
    };
    // FAR: large GREEN triangle at z=0.75 (farther). Fully contains NEAR, so if
    // depth works the small RED triangle punches through the GREEN one.
    const float positionsFar[12] = {
        -0.75f, -0.60f, 0.75f, 1.0f,
         0.00f,  0.80f, 0.75f, 1.0f,
         0.75f, -0.60f, 0.75f, 1.0f,
    };
    const float colorsFar[12] = {
        0.15f, 1.0f, 0.25f, 1.0f,
        0.15f, 1.0f, 0.25f, 1.0f,
        0.15f, 1.0f, 0.25f, 1.0f,
    };

    bool ok = false;
    if (compileRuntimeShader(shader)) {
        ok = true;
        gLog.print("GX2Hello: using CafeGLSL runtime shader path");
    } else {
        gLog.print("GX2Hello: CafeGLSL paths unavailable/failed, falling back to embedded GFD");
        if (loadEmbeddedShader(shader)) {
            ok = true;
        } else {
            gLog.print("GX2Hello: embedded GFD failed, falling back to file GFD");
            ok = loadShader(shader);
        }
    }
    if (ok && shader.usesAttributeBuffers) {
        ok = ok && createVertexBuffer(buffersNear.positions, 4 * sizeof(float), 3,
                                      positionsNear, "near position buffer");
        ok = ok && createVertexBuffer(buffersNear.colors, 4 * sizeof(float), 3,
                                      colorsNear, "near color buffer");
        ok = ok && createVertexBuffer(buffersFar.positions, 4 * sizeof(float), 3,
                                      positionsFar, "far position buffer");
        ok = ok && createVertexBuffer(buffersFar.colors, 4 * sizeof(float), 3,
                                      colorsFar, "far color buffer");
    } else if (ok) {
        gLog.print("GX2Hello: vertex buffers skipped for drawPath=%s", shader.drawPath);
    }
    gLog.print("GX2Hello: active drawPath=%s usesFetchShader=%d usesAttributeBuffers=%d ok=%d",
               shader.drawPath,
               shader.usesFetchShader ? 1 : 0,
               shader.usesAttributeBuffers ? 1 : 0,
               ok ? 1 : 0);

    if (!ok) {
        gLog.print("GX2Hello: initialization failed, falling back to clear-only loop");
    }

    GX2ColorBuffer* tvColor = WHBGfxGetTVColourBuffer();
    GX2ColorBuffer* drcColor = WHBGfxGetDRCColourBuffer();
    GX2DepthBuffer* tvDepth = WHBGfxGetTVDepthBuffer();
    GX2DepthBuffer* drcDepth = WHBGfxGetDRCDepthBuffer();
    GX2ContextState* tvCtx = WHBGfxGetTVContextState();
    GX2ContextState* drcCtx = WHBGfxGetDRCContextState();
    gLog.print("GX2Hello: TV color buffer=%p size=%ux%u image=%p",
               tvColor,
               tvColor ? tvColor->surface.width : 0u,
               tvColor ? tvColor->surface.height : 0u,
               tvColor ? tvColor->surface.image : nullptr);
    gLog.print("GX2Hello: TV depth buffer=%p image=%p size=%ux%u fmt=%u tile=%u hiZ=%p imgSize=%u align=%u",
               tvDepth,
               tvDepth ? tvDepth->surface.image : nullptr,
               tvDepth ? tvDepth->surface.width : 0u,
               tvDepth ? tvDepth->surface.height : 0u,
               tvDepth ? static_cast<unsigned>(tvDepth->surface.format) : 0u,
               tvDepth ? static_cast<unsigned>(tvDepth->surface.tileMode) : 0u,
               tvDepth ? tvDepth->hiZPtr : nullptr,
               tvDepth ? tvDepth->surface.imageSize : 0u,
               tvDepth ? tvDepth->surface.alignment : 0u);
    gLog.print("GX2Hello: DRC color buffer=%p size=%ux%u image=%p",
               drcColor,
               drcColor ? drcColor->surface.width : 0u,
               drcColor ? drcColor->surface.height : 0u,
               drcColor ? drcColor->surface.image : nullptr);
    gLog.print("GX2Hello: DRC depth buffer=%p", drcDepth);

    uint32_t frame = 0;
    bool running = true;
    while (running && WHBProcIsRunning()) {
        VPADStatus status{};
        VPADReadError readError = VPAD_READ_SUCCESS;
        const int32_t samples = VPADRead(VPAD_CHAN_0, &status, 1, &readError);
        if (samples > 0 && (status.trigger & (VPAD_BUTTON_PLUS | VPAD_BUTTON_HOME))) {
            gLog.print("GX2Hello: exit requested buttons=0x%08x frame=%u", status.trigger, frame);
            running = false;
        }

        if (frame < 5 || (frame % 60u) == 0u) {
            gLog.print("GX2Hello: frame=%u vpadSamples=%d vpadErr=%d ok=%d",
                       frame, samples, static_cast<int>(readError), ok ? 1 : 0);
        }

        WHBGfxBeginRender();

        // TV = depth test ON. Outcomes:
        //   small RED triangle on top of GREEN -> depth WORKS (red punches through far green)
        //   black screen                       -> enabling depth CORRUPTS the pass (historical bug)
        //   all GREEN (same as GamePad)        -> depth test IGNORED
        WHBGfxBeginRenderTV();
        if (ok && shader.usesAttributeBuffers) {
            renderDepthTest(shader, buffersNear, buffersFar,
                            tvColor, tvDepth, tvCtx,
                            0.05f, 0.05f, 0.30f, /*depthEnabled=*/true);
        } else {
            WHBGfxClearColor(1.0f, 0.0f, 0.0f, 1.0f);
        }
        WHBGfxFinishRenderTV();

        // GamePad = depth test OFF (control). Far green is drawn last with no depth,
        // so it should ALWAYS fully cover the near red -> expect ALL GREEN here.
        WHBGfxBeginRenderDRC();
        if (ok && shader.usesAttributeBuffers) {
            renderDepthTest(shader, buffersNear, buffersFar,
                            drcColor, drcDepth, drcCtx,
                            0.05f, 0.05f, 0.30f, /*depthEnabled=*/false);
        } else {
            WHBGfxClearColor(0.0f, 1.0f, 0.0f, 1.0f);
        }
        WHBGfxFinishRenderDRC();

        WHBGfxFinishRender();
        ++frame;
    }

    gLog.print("GX2Hello: shutdown frame=%u", frame);
    buffersNear.destroy();
    buffersFar.destroy();
    shader.destroy();
    if (s_glslCompilerModule != nullptr) {
        GLSL_Shutdown();
    }
    WHBGfxShutdown();
    VPADShutdown();
    gLog.close();
    WHBProcShutdown();
    return 0;
}
