/* mesh.frag — GX2 pixel shader for 3D scene mesh rendering
 *
 * Compiled by latte-assembler at build time to mesh.gsh (GFD binary).
 * The runtime always binds either the real texture or a 1x1 white fallback, so
 * sampling preserves both textured materials and vertex-colour-only geometry.
 *
 * Alpha discard at 1/255 avoids invisible fragments consuming depth writes.
 */
#version 330 core
precision highp float;

uniform sampler2D uTexture;

in vec2 vUV;
in vec4 vColor;

out vec4 FragColor;

void main() {
    vec4 colour = texture(uTexture, vUV) * vColor;

    /* Discard fully transparent fragments — keeps depth buffer clean and
       avoids Z-fighting artefacts on transparent surfaces sorted into the
       opaque pass by mistake.  Threshold matches 1.0/255.0. */
    if (colour.a < 0.004) {
        discard;
    }

    FragColor = colour;
}
