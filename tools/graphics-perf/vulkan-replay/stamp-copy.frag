#version 450
layout(binding = 0) uniform sampler2D stamp;
layout(push_constant) uniform CopyGeometry {
    ivec2 stampEdge;
};
layout(location = 0) out vec4 outColor;

void main() {
    outColor = texelFetch(stamp, min(ivec2(gl_FragCoord.xy), stampEdge), 0);
}
