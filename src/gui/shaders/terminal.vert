#version 440
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 texcoord;
layout(location = 2) in vec4 foreground;
layout(location = 3) in vec4 background;
layout(location = 0) out vec2 uv;
layout(location = 1) out vec4 fg;
layout(location = 2) out vec4 bg;
layout(std140, binding = 0) uniform Matrix { mat4 projection; };
void main() {
    gl_Position = projection * vec4(position, 0.0, 1.0);
    uv = texcoord; fg = foreground; bg = background;
}
