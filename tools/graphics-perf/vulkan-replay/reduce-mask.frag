#version 450
layout(binding = 0) uniform sampler2D inputMask;
layout(push_constant) uniform Bounds { ivec2 inputSize; };
layout(location = 0) out vec4 outColor;
void main() {
    ivec2 first = ivec2(gl_FragCoord.xy) * 4;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            ivec2 texel = min(first + ivec2(x, y), inputSize - 1);
            if (texelFetch(inputMask, texel, 0).r != 1.0) {
                outColor = vec4(0.0, 0.0, 0.0, 1.0);
                return;
            }
        }
    }
    outColor = vec4(1.0);
}
