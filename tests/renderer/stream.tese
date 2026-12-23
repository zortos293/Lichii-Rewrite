#version 450

layout(quads, equal_spacing, cw) in;
in gl_PerVertex { vec4 gl_Position; } gl_in[];
out gl_PerVertex { vec4 gl_Position; };
layout(location = 5) in vec4 tint[];
layout(location = 0) out vec4 color;
layout(set = 3, binding = 0) uniform Expected {
    vec4 outer;
    vec2 inner;
    int points;
} expected;

void main() {
    int start = gl_PatchVerticesIn - 3;
    vec2 corner = gl_in[start].gl_Position.xy;
    vec2 end = vec2(gl_in[start + 1].gl_Position.x, gl_in[start + 2].gl_Position.y);
    gl_Position = vec4(mix(corner, end, gl_TessCoord.xy), 1, 1);
    vec4 outer = vec4(gl_TessLevelOuter[0], gl_TessLevelOuter[1], gl_TessLevelOuter[2], gl_TessLevelOuter[3]);
    vec2 inner = vec2(gl_TessLevelInner[0], gl_TessLevelInner[1]);
    bool match = outer == expected.outer && inner == expected.inner && gl_PatchVerticesIn == expected.points;
    color = match ? tint[start + 2] * vec4(1, 1, gl_PatchVerticesIn == 4 ? 0 : 1, 1) : vec4(1, 0, 0, 1);
}
