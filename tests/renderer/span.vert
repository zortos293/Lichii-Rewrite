#version 450

layout(location = 0) in vec4 position;
layout(location = 1) in vec4 uv;
layout(location = 2) in vec4 tint;
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) out vec4 smoothValue;
layout(location = 1) out vec4 flatValue;

void main() {
    gl_Position = position;
    smoothValue = uv;
    flatValue = tint;
}
