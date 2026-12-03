#version 330 core
precision highp float;

uniform sampler2D uTexture;

in vec2 vUV;
in vec4 vColor;

out vec4 FragColor;

void main() {
    FragColor = texture(uTexture, vUV) * vColor;
}
