// A cube of one meter, whose corners come from the vertex's number, in the view that the push data's transform gives.

#include "pr/gpu.slang"

struct Push {
    float4 rows[4];     // the transform from the cube's space to clip space, by row
};
PR_GPU_PUSH(Push, push);

struct VertexOut {
    float4 position : SV_Position;
    float3 color : COLOR;
};

[shader("vertex")]
VertexOut cubeVertex(uint id : SV_VertexID) {
    // Each face is two triangles in the plane of two axes, on the side of the third that `side` says.
    uint face = id / 6;
    uint axis = face >> 1;
    float side = (face & 1) != 0 ? 0.5 : -0.5;
    uint corner = id % 6;
    float2 uv = float2(-0.5, -0.5);
    if (corner == 1 || corner == 2 || corner == 4)
        uv.x = 0.5;
    if (corner == 2 || corner == 4 || corner == 5)
        uv.y = 0.5;
    float3 p;
    p[axis] = side;
    p[(axis + 1) % 3] = uv.x;
    p[(axis + 2) % 3] = uv.y;
    float4 at = float4(p, 1);
    VertexOut out;
    out.position = float4(dot(push.rows[0], at), dot(push.rows[1], at), dot(push.rows[2], at), dot(push.rows[3], at));
    out.color = p + 0.5;
    return out;
}

[shader("fragment")]
float4 cubePixel(VertexOut input) : SV_Target {
    return float4(input.color, 1);
}
