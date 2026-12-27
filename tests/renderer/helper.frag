#version 450
#extension GL_EXT_demote_to_helper_invocation : require

layout(location = 0) in vec4 smoothValue;
layout(location = 1) flat in vec4 flatValue;
layout(location = 0) out vec4 pixel;

void main() {
    pixel = helperInvocationEXT() ? smoothValue : flatValue;
}
