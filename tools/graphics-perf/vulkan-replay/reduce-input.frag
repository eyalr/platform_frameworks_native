#version 450
layout(binding = 0) uniform sampler2D currentInput;
layout(binding = 1) uniform sampler2D copiedPriorInput;
layout(push_constant) uniform Bounds { ivec2 inputSize; };
layout(location = 0) out vec4 outColor;
void main() {
    ivec2 first = ivec2(gl_FragCoord.xy) * 4;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            ivec2 texel = min(first + ivec2(x, y), inputSize - 1);
            vec4 current = texelFetch(currentInput, texel, 0);
            vec4 prior = texelFetch(copiedPriorInput, texel, 0);
            if (current != prior) {
                outColor = vec4(0.0, 0.0, 0.0, 1.0);
                return;
            }
        }
    }
    outColor = vec4(1.0);
}
