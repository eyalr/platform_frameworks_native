#version 450
layout(binding = 0) uniform sampler2D priorInput;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = texelFetch(priorInput, ivec2(gl_FragCoord.xy), 0);
}
