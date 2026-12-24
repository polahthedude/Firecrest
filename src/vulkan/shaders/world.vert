#version 450
// The Vulkan twin of kWorldVertexBody in src/render/world_renderer.cpp (the terrain). Every uniform of the program is in the block; the fragment shader declares the same.
layout(location = 0) in vec4 aPos;    // x, y, z inside the section (1/1024 block), and u (1/1024 of a texture repeat)
layout(location = 1) in vec2 aExtra;  // v, and the texture layer | the low 4 bits of the sky light << 12 (a signed short: see PackedVertex)
layout(location = 2) in vec4 aColor;  // the tint times the shade, and (as a byte) the top 2 bits of the sky light | the block light << 2
layout(location = 4) in vec3 aSectionOffset;  // when drawing many sections in one call: where the section's corner is (one per command)
layout(std140, set = 0, binding = 0) uniform Block {
    mat4 uViewProj;
    vec3 uOffset;
    float uInstanced;
    vec3 uFogColor;
    vec2 uFogRange;
    vec2 uEnvFog;
    float uAlphaCut;
    float uGamma;
    vec3 uHeldOrigin;
    float uHeldOn;
} u;
layout(location = 0) out vec2 vUv;
layout(location = 1) flat out float vLayer;
layout(location = 2) flat out float vFace;
layout(location = 3) out vec3 vTint;
layout(location = 4) out vec2 vLight;
layout(location = 5) out vec3 vPos;
layout(location = 6) out float vDist;
void main() {
    vFace = 0.0;  // (not kept in the vertex: the carried light takes the face from screen derivatives)
    vec3 p = aPos.xyz * (1.0 / 1024.0) + (u.uInstanced > 0.5 ? aSectionOffset : u.uOffset);
    gl_Position = u.uViewProj * vec4(p, 1.0);
    gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;
    float extra = aExtra.y < 0.0 ? aExtra.y + 65536.0 : aExtra.y;
    float high = floor(aColor.a * 255.0 + 0.5);
    vUv = vec2(aPos.w, aExtra.x) * (1.0 / 1024.0);
    vLayer = mod(extra, 4096.0);
    vTint = aColor.rgb;
    vLight = vec2(floor(extra / 4096.0) + mod(high, 4.0) * 16.0, floor(high / 4.0)) * (1.0 / 60.0);
    vPos = p;
    vDist = length(p);
}
