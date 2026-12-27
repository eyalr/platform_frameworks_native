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
};
layout(location = 0) out vec4 outColor;

vec3 child(vec2 xy) {
    vec2 coord = clamp(xy * inverseScale, sourceBounds.xy, sourceBounds.zw);
    return textureLod(sourceImage, coord * inverseSourceSize, 0.0).rgb;
}

void main() {
    vec2 xy = gl_FragCoord.xy;
    precise vec3 c = child(xy) * 4.0;
#ifdef BASELINE
    c += child(xy + vec2( 0.5,  0.5));
    c += child(xy + vec2( 0.5, -0.5));
    c += child(xy + vec2(-0.5, -0.5));
    c += child(xy + vec2(-0.5,  0.5));
#else
    bool left = (gl_SubgroupInvocationID & 1u) == 0u;
    float inner = left ? 0.5 : -0.5;
    vec3 outerHigh = child(xy + vec2(-inner, 0.5));
    vec3 outerLow = child(xy + vec2(-inner, -0.5));
    vec3 ownShared = child(xy + vec2(inner, -inner));
    vec3 peerShared = subgroupQuadSwapHorizontal(ownShared);
    c += left ? peerShared : outerHigh;
    c += left ? ownShared : outerLow;
    c += left ? outerLow : peerShared;
    c += left ? outerHigh : ownShared;
#endif
    outColor = vec4(c * 0.125, 1.0);
}
