// The shaders of lib/gpu's tests of slot numbers: a dispatch that reads a source buffer and writes six RwBuffer slots.
// The source compiles twice, as two pipelines that number the same resources differently. The first reads the source at
// Buffer 0 and writes the sums at RwBuffer 0 to 5. The second, with TEST_GPU_SLOTS_MOVED defined, reads an offset at
// Buffer 0 and the source at Buffer 1, and writes the sums in the reverse order. It declares 8 storage buffers, the
// slots tier's limit.

#include "pr/gpu.slang"

struct Push {
    uint count;
    uint3 unused;
};
PR_GPU_PUSH(Push, push);

#if defined(TEST_GPU_SLOTS_MOVED)
#define TEST_SLOT_OFFSET 0
#define TEST_SLOT_SOURCE 1
#define TEST_SLOT_SUM_0 5
#define TEST_SLOT_SUM_1 4
#define TEST_SLOT_SUM_2 3
#define TEST_SLOT_SUM_3 2
#define TEST_SLOT_SUM_4 1
#define TEST_SLOT_SUM_5 0
#else
#define TEST_SLOT_SOURCE 0
#define TEST_SLOT_SUM_0 0
#define TEST_SLOT_SUM_1 1
#define TEST_SLOT_SUM_2 2
#define TEST_SLOT_SUM_3 3
#define TEST_SLOT_SUM_4 4
#define TEST_SLOT_SUM_5 5
#endif

PR_GPU_BUFFER(ByteAddressBuffer, slotSource, TEST_SLOT_SOURCE);
PR_GPU_RW_BUFFER(RWByteAddressBuffer, slotSum0, TEST_SLOT_SUM_0);
PR_GPU_RW_BUFFER(RWByteAddressBuffer, slotSum1, TEST_SLOT_SUM_1);
PR_GPU_RW_BUFFER(RWByteAddressBuffer, slotSum2, TEST_SLOT_SUM_2);
PR_GPU_RW_BUFFER(RWByteAddressBuffer, slotSum3, TEST_SLOT_SUM_3);
PR_GPU_RW_BUFFER(RWByteAddressBuffer, slotSum4, TEST_SLOT_SUM_4);
PR_GPU_RW_BUFFER(RWByteAddressBuffer, slotSum5, TEST_SLOT_SUM_5);

#if defined(TEST_GPU_SLOTS_MOVED)
PR_GPU_BUFFER(ByteAddressBuffer, slotOffset, TEST_SLOT_OFFSET);

// The word that the dispatch adds to every sum.
uint sumOffset() {
    return slotOffset.Load(0);
}
#else
uint sumOffset() {
    return 0;
}
#endif

// Each word of the source, plus k and the offset, into the sum k.
[shader("compute")]
[numthreads(64, 1, 1)]
void slotSums(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.count)
        return;
    uint value = slotSource.Load(id.x * 4) + sumOffset();
    slotSum0.Store(id.x * 4, value);
    slotSum1.Store(id.x * 4, value + 1);
    slotSum2.Store(id.x * 4, value + 2);
    slotSum3.Store(id.x * 4, value + 3);
    slotSum4.Store(id.x * 4, value + 4);
    slotSum5.Store(id.x * 4, value + 5);
}
