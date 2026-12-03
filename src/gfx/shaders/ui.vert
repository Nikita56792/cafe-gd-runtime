/* ui.vert — GX2 vertex shader for 2D screen-space UI elements
 *
 * Compiled by latte-assembler to ui.gsh (GFD binary).
 *
 * Screen convention: origin top-left, +X right, +Y down.
 * Converts screen-space pixel coordinates to NDC in-shader so the
 * calling code works with pixel coordinates directly (same contract
 * as the old SDL_RenderGeometry path).
 *
 * Inputs:
 *   attrib 0: aPosition — screen-space XY in pixels  (FLOAT_32_32)
 *   attrib 1: aTexCoord0 — texture UV coords           (FLOAT_32_32)
 *
 * Uniforms:
 *   uScreenSize — vec2(width, height) in pixels  (1280.0, 720.0)
 *   uModulate   — vec4 colour tint
 */
#version 330 core

uniform vec2 uScreenSize;
uniform vec4 uModulate;

in vec2 aPosition;
in vec2 aTexCoord0;

out vec2 vUV;
out vec4 vColor;

void main() {
    /* Map [0, screenSize] → [-1, +1] NDC, flip Y so top-left is (0,0). */
    vec2 ndc;
    ndc.x =  (aPosition.x / uScreenSize.x) * 2.0 - 1.0;
    ndc.y = -((aPosition.y / uScreenSize.y) * 2.0 - 1.0);

    gl_Position = vec4(ndc, 0.0, 1.0);
    vUV   = aTexCoord0;
    vColor = uModulate;
}
