// The resolve of a picture in planes of Y'CbCr into RGB (prTextureYcbcrResolve): a whole target, each of whose pixels
// reads its luma sample, filters chroma at the position that the picture's siting gives it, and converts by the
// picture's affine map.

#include "pr/gpu.slang"

struct Arguments {
    float4 rows[3];             // the affine map from luma, Cb, Cr and one to R', G' and B' (prColorYcbcrMatrix)
    float2 chromaScale;         // the chroma texels of a luma texel along each axis
    float2 chromaShift;         // added to a luma position scaled to chroma texels (prColorYcbcrChromaShift)
    uint planes;                // 2 for interleaved chroma, or 3 for a plane of Cb and one of Cr
};
PR_GPU_UNIFORMS(Arguments, arguments);

PR_GPU_TEXTURE(Texture2D<float4>, luma, 0);
PR_GPU_TEXTURE(Texture2D<float4>, chroma, 1);   // Cb and Cr, or Cb alone
PR_GPU_TEXTURE(Texture2D<float4>, chromaR, 2);  // Cr of three planes

[shader("vertex")]
float4 wholeVertex(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}

[shader("fragment")]
float4 resolvePixel(float4 position : SV_Position) : SV_Target {
    float y = luma.Load(int3(int2(position.xy), 0)).r;
    uint width;
    uint height;
    chroma.GetDimensions(width, height);
    float2 uv = (position.xy * arguments.chromaScale + arguments.chromaShift) / float2(width, height);
    float2 c = chroma.SampleLevel(chromaSampler, uv, 0).rg;
    if (arguments.planes == 3)
        c.y = chromaR.SampleLevel(chromaRSampler, uv, 0).r;
    float4 sample = float4(y, c, 1);
    float3 rgb = float3(dot(arguments.rows[0], sample), dot(arguments.rows[1], sample), dot(arguments.rows[2], sample));
    return float4(saturate(rgb), 1);
}
