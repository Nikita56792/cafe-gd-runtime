/*
Copyright 2023 CafeGLSL developers

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the “Software”), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is furnished
to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED “AS IS”, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

#pragma once

#include <stdint.h>

#if defined(__WUT__) || defined(__WIIU__)
#include <coreinit/debug.h>
#include <coreinit/dynload.h>
#include <gx2/shaders.h>

#define GLSL_COMPILER_CAFE_RPL
#endif

#ifdef GLSL_COMPILER_CAFE_RPL
inline OSDynLoad_Module s_glslCompilerModule = nullptr;
#endif

enum GLSL_COMPILER_FLAG {
    GLSL_COMPILER_FLAG_NONE = 0,
    GLSL_COMPILER_FLAG_GENERATE_DISASSEMBLY = 1 << 0,
};

inline GX2VertexShader* (*GLSL_CompileVertexShader)(const char* shaderSource,
                                                    char* infoLogOut,
                                                    int infoLogMaxLength,
                                                    GLSL_COMPILER_FLAG flags);
inline GX2PixelShader* (*GLSL_CompilePixelShader)(const char* shaderSource,
                                                  char* infoLogOut,
                                                  int infoLogMaxLength,
                                                  GLSL_COMPILER_FLAG flags);
inline void (*GLSL_FreeVertexShader)(GX2VertexShader* shader);
inline void (*GLSL_FreePixelShader)(GX2PixelShader* shader);
inline void (*__GLSL_DestroyGLSLCompiler)();

#ifndef GLSL_COMPILER_CAFE_RPL
extern "C" {
void InitGLSLCompiler();
void DestroyGLSLCompiler();
GX2VertexShader* CompileVertexShader(const char* shaderSource,
                                     char* infoLogOut,
                                     int infoLogMaxLength,
                                     GLSL_COMPILER_FLAG flags);
GX2PixelShader* CompilePixelShader(const char* shaderSource,
                                   char* infoLogOut,
                                   int infoLogMaxLength,
                                   GLSL_COMPILER_FLAG flags);
void FreeVertexShader(GX2VertexShader* shader);
void FreePixelShader(GX2PixelShader* shader);
}
#endif

static inline bool GLSL_Init() {
    void (*initCompiler)() = nullptr;
#if defined(__WUT__) || defined(__WIIU__)
    if (s_glslCompilerModule != nullptr) {
        return false;
    }
    OSDynLoad_Error r = OSDynLoad_Acquire("glslcompiler", &s_glslCompilerModule);
    if (r != OS_DYNLOAD_OK) {
        r = OSDynLoad_Acquire("~/wiiu/libs/glslcompiler.rpl", &s_glslCompilerModule);
    }
    if (r != OS_DYNLOAD_OK) {
        r = OSDynLoad_Acquire("/vol/external01/wiiu/libs/glslcompiler.rpl", &s_glslCompilerModule);
    }
    if (r != OS_DYNLOAD_OK) {
        r = OSDynLoad_Acquire("/vol/content/glslcompiler.rpl", &s_glslCompilerModule);
    }
    if (r != OS_DYNLOAD_OK) {
        r = OSDynLoad_Acquire("/vol/content/content/glslcompiler.rpl", &s_glslCompilerModule);
    }
    if (r != OS_DYNLOAD_OK) {
        r = OSDynLoad_Acquire("glslcompiler.rpl", &s_glslCompilerModule);
    }
    if (r != OS_DYNLOAD_OK) {
        r = OSDynLoad_Acquire("./glslcompiler.rpl", &s_glslCompilerModule);
    }
    if (r != OS_DYNLOAD_OK) {
        OSReport("glslcompiler.rpl not found\n");
        return false;
    }
    OSDynLoad_FindExport(s_glslCompilerModule, OS_DYNLOAD_EXPORT_FUNC,
                         "InitGLSLCompiler", (void**)&initCompiler);
    OSDynLoad_FindExport(s_glslCompilerModule, OS_DYNLOAD_EXPORT_FUNC,
                         "CompileVertexShader", (void**)&GLSL_CompileVertexShader);
    OSDynLoad_FindExport(s_glslCompilerModule, OS_DYNLOAD_EXPORT_FUNC,
                         "CompilePixelShader", (void**)&GLSL_CompilePixelShader);
    OSDynLoad_FindExport(s_glslCompilerModule, OS_DYNLOAD_EXPORT_FUNC,
                         "FreeVertexShader", (void**)&GLSL_FreeVertexShader);
    OSDynLoad_FindExport(s_glslCompilerModule, OS_DYNLOAD_EXPORT_FUNC,
                         "FreePixelShader", (void**)&GLSL_FreePixelShader);
    OSDynLoad_FindExport(s_glslCompilerModule, OS_DYNLOAD_EXPORT_FUNC,
                         "DestroyGLSLCompiler", (void**)&__GLSL_DestroyGLSLCompiler);
#else
    initCompiler = InitGLSLCompiler;
    GLSL_CompileVertexShader = CompileVertexShader;
    GLSL_CompilePixelShader = CompilePixelShader;
    GLSL_FreeVertexShader = FreeVertexShader;
    GLSL_FreePixelShader = FreePixelShader;
    __GLSL_DestroyGLSLCompiler = DestroyGLSLCompiler;
#endif
    if (!initCompiler || !GLSL_CompileVertexShader || !GLSL_CompilePixelShader ||
        !GLSL_FreeVertexShader || !GLSL_FreePixelShader || !__GLSL_DestroyGLSLCompiler) {
        return false;
    }
    initCompiler();
    return true;
}

static inline bool GLSL_Shutdown() {
#ifdef GLSL_COMPILER_CAFE_RPL
    if (s_glslCompilerModule == nullptr) {
        return false;
    }
    __GLSL_DestroyGLSLCompiler();
    OSDynLoad_Release(s_glslCompilerModule);
    s_glslCompilerModule = nullptr;
#else
    __GLSL_DestroyGLSLCompiler();
#endif
    return true;
}
