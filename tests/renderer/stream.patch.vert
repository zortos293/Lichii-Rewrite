#version 450

layout(location = 0) in vec4 position;
layout(location = 2) in vec4 tint;
out gl_PerVertex { vec4 gl_Position; };
layout(location = 5) out vec4 color;

void main() {
    gl_Position = position;
    color = tint;
}
