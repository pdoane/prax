// A shader of the consumer's, which its build compiles as Prax's own are (pr_slang).

#include "pr/gpu.slang"

struct Push {
    float4 color;
};
PR_GPU_PUSH(Push, push);

[shader("vertex")]
float4 consumerVertex(uint id : SV_VertexID) : SV_Position {
    return float4(float(id & 1) * 4 - 1, float(id >> 1) * 4 - 1, 0, 1);
}

[shader("fragment")]
float4 consumerPixel() : SV_Target {
    return push.color;
}
