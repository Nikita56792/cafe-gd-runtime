/* ui.frag — GX2 pixel shader for 2D screen-space UI elements
 *
 * Compiled by latte-assembler to ui.gsh (GFD binary).
 * The runtime always binds either the requested texture or a white fallback,
 * so sampling preserves both textured and solid-colour rectangles.
 */
#version 330 core
precision highp float;

uniform sampler2D uTexture;

in vec2 vUV;
in vec4 vColor;

out vec4 FragColor;

void main() {
    FragColor = texture(uTexture, vUV) * vColor;
}
