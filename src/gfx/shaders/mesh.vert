/* mesh.vert — GX2 vertex shader for 3D scene mesh rendering
 *
 * Compiled by latte-assembler at build time to mesh.gsh (GFD binary).
 * Target: Wii U GPU7 (AMD TeraScale / VLIW architecture).
 *
 * Inputs (bound by fetch shader attribute layout):
 *   attrib 0: aPosition  — model-space XYZ  (FLOAT_32_32_32)
 *   attrib 1: aTexCoord0 — texture UV       (FLOAT_32_32)
 *   attrib 2: aColor     — RGBA8 vertex color (UNORM_8_8_8_8)
 *   attrib 3: aNormal    — model-space XYZ  (FLOAT_32_32_32)
 *
 * Uniforms (vertex uniform regs):
 *   uMVP       — column-major 4x4 model-view-projection matrix
 *   uModulate  — vec4 modulate tint, applied to vertex color
 */
#version 330 core

uniform mat4 uMVP;
uniform vec4 uModulate;

in vec3 aPosition;
in vec2 aTexCoord0;
in vec4 aColor;   /* RGBA8 from GX2_ATTRIB_FORMAT_UNORM_8_8_8_8, arrives normalised [0,1] */
in vec3 aNormal;  /* reserved for future lighting; not used in pixel shader yet */

out vec2 vUV;
out vec4 vColor;

void main() {
    gl_Position = uMVP * vec4(aPosition, 1.0);
    vUV    = aTexCoord0;
    vColor = aColor * uModulate;
}
