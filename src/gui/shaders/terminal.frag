#version 440
layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 fg;
layout(location = 2) in vec4 bg;
layout(location = 0) out vec4 color;
layout(binding = 1) uniform sampler2D atlas;
void main() { color = mix(bg, fg, texture(atlas, uv).a); }
