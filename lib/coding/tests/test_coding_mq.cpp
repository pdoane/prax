#include "pr/coding_mq.h"

#include "tools/harness/test.h"

extern "C" int prTestCodingMqCApi(void);

// The test sequence of the arithmetic coder (T.88, H.2): 256 decisions, coded in one context, and their coding.
static const uint8_t kCoded[] = {
    0x84, 0xC7, 0x3B, 0xFC, 0xE1, 0xA1, 0x43, 0x04, 0x02, 0x20, 0x00, 0x00, 0x41, 0x0D, 0xBB, 0x86,
    0xF4, 0x31, 0x7F, 0xFF, 0x88, 0xFF, 0x37, 0x47, 0x1A, 0xDB, 0x6A, 0xDF, 0xFF, 0xAC,
};
static const uint8_t kDecisions[] = {
    0x00, 0x02, 0x00, 0x51, 0x00, 0x00, 0x00, 0xC0, 0x03, 0x52, 0x87, 0x2A, 0xAA, 0xAA, 0xAA, 0xAA,
    0x82, 0xC0, 0x20, 0x00, 0xFC, 0xD7, 0x9E, 0xF6, 0xBF, 0x7F, 0xED, 0x90, 0x4F, 0x46, 0xA3, 0xBF,
};

TEST_CASE("the MQ decoder decodes the test sequence of T.88") {
    PrCodingMqDecoder decoder;
    prCodingMqDecoderInit(&decoder, PrByteView(kCoded));
    PrCodingMqContext context = 0;
    for (uint32_t i = 0; i < sizeof(kDecisions) * 8; ++i) {
        CAPTURE(i);
        CHECK(prCodingMqDecode(&decoder, &context) == uint32_t(kDecisions[i / 8] >> (7 - i % 8) & 1));
    }
}

TEST_CASE("the MQ decoder reads past its segment's end as a marker") {
    // An empty segment reads 1 bits into C, as a marker does, and decodes without reading outside it.
    PrCodingMqDecoder decoder;
    prCodingMqDecoderInit(&decoder, PrByteView(nullptr, 0));
    PrCodingMqContext context = 0;
    for (uint32_t i = 0; i < 1000; ++i)
        prCodingMqDecode(&decoder, &context);
    CHECK(decoder.next == decoder.end);
}

TEST_CASE("a context starts in the state of its index and more probable symbol") {
    CHECK(prCodingMqContextMake(0, 0) == 0);
    CHECK(prCodingMqContextMake(46, 0) == 92);
    CHECK(prCodingMqContextMake(3, 1) == 7);
}

TEST_CASE("the MQ decoder's header compiles as C") {
    CHECK(prTestCodingMqCApi() == 0);
}
