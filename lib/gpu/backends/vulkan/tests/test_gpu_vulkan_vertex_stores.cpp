// The tests of the vertex shaders that may store, which a Vulkan device without stores from the vertex stage refuses
// (vulkanSpirvStoresFromVertex). They need no device.

#include "pr/raw_array.h"

#include "gpu/backends/vulkan/src/vulkan_pipeline.h"

#include "tools/harness/test.h"

using namespace pr;

namespace pr_impl {

namespace {

// A SPIR-V module, assembled an instruction at a time.
struct Module {
    RawArray<uint32_t> words;

    Module() {
        const uint32_t header[] = {0x07230203, 0x00010600, 0, 64, 0};
        for (uint32_t word : header)
            words.push(word);
    }
    ~Module() {
        words.reset();
    }

    template <uint32_t N>
    void op(uint32_t opcode, const uint32_t (&operands)[N]) {
        words.push(((N + 1) << 16) | opcode);
        for (uint32_t operand : operands)
            words.push(operand);
    }

    // An entry point of `model`, named "e", whose variables are the `count` ids of `variables`.
    void entry(uint32_t model, const uint32_t* variables, uint32_t count) {
        words.push(((count + 4) << 16) | 15);
        words.push(model);
        words.push(10);
        words.push(uint32_t('e'));
        for (uint32_t i = 0; i < count; ++i)
            words.push(variables[i]);
    }
};

// SPIR-V's numbers that the modules below use.
constexpr uint32_t kOpTypeInt = 21;
constexpr uint32_t kOpTypeFloat = 22;
constexpr uint32_t kOpTypeImage = 25;
constexpr uint32_t kOpTypeRuntimeArray = 29;
constexpr uint32_t kOpTypeStruct = 30;
constexpr uint32_t kOpTypePointer = 32;
constexpr uint32_t kOpVariable = 59;
constexpr uint32_t kOpDecorate = 71;
constexpr uint32_t kOpMemberDecorate = 72;
constexpr uint32_t kModelVertex = 0;
constexpr uint32_t kModelFragment = 4;
constexpr uint32_t kClassUniformConstant = 0;
constexpr uint32_t kClassStorageBuffer = 12;
constexpr uint32_t kDecorationBlock = 2;
constexpr uint32_t kDecorationNonWritable = 24;

// The ids of the modules' variables.
constexpr uint32_t kIdWritten = 20;         // a storage buffer whose block's member is writable
constexpr uint32_t kIdRead = 21;            // a storage buffer whose block's member is NonWritable
constexpr uint32_t kIdImages = 22;          // an array of storage images
constexpr uint32_t kIdReadVariable = 23;    // a storage buffer whose variable is NonWritable
constexpr uint32_t kIdSampled = 24;         // a sampled image

// Assembles a module of one entry point of `model` whose variables are the `count` ids of `variables`, and the types
// and variables of every kind above.
void assemble(Module& m, uint32_t model, const uint32_t* variables, uint32_t count) {
    m.entry(model, variables, count);
    m.op(kOpDecorate, {30, kDecorationBlock});
    m.op(kOpDecorate, {31, kDecorationBlock});
    m.op(kOpMemberDecorate, {31, 0, kDecorationNonWritable});
    m.op(kOpDecorate, {kIdReadVariable, kDecorationNonWritable});
    m.op(kOpTypeInt, {40, 32, 0});
    m.op(kOpTypeRuntimeArray, {41, 40});
    m.op(kOpTypeStruct, {30, 41});
    m.op(kOpTypeStruct, {31, 41});
    m.op(kOpTypePointer, {32, kClassStorageBuffer, 30});
    m.op(kOpTypePointer, {33, kClassStorageBuffer, 31});
    m.op(kOpTypeFloat, {42, 32});
    // Images of floats in 2D, neither depth nor arrayed nor multisampled: stored (2) in Rgba32f, and sampled (1).
    m.op(kOpTypeImage, {43, 42, 1, 0, 0, 0, 2, 1});
    m.op(kOpTypeRuntimeArray, {44, 43});
    m.op(kOpTypePointer, {34, kClassUniformConstant, 44});
    m.op(kOpTypeImage, {45, 42, 1, 0, 0, 0, 1, 0});
    m.op(kOpTypePointer, {35, kClassUniformConstant, 45});
    m.op(kOpVariable, {32, kIdWritten, kClassStorageBuffer});
    m.op(kOpVariable, {33, kIdRead, kClassStorageBuffer});
    m.op(kOpVariable, {34, kIdImages, kClassUniformConstant});
    m.op(kOpVariable, {32, kIdReadVariable, kClassStorageBuffer});
    m.op(kOpVariable, {35, kIdSampled, kClassUniformConstant});
}

// Returns whether a module of one entry point of `model`, whose variable is `variable`, or that has none if `variable`
// is zero, may store from the vertex stage.
bool stores(uint32_t model, uint32_t variable) {
    Module m;
    assemble(m, model, &variable, variable != 0 ? 1 : 0);
    return vulkanSpirvStoresFromVertex(m.words.data, m.words.count);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("vulkan finds the vertex shaders that may store: to a writable storage buffer or a storage image") {
    CHECK(stores(kModelVertex, kIdWritten));            // a block whose member is writable
    CHECK_FALSE(stores(kModelVertex, kIdRead));         // NonWritable on the block's member, as Slang compiles a
                                                        // ByteAddressBuffer
    CHECK(stores(kModelVertex, kIdImages));             // an array of storage images
    CHECK_FALSE(stores(kModelFragment, kIdWritten));    // a fragment shader stores on every device
    CHECK_FALSE(stores(kModelVertex, kIdReadVariable)); // NonWritable on the variable
    CHECK_FALSE(stores(kModelVertex, kIdSampled));      // a sampled image
    CHECK_FALSE(stores(kModelVertex, 0));               // no variables
}

TEST_CASE("vulkan reads a truncated SPIR-V module as far as its instructions fit, and finds no store past the end") {
    Module m;
    uint32_t written = kIdWritten;
    assemble(m, kModelVertex, &written, 1);
    CHECK(vulkanSpirvStoresFromVertex(m.words.data, m.words.count));
    // The header alone holds no entry point.
    CHECK_FALSE(vulkanSpirvStoresFromVertex(m.words.data, 5));
    // The entry point's variable is declared past the end, so it is not a storage buffer.
    CHECK_FALSE(vulkanSpirvStoresFromVertex(m.words.data, 10));
}
