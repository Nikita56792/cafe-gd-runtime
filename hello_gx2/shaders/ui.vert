#version 330 core

uniform mat4 uMVP;

in vec3 aPosition;
in vec2 aTexCoord0;
in vec4 aColor;

out vec2 vUV;
out vec4 vColor;

void main() {
    gl_Position = uMVP * vec4(aPosition, 1.0);
    vUV = aTexCoord0;
    vColor = aColor;
}
