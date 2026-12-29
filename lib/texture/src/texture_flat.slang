// The copy of a picture that a flat texture holds when it is not its texture (prTextureFlatsTake): a region of the
// texture's first level resampled onto a whole target, each texel premultiplied (or made opaque) before it is filtered,
// and then limited in brightness.

#include "pr/gpu.slang"

struct Arguments {
    float4 region;              // in texels of the source
    float4 texels;              // the texels of the source that taps read: its region rounded out, within the texture
    float2 scale;               // texels of the source a texel of the target
    float limit;                // prColorLimit's limit, or zero
    uint alpha;                 // the source's PrTextureAlpha
};
PR_GPU_UNIFORMS(Arguments, arguments);

PR_GPU_TEXTURE(Texture2D<float4>, source, 0);

[shader("vertex")]
float4 wholeVertex(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}

float4 texel(int2 at) {
    at = clamp(at, int2(arguments.texels.xy), int2(arguments.texels.zw) - 1);
    float4 c = source.Load(int3(at, 0));
    if (arguments.alpha == 0)
        c.a = 1;
    else if (arguments.alpha == 1)
        c.rgb *= c.a;
    return c;
}

float copysignOf(float m, float s) {
    return s < 0 ? -m : m;
}

float linearOf(float c) {
    float m = abs(c);
    return copysignOf(m <= 0.04045 ? m / 12.92 : pow((m + 0.055) / 1.055, 2.4), c);
}

float encodedOf(float c) {
    float m = abs(c);
    return copysignOf(m <= 0.0031308 ? m * 12.92 : 1.055 * pow(m, 1 / 2.4) - 0.055, c);
}

// A premultiplied color scaled down to `limit` in linear light where its brightest channel passes it (prColorLimit).
float4 limited(float4 c, float limit) {
    if (!(limit > 0) || !(c.a > 0))
        return c;
    float3 s = c.rgb / c.a;
    float3 light = float3(linearOf(s.r), linearOf(s.g), linearOf(s.b));
    float largest = max(light.r, max(light.g, light.b));
    if (!(largest > limit))
        return c;
    light *= limit / largest;
    return float4(float3(encodedOf(light.r), encodedOf(light.g), encodedOf(light.b)) * c.a, c.a);
}

// The source bilinearly at the target texel's center, from premultiplied texels: one texel exactly where the centers of
// the two meet, as a copy of whole texels does.
[shader("fragment")]
float4 copyPixel(float4 position : SV_Position) : SV_Target {
    float2 at = arguments.region.xy + position.xy * arguments.scale - 0.5;
    float2 first = floor(at);
    float2 t = at - first;
    int2 i = int2(first);
    float4 upper = lerp(texel(i), texel(i + int2(1, 0)), t.x);
    float4 lower = lerp(texel(i + int2(0, 1)), texel(i + int2(1, 1)), t.x);
    return limited(lerp(upper, lower, t.y), arguments.limit);
}
