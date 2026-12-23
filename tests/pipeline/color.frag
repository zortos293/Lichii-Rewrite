#version 450

layout(push_constant) uniform Color { uint green; } value;
layout(location = 0) out vec4 color;

void main() {
#ifdef BLUE
    color = vec4(0, value.green, 1, 1);
#else
    color = vec4(1, value.green, 0, 1);
#endif
}
