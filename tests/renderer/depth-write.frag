#version 450

layout(location = 0) in vec4 smoothValue;
layout(location = 1) flat in vec4 flatValue;
layout(location = 0) out vec4 pixel;

void main() {
    gl_FragDepth = smoothValue.z;
    pixel = flatValue + smoothValue;
}
