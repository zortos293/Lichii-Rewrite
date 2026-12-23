#version 450

layout(triangles, equal_spacing, cw, point_mode) in;
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) out vec4 color;

void main() {
    gl_Position = vec4(gl_TessCoord, 1);
    color = vec4(1);
}
