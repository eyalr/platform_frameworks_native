#version 450
#ifndef BASELINE
#extension GL_KHR_shader_subgroup_basic : require
#extension GL_KHR_shader_subgroup_quad : require
#extension GL_EXT_shader_quad_control : require
layout(full_quads) in;
#endif
layout(binding = 0) uniform sampler2D sourceImage;
layout(push_constant) uniform Geometry {
    vec4 sourceBounds;
    vec2 inverseSourceSize;
    float inverseScale;
    float radius;
    uint axis;  // 0 for horizontal padding, 1 for vertical padding.
};
layout(location = 0) out vec4 outColor;

const vec2 offsets[8] = vec2[8](
    vec2(0.0, 0.0),
    vec2(1.0, 0.0),
    vec2(0.623489802,  0.781831482),
    vec2(-0.222520934,  0.974927912),
    vec2(-0.900968868,  0.433883739),
    vec2(0.900968868, -0.433883739),
    vec2(-0.222520934, -0.974927912),
    vec2(-0.623489802, -0.781831482)
);
vec3 child(vec2 xy, int tap) {
    vec2 coord = clamp((xy + offsets[tap] * radius) * inverseScale,
                      sourceBounds.xy, sourceBounds.zw);
    return textureLod(sourceImage, coord * inverseSourceSize, 0.0).rgb;
}

void main() {
    vec2 xy = gl_FragCoord.xy;
    precise vec3 c;
#ifndef BASELINE
    float pixel = xy[axis];
    uint laneBit = axis == 0u ? 1u : 2u;
    bool first = (gl_SubgroupInvocationID & laneBit) == 0u;
    float quadMinimum = pixel - (first ? 0.0 : 1.0);
    // Radius bounds each tap's excursion. One extra source texel covers rounding.
    bool saturated = (quadMinimum - radius) * inverseScale >= sourceBounds[axis + 2u] + 1.0;
    if (saturated) {
        int start = first ? 0 : 4;
        vec3 tap0 = child(xy, start);
        vec3 tap1 = child(xy, start + 1);
        vec3 tap2 = child(xy, start + 2);
        vec3 tap3 = child(xy, start + 3);
        vec3 peer0, peer1, peer2, peer3;
        if (axis == 0u) {
            peer0 = subgroupQuadSwapHorizontal(tap0);
            peer1 = subgroupQuadSwapHorizontal(tap1);
            peer2 = subgroupQuadSwapHorizontal(tap2);
            peer3 = subgroupQuadSwapHorizontal(tap3);
        } else {
            peer0 = subgroupQuadSwapVertical(tap0);
            peer1 = subgroupQuadSwapVertical(tap1);
            peer2 = subgroupQuadSwapVertical(tap2);
            peer3 = subgroupQuadSwapVertical(tap3);
        }
        c = first ? tap0 : peer0;
        c += first ? tap1 : peer1;
        c += first ? tap2 : peer2;
        c += first ? tap3 : peer3;
        c += first ? peer0 : tap0;
        c += first ? peer1 : tap1;
        c += first ? peer2 : tap2;
        c += first ? peer3 : tap3;
    } else
#endif
    {
        c = child(xy, 0);
        c += child(xy, 1);
        c += child(xy, 2);
        c += child(xy, 3);
        c += child(xy, 4);
        c += child(xy, 5);
        c += child(xy, 6);
        c += child(xy, 7);
    }
    outColor = vec4(c * 0.125, 1.0);
}
