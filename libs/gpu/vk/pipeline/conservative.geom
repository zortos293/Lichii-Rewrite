#version 460
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

layout(triangles, invocations = 4) in;
layout(triangle_strip, max_vertices = 64) out;

in gl_PerVertex {
    vec4 gl_Position;
} gl_in[];
out gl_PerVertex {
    vec4 gl_Position;
};
layout(location = 0) in vec4 uv[];
layout(location = 1) in vec4 color[];
layout(location = 0) out vec4 outUV;
layout(location = 1) flat out vec4 outColor;
layout(set = 2, binding = 0, std430) buffer Status {
    uint error;
};

layout(constant_id = 0) const int scaleX = 256;
layout(constant_id = 1) const int scaleY = 256;
layout(constant_id = 2) const int quarters = 0;
layout(constant_id = 3) const int width = 1;
layout(constant_id = 4) const int height = 1;
layout(constant_id = 5) const int provoking = 0;
vec4 viewport;
const int unit = 65536, halfUnit = 32768;

int64_t floorDiv(int64_t a, int64_t b) {
    return a < 0 ? -((-a + b - 1) / b) : a / b;
}

int64_t cross2(ivec2 a, ivec2 b) {
    return int64_t(a.x) * b.y - int64_t(a.y) * b.x;
}

void vertexAt(int x, int y) {
    gl_Position = vec4((vec2(x, y) - viewport.xy) * 2.0 / viewport.zw - 1.0, gl_in[0].gl_Position.z, 1);
    outUV = uv[0];
    outColor = color[provoking];
    EmitVertex();
}

void main() {
    viewport = vec4(0, height, width, -height);
    ivec2 p[3];
    ivec2 scale = ivec2(scaleX, scaleY);
    for (int i = 0; i < 3; i++) {
        vec4 v = gl_in[i].gl_Position;
        if (any(isnan(v)) || any(isinf(v)) || v.w != 1.0 || any(greaterThan(abs(v.xy), vec2(1))) || v.z < 0 ||
            v.z > 1) {
            atomicOr(error, 1u);
            return;
        }
        if (v.z != gl_in[0].gl_Position.z) {
            atomicOr(error, 2u);
            return;
        }
        if (any(isnan(uv[i])) || any(isinf(uv[i])) ||
            any(notEqual(floatBitsToUint(uv[i]), floatBitsToUint(uv[0])))) {
            atomicOr(error, 4u);
            return;
        }
        precise vec2 offset = v.xy * (viewport.zw * 0.5) * vec2(scale);
        p[i] = ivec2(abs(viewport.zw)) * halfUnit + ivec2(roundEven(offset)) * (ivec2(unit) / scale);
    }
    int64_t area = cross2(p[1] - p[0], p[2] - p[0]);
    if (area == 0) {
        atomicOr(error, 8u);
        return;
    }
    int radius = halfUnit + quarters * (unit / 4);
    ivec2 lo = min(p[0], min(p[1], p[2])) - ivec2(radius + halfUnit);
    ivec2 hi = max(p[0], max(p[1], p[2])) + ivec2(radius - halfUnit);
    lo = max(ivec2(0), lo + ivec2(unit - 1)) / unit;
    hi = min(ivec2(abs(viewport.zw)) - ivec2(1), hi / unit);
    for (int y = lo.y + gl_InvocationID; y <= hi.y; y += 4) {
        int64_t left = lo.x, right = hi.x;
        for (int e = 0; e < 3; e++) {
            ivec2 d = (p[(e + 1) % 3] - p[e]) * (area < 0 ? -1 : 1);
            int64_t a = -int64_t(d.y) * unit;
            int64_t b = cross2(d, ivec2(halfUnit, y * unit + halfUnit) - p[e]) +
                        int64_t(radius) * (abs(d.x) + abs(d.y));
            if (a > 0)
                left = max(left, -floorDiv(b, a));
            else if (a < 0)
                right = min(right, floorDiv(b, -a));
            else if (b < 0)
                right = -1;
        }
        if (left > right)
            continue;
        vertexAt(int(left), y);
        vertexAt(int(left), y + 1);
        vertexAt(int(right) + 1, y);
        vertexAt(int(right) + 1, y + 1);
        EndPrimitive();
    }
}
