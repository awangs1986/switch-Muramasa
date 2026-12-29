#version 450
layout(std430, binding=0) readonly buffer Arrow {
    uvec2 origin;
    uint mask[];
};
layout(location=0) out vec4 color;
void main() {
    uvec2 p = uvec2(gl_FragCoord.xy) - origin;
    if (p.x>=16u || p.y>=16u) discard;
    uint v = mask[p.y*16u + p.x];
    if (v == 0u) discard;
    color = vec4(vec3(v == 2u ? 1.0 : 0.0), 1.0);
}
