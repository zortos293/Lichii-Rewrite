#version 450

layout(location = 0) in vec4 position;
layout(location = 1) in vec4 uv;
layout(location = 2) in vec4 tint;
layout(location = 0) out vec4 color;

void main() {
    gl_Position = position;
    color = tint * vec4(uv.xy, 1, uv.w);
}
