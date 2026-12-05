#!/usr/bin/env python3
"""Generates lib/wasm's vector instructions (wasm-core-2/#vector-instructions) from one table of them: the interpreter's
list of their names (wasm_simd.h), their handlers (wasm_simd.c), and the compiler's table of their forms
(wasm_simd_table.h).

Each instruction is its code after the 0xfd prefix, its name, its form, the form's parameter, and the body of its
handler. The forms and the operands of their handlers (a, b, c and d of the instruction):
  load       a: the destination; b: the address; c and d: the offset. The parameter is log2 of the natural alignment.
  loadlane   a: the address, which the vector follows, and the destination; b: the lane; c and d: the offset. The
             parameter is log2 of the lane's size.
  storelane  a: the address, which the vector follows; b: the lane; c and d: the offset. The parameter as loadlane's.
  shuffle    a: the destination; b and c: the vectors. The lanes are the next instruction's operands.
  unary      a: the destination; b: the operand
  binary     a: the destination; b and c: the operands
  ternary    a: the destination; b, c and d: the operands
  test       a: the destination, an i32; b: the operand
  shift      a: the destination; b: the vector; c: the count
  splat      a: the destination; b: the scalar. The parameter is the scalar's type.
  extract    a: the destination, a scalar; b: the vector; d: the lane. The parameter is (the scalar's type, lanes).
  replace    a: the destination; b: the vector; c: the scalar; d: the lane. The parameter as extract's.
A handler reads its vectors into arrays of their lanes, and writes `r`, so that each one is a loop over lanes that the
interpreter's compiler can vectorize. v128.load, v128.store and v128.const are the interpreter's own, as their forms
serve every value."""

import os

from tools.gen.gen_common import ROOT, banner, namespaced, write

SRC = os.path.join(ROOT, "lib", "wasm", "src")

LANE = {'s8': ('int8_t', 16), 'u8': ('uint8_t', 16), 's16': ('int16_t', 8), 'u16': ('uint16_t', 8),
        's32': ('int32_t', 4), 'u32': ('uint32_t', 4), 's64': ('int64_t', 2), 'u64': ('uint64_t', 2),
        'f32': ('float', 4), 'f64': ('double', 2)}

ops = []


def op(code, name, kind, info=None, body=''):
    ops.append((code, name, kind, info, body))


def lanes(t):
    return LANE[t][1]


def ctype(t):
    return LANE[t][0]


# A lane-wise unary or binary operation: r[i] = expr over x[i] (and y[i]), of lane type `t` into lanes of `rt`.
def lanewise(code, name, t, expr, rt=None, binary=True):
    rt = rt or t
    n = lanes(rt)
    body = '    %s x[%d];\n' % (ctype(t), lanes(t))
    body += '    prMemCopy(x, fp + ip->b, 16);\n'
    if binary:
        body += '    %s y[%d];\n' % (ctype(t), lanes(t))
        body += '    prMemCopy(y, fp + ip->c, 16);\n'
    body += '    %s r[%d];\n' % (ctype(rt), n)
    body += '    for (uint32_t i = 0; i < %d; ++i)\n        r[i] = %s;\n' % (n, expr)
    body += '    prMemCopy(fp + ip->a, r, 16);\n'
    op(code, name, 'binary' if binary else 'unary', None, body)


def custom(code, name, kind, info, body):
    op(code, name, kind, info, body)


# --- Loads and stores ---


def load(code, name, align, size, body):
    pre = ('    uint64_t address = (uint64_t)U32(ip->b) + IMM(ip);\n'
           '    if (address + %d > thread->memorySize)\n        TRAP(MemoryOutOfBounds);\n' % size)
    op(code, name, 'load', align, pre + body + '    prMemCopy(fp + ip->a, r, 16);\n')


def extendLoad(code, name, t, rt):
    load(code, name, 3, 8, '    %s x[%d];\n    prMemCopy(x, memory + address, 8);\n    %s r[%d];\n'
         '    for (uint32_t i = 0; i < %d; ++i)\n        r[i] = x[i];\n' % (ctype(t), lanes(rt), ctype(rt), lanes(rt),
                                                                         lanes(rt)))


extendLoad(0x01, 'V128Load8x8S', 's8', 's16')
extendLoad(0x02, 'V128Load8x8U', 'u8', 'u16')
extendLoad(0x03, 'V128Load16x4S', 's16', 's32')
extendLoad(0x04, 'V128Load16x4U', 'u16', 'u32')
extendLoad(0x05, 'V128Load32x2S', 's32', 's64')
extendLoad(0x06, 'V128Load32x2U', 'u32', 'u64')
for code, name, t, align in [(0x07, 'V128Load8Splat', 'u8', 0), (0x08, 'V128Load16Splat', 'u16', 1),
                             (0x09, 'V128Load32Splat', 'u32', 2), (0x0a, 'V128Load64Splat', 'u64', 3)]:
    size = 1 << align
    load(code, name, align, size, '    %s value;\n    prMemCopy(&value, memory + address, %d);\n    %s r[%d];\n'
         '    for (uint32_t i = 0; i < %d; ++i)\n        r[i] = value;\n' % (ctype(t), size, ctype(t), lanes(t), lanes(t)))
load(0x5c, 'V128Load32Zero', 2, 4, '    uint32_t r[4] = {0};\n    prMemCopy(r, memory + address, 4);\n')
load(0x5d, 'V128Load64Zero', 3, 8, '    uint64_t r[2] = {0};\n    prMemCopy(r, memory + address, 8);\n')

for i, (t, size) in enumerate([('u8', 1), ('u16', 2), ('u32', 4), ('u64', 8)]):
    pre = ('    uint64_t address = (uint64_t)U32(ip->a) + IMM(ip);\n'
           '    if (address + %d > thread->memorySize)\n        TRAP(MemoryOutOfBounds);\n' % size)
    custom(0x54 + i, 'V128Load%dLane' % (size * 8), 'loadlane', i,
           pre + '    %s r[%d];\n    prMemCopy(r, fp + ip->a + 1, 16);\n'
                 '    prMemCopy(&r[ip->b], memory + address, %d);\n    prMemCopy(fp + ip->a, r, 16);\n'
           % (ctype(t), lanes(t), size))
    custom(0x58 + i, 'V128Store%dLane' % (size * 8), 'storelane', i,
           pre + '    %s x[%d];\n    prMemCopy(x, fp + ip->a + 1, 16);\n'
                 '    prMemCopy(memory + address, &x[ip->b], %d);\n' % (ctype(t), lanes(t), size))

# --- Shuffles, splats and lanes ---

custom(0x0d, 'I8x16Shuffle', 'shuffle', None,
       '    uint8_t x[32];\n    prMemCopy(x, fp + ip->b, 16);\n    prMemCopy(x + 16, fp + ip->c, 16);\n'
       '    uint8_t lanes[16];\n    prMemCopy(lanes, &ip[1].a, 16);\n    uint8_t r[16];\n'
       '    for (uint32_t i = 0; i < 16; ++i)\n        r[i] = x[lanes[i]];\n    prMemCopy(fp + ip->a, r, 16);\n'
       '    DISPATCH(ip + 2);\n')
lanewise(0x0e, 'I8x16Swizzle', 'u8', 'y[i] < 16 ? x[y[i]] : 0')
for code, name, t, read in [(0x0f, 'I8x16Splat', 'u8', '(uint8_t)fp[ip->b]'), (0x10, 'I16x8Splat', 'u16', '(uint16_t)fp[ip->b]'),
                            (0x11, 'I32x4Splat', 'u32', 'U32(ip->b)'), (0x12, 'I64x2Splat', 'u64', 'fp[ip->b]'),
                            (0x13, 'F32x4Splat', 'u32', 'U32(ip->b)'), (0x14, 'F64x2Splat', 'u64', 'fp[ip->b]')]:
    scalar = {'I8': 'I32', 'I1': 'I32', 'I3': 'I32', 'I6': 'I64', 'F3': 'F32', 'F6': 'F64'}[name[:2]]
    custom(code, name, 'splat', scalar,
           '    %s value = %s;\n    %s r[%d];\n    for (uint32_t i = 0; i < %d; ++i)\n        r[i] = value;\n'
           '    prMemCopy(fp + ip->a, r, 16);\n' % (ctype(t), read, ctype(t), lanes(t), lanes(t)))
for code, name, t, scalar, convert in [
        (0x15, 'I8x16ExtractLaneS', 's8', 'I32', '(uint32_t)(int32_t)x[ip->d]'),
        (0x16, 'I8x16ExtractLaneU', 'u8', 'I32', 'x[ip->d]'),
        (0x18, 'I16x8ExtractLaneS', 's16', 'I32', '(uint32_t)(int32_t)x[ip->d]'),
        (0x19, 'I16x8ExtractLaneU', 'u16', 'I32', 'x[ip->d]'),
        (0x1b, 'I32x4ExtractLane', 'u32', 'I32', 'x[ip->d]'), (0x1d, 'I64x2ExtractLane', 'u64', 'I64', 'x[ip->d]'),
        (0x1f, 'F32x4ExtractLane', 'u32', 'F32', 'x[ip->d]'), (0x21, 'F64x2ExtractLane', 'u64', 'F64', 'x[ip->d]')]:
    custom(code, name, 'extract', (scalar, lanes(t)),
           '    %s x[%d];\n    prMemCopy(x, fp + ip->b, 16);\n    fp[ip->a] = %s;\n' % (ctype(t), lanes(t), convert))
for code, name, t, scalar, read in [
        (0x17, 'I8x16ReplaceLane', 'u8', 'I32', '(uint8_t)fp[ip->c]'),
        (0x1a, 'I16x8ReplaceLane', 'u16', 'I32', '(uint16_t)fp[ip->c]'),
        (0x1c, 'I32x4ReplaceLane', 'u32', 'I32', 'U32(ip->c)'), (0x1e, 'I64x2ReplaceLane', 'u64', 'I64', 'fp[ip->c]'),
        (0x20, 'F32x4ReplaceLane', 'u32', 'F32', 'U32(ip->c)'), (0x22, 'F64x2ReplaceLane', 'u64', 'F64', 'fp[ip->c]')]:
    custom(code, name, 'replace', (scalar, lanes(t)),
           '    %s value = %s;\n    %s r[%d];\n    prMemCopy(r, fp + ip->b, 16);\n    r[ip->d] = value;\n'
           '    prMemCopy(fp + ip->a, r, 16);\n' % (ctype(t), read, ctype(t), lanes(t)))

# --- Comparisons ---

MASK = {'s8': 'int8_t', 'u8': 'int8_t', 's16': 'int16_t', 'u16': 'int16_t', 's32': 'int32_t', 'u32': 'int32_t',
        's64': 'int64_t', 'u64': 'int64_t', 'f32': 'int32_t', 'f64': 'int64_t'}
MASKT = {'s8': 's8', 'u8': 's8', 's16': 's16', 'u16': 's16', 's32': 's32', 'u32': 's32', 's64': 's64', 'u64': 's64',
         'f32': 's32', 'f64': 's64'}


def compare(code, name, t, relation):
    lanewise(code, name, t, '(%s)-(x[i] %s y[i])' % (MASK[t], relation), MASKT[t])


for base, shape, bits in [(0x23, 'I8x16', 8), (0x2d, 'I16x8', 16), (0x37, 'I32x4', 32)]:
    s, u = 's%d' % bits, 'u%d' % bits
    for i, (suffix, t, relation) in enumerate([('Eq', u, '=='), ('Ne', u, '!='), ('LtS', s, '<'), ('LtU', u, '<'),
                                               ('GtS', s, '>'), ('GtU', u, '>'), ('LeS', s, '<='), ('LeU', u, '<='),
                                               ('GeS', s, '>='), ('GeU', u, '>=')]):
        compare(base + i, shape + suffix, t, relation)
for base, shape, t in [(0x41, 'F32x4', 'f32'), (0x47, 'F64x2', 'f64')]:
    for i, (suffix, relation) in enumerate([('Eq', '=='), ('Ne', '!='), ('Lt', '<'), ('Gt', '>'), ('Le', '<='),
                                            ('Ge', '>=')]):
        compare(base + i, shape + suffix, t, relation)
for i, (suffix, t, relation) in enumerate([('Eq', 'u64', '=='), ('Ne', 'u64', '!='), ('LtS', 's64', '<'),
                                           ('GtS', 's64', '>'), ('LeS', 's64', '<='), ('GeS', 's64', '>=')]):
    compare(0xd6 + i, 'I64x2' + suffix, t, relation)

# --- Bitwise ---

lanewise(0x4d, 'V128Not', 'u64', '~x[i]', binary=False)
lanewise(0x4e, 'V128And', 'u64', 'x[i] & y[i]')
lanewise(0x4f, 'V128AndNot', 'u64', 'x[i] & ~y[i]')
lanewise(0x50, 'V128Or', 'u64', 'x[i] | y[i]')
lanewise(0x51, 'V128Xor', 'u64', 'x[i] ^ y[i]')
custom(0x52, 'V128Bitselect', 'ternary', None,
       '    uint64_t r[2];\n    for (uint32_t i = 0; i < 2; ++i)\n'
       '        r[i] = (fp[ip->b + i] & fp[ip->d + i]) | (fp[ip->c + i] & ~fp[ip->d + i]);\n'
       '    prMemCopy(fp + ip->a, r, 16);\n')
custom(0x53, 'V128AnyTrue', 'test', None, '    fp[ip->a] = (uint64_t)((fp[ip->b] | fp[ip->b + 1]) != 0);\n')


def allTrue(code, name, t):
    custom(code, name, 'test', None,
           '    %s x[%d];\n    prMemCopy(x, fp + ip->b, 16);\n    uint64_t all = 1;\n'
           '    for (uint32_t i = 0; i < %d; ++i)\n        all &= (uint64_t)(x[i] != 0);\n    fp[ip->a] = all;\n'
           % (ctype(t), lanes(t), lanes(t)))


def bitmask(code, name, t, bits):
    custom(code, name, 'test', None,
           '    %s x[%d];\n    prMemCopy(x, fp + ip->b, 16);\n    uint32_t mask = 0;\n'
           '    for (uint32_t i = 0; i < %d; ++i)\n        mask |= (uint32_t)(x[i] >> %d) << i;\n    fp[ip->a] = mask;\n'
           % (ctype(t), lanes(t), lanes(t), bits - 1))


# --- Conversions between shapes ---

custom(0x5e, 'F32x4DemoteF64x2Zero', 'unary', None,
       '    double x[2];\n    prMemCopy(x, fp + ip->b, 16);\n    float r[4] = {(float)x[0], (float)x[1], 0, 0};\n'
       '    prMemCopy(fp + ip->a, r, 16);\n')
custom(0x5f, 'F64x2PromoteLowF32x4', 'unary', None,
       '    float x[4];\n    prMemCopy(x, fp + ip->b, 16);\n    double r[2] = {(double)x[0], (double)x[1]};\n'
       '    prMemCopy(fp + ip->a, r, 16);\n')


def narrow(code, name, t, rt, saturate):
    custom(code, name, 'binary', None,
           '    %s x[%d];\n    %s y[%d];\n    prMemCopy(x, fp + ip->b, 16);\n    prMemCopy(y, fp + ip->c, 16);\n'
           '    %s r[%d];\n    for (uint32_t i = 0; i < %d; ++i) {\n        r[i] = %s(x[i]);\n        r[i + %d] = %s(y[i]);\n'
           '    }\n    prMemCopy(fp + ip->a, r, 16);\n'
           % (ctype(t), lanes(t), ctype(t), lanes(t), ctype(rt), lanes(rt), lanes(t), saturate, lanes(t), saturate))


def extend(code, name, t, rt, high):
    start = lanes(rt) if high else 0
    lanewise(code, name, t, 'x[i + %d]' % start, rt, binary=False)


def extmul(code, name, t, rt, high, wide):
    start = lanes(rt) if high else 0
    lanewise(code, name, t, '(%s)((%s)x[i + %d] * (%s)y[i + %d])' % (ctype(rt), wide, start, wide, start), rt)


def pairwise(code, name, t, rt):
    lanewise(code, name, t, '(%s)(x[2 * i] + x[2 * i + 1])' % ctype(rt), rt, binary=False)


# --- Integer arithmetic ---


def integers(shape, bits, base):
    s, u = 's%d' % bits, 'u%d' % bits
    st, ut = ctype(s), ctype(u)
    return s, u, st, ut


def shifts(codes, shape, bits):
    s, u = 's%d' % bits, 'u%d' % bits
    for code, suffix, t, operator in zip(codes, ['Shl', 'ShrS', 'ShrU'], [u, s, u], ['<<', '>>', '>>']):
        custom(code, shape + suffix, 'shift', None,
               '    uint32_t count = U32(ip->c) & %d;\n    %s x[%d];\n    prMemCopy(x, fp + ip->b, 16);\n    %s r[%d];\n'
               '    for (uint32_t i = 0; i < %d; ++i)\n        r[i] = (%s)(x[i] %s count);\n    prMemCopy(fp + ip->a, r, 16);\n'
               % (bits - 1, ctype(t), lanes(t), ctype(t), lanes(t), lanes(t), ctype(t), operator))


def wrapping(code, name, bits, operator):
    u = 'u%d' % bits
    wide = 'uint32_t' if bits < 32 else ctype(u)
    lanewise(code, name, u, '(%s)((%s)x[i] %s (%s)y[i])' % (ctype(u), wide, operator, wide))


def neg(code, name, bits):
    u = 'u%d' % bits
    wide = 'uint32_t' if bits < 32 else ctype(u)
    lanewise(code, name, u, '(%s)(0u - (%s)x[i])' % (ctype(u), wide), binary=False)


def absolute(code, name, bits):
    s, u = 's%d' % bits, 'u%d' % bits
    wide = 'uint32_t' if bits < 32 else ctype(u)
    lanewise(code, name, s, '(%s)(x[i] < 0 ? 0u - (%s)x[i] : (%s)x[i])' % (ctype(s), wide, wide), binary=False)


def saturating(code, name, t, operator):
    lanewise(code, name, t, 'sat%s(x[i] %s y[i])' % (t.upper(), operator))


def minmax(code, name, t, operator):
    lanewise(code, name, t, 'x[i] %s y[i] ? x[i] : y[i]' % operator)


def avgr(code, name, t):
    lanewise(code, name, t, '(%s)(((uint32_t)x[i] + (uint32_t)y[i] + 1) >> 1)' % ctype(t))


# i8x16
absolute(0x60, 'I8x16Abs', 8)
neg(0x61, 'I8x16Neg', 8)
lanewise(0x62, 'I8x16Popcnt', 'u8', '(uint8_t)wasmPopcount64(x[i])', binary=False)
allTrue(0x63, 'I8x16AllTrue', 'u8')
bitmask(0x64, 'I8x16Bitmask', 'u8', 8)
narrow(0x65, 'I8x16NarrowI16x8S', 's16', 's8', 'satS8')
narrow(0x66, 'I8x16NarrowI16x8U', 's16', 'u8', 'satU8')
shifts([0x6b, 0x6c, 0x6d], 'I8x16', 8)
wrapping(0x6e, 'I8x16Add', 8, '+')
saturating(0x6f, 'I8x16AddSatS', 's8', '+')
saturating(0x70, 'I8x16AddSatU', 'u8', '+')
wrapping(0x71, 'I8x16Sub', 8, '-')
saturating(0x72, 'I8x16SubSatS', 's8', '-')
saturating(0x73, 'I8x16SubSatU', 'u8', '-')
minmax(0x76, 'I8x16MinS', 's8', '<')
minmax(0x77, 'I8x16MinU', 'u8', '<')
minmax(0x78, 'I8x16MaxS', 's8', '>')
minmax(0x79, 'I8x16MaxU', 'u8', '>')
avgr(0x7b, 'I8x16AvgrU', 'u8')
pairwise(0x7c, 'I16x8ExtaddPairwiseI8x16S', 's8', 's16')
pairwise(0x7d, 'I16x8ExtaddPairwiseI8x16U', 'u8', 'u16')
pairwise(0x7e, 'I32x4ExtaddPairwiseI16x8S', 's16', 's32')
pairwise(0x7f, 'I32x4ExtaddPairwiseI16x8U', 'u16', 'u32')
# i16x8
absolute(0x80, 'I16x8Abs', 16)
neg(0x81, 'I16x8Neg', 16)
lanewise(0x82, 'I16x8Q15mulrSatS', 's16', 'satS16(((int32_t)x[i] * (int32_t)y[i] + 0x4000) >> 15)')
allTrue(0x83, 'I16x8AllTrue', 'u16')
bitmask(0x84, 'I16x8Bitmask', 'u16', 16)
narrow(0x85, 'I16x8NarrowI32x4S', 's32', 's16', 'satS16')
narrow(0x86, 'I16x8NarrowI32x4U', 's32', 'u16', 'satU16')
extend(0x87, 'I16x8ExtendLowI8x16S', 's8', 's16', False)
extend(0x88, 'I16x8ExtendHighI8x16S', 's8', 's16', True)
extend(0x89, 'I16x8ExtendLowI8x16U', 'u8', 'u16', False)
extend(0x8a, 'I16x8ExtendHighI8x16U', 'u8', 'u16', True)
shifts([0x8b, 0x8c, 0x8d], 'I16x8', 16)
wrapping(0x8e, 'I16x8Add', 16, '+')
saturating(0x8f, 'I16x8AddSatS', 's16', '+')
saturating(0x90, 'I16x8AddSatU', 'u16', '+')
wrapping(0x91, 'I16x8Sub', 16, '-')
saturating(0x92, 'I16x8SubSatS', 's16', '-')
saturating(0x93, 'I16x8SubSatU', 'u16', '-')
wrapping(0x95, 'I16x8Mul', 16, '*')
minmax(0x96, 'I16x8MinS', 's16', '<')
minmax(0x97, 'I16x8MinU', 'u16', '<')
minmax(0x98, 'I16x8MaxS', 's16', '>')
minmax(0x99, 'I16x8MaxU', 'u16', '>')
avgr(0x9b, 'I16x8AvgrU', 'u16')
extmul(0x9c, 'I16x8ExtmulLowI8x16S', 's8', 's16', False, 'int32_t')
extmul(0x9d, 'I16x8ExtmulHighI8x16S', 's8', 's16', True, 'int32_t')
extmul(0x9e, 'I16x8ExtmulLowI8x16U', 'u8', 'u16', False, 'uint32_t')
extmul(0x9f, 'I16x8ExtmulHighI8x16U', 'u8', 'u16', True, 'uint32_t')
# i32x4
absolute(0xa0, 'I32x4Abs', 32)
neg(0xa1, 'I32x4Neg', 32)
allTrue(0xa3, 'I32x4AllTrue', 'u32')
bitmask(0xa4, 'I32x4Bitmask', 'u32', 32)
extend(0xa7, 'I32x4ExtendLowI16x8S', 's16', 's32', False)
extend(0xa8, 'I32x4ExtendHighI16x8S', 's16', 's32', True)
extend(0xa9, 'I32x4ExtendLowI16x8U', 'u16', 'u32', False)
extend(0xaa, 'I32x4ExtendHighI16x8U', 'u16', 'u32', True)
shifts([0xab, 0xac, 0xad], 'I32x4', 32)
wrapping(0xae, 'I32x4Add', 32, '+')
wrapping(0xb1, 'I32x4Sub', 32, '-')
wrapping(0xb5, 'I32x4Mul', 32, '*')
minmax(0xb6, 'I32x4MinS', 's32', '<')
minmax(0xb7, 'I32x4MinU', 'u32', '<')
minmax(0xb8, 'I32x4MaxS', 's32', '>')
minmax(0xb9, 'I32x4MaxU', 'u32', '>')
lanewise(0xba, 'I32x4DotI16x8S', 's16', '(int32_t)(uint32_t)((int64_t)x[2 * i] * y[2 * i] + (int64_t)x[2 * i + 1] * y[2 * i + 1])',
         's32')
extmul(0xbc, 'I32x4ExtmulLowI16x8S', 's16', 's32', False, 'int32_t')
extmul(0xbd, 'I32x4ExtmulHighI16x8S', 's16', 's32', True, 'int32_t')
extmul(0xbe, 'I32x4ExtmulLowI16x8U', 'u16', 'u32', False, 'uint32_t')
extmul(0xbf, 'I32x4ExtmulHighI16x8U', 'u16', 'u32', True, 'uint32_t')
# i64x2
absolute(0xc0, 'I64x2Abs', 64)
neg(0xc1, 'I64x2Neg', 64)
allTrue(0xc3, 'I64x2AllTrue', 'u64')
bitmask(0xc4, 'I64x2Bitmask', 'u64', 64)
extend(0xc7, 'I64x2ExtendLowI32x4S', 's32', 's64', False)
extend(0xc8, 'I64x2ExtendHighI32x4S', 's32', 's64', True)
extend(0xc9, 'I64x2ExtendLowI32x4U', 'u32', 'u64', False)
extend(0xca, 'I64x2ExtendHighI32x4U', 'u32', 'u64', True)
shifts([0xcb, 0xcc, 0xcd], 'I64x2', 64)
wrapping(0xce, 'I64x2Add', 64, '+')
wrapping(0xd1, 'I64x2Sub', 64, '-')
wrapping(0xd5, 'I64x2Mul', 64, '*')
extmul(0xdc, 'I64x2ExtmulLowI32x4S', 's32', 's64', False, 'int64_t')
extmul(0xdd, 'I64x2ExtmulHighI32x4S', 's32', 's64', True, 'int64_t')
extmul(0xde, 'I64x2ExtmulLowI32x4U', 'u32', 'u64', False, 'uint64_t')
extmul(0xdf, 'I64x2ExtmulHighI32x4U', 'u32', 'u64', True, 'uint64_t')

# --- Floating point ---

for t, shape, bits, base, rounding in [('f32', 'F32x4', 32, 0xe0, [0x67, 0x68, 0x69, 0x6a]),
                                       ('f64', 'F64x2', 64, 0xec, [0x74, 0x75, 0x7a, 0x94])]:
    u = 'u%d' % bits
    sign = 'WASM_F32_SIGN' if bits == 32 else 'WASM_F64_SIGN'
    suffix = 'F32' if bits == 32 else 'F64'
    lanewise(base, shape + 'Abs', u, '(%s)(x[i] & ~%s)' % (ctype(u), sign), binary=False)
    lanewise(base + 1, shape + 'Neg', u, '(%s)(x[i] ^ %s)' % (ctype(u), sign), binary=False)
    lanewise(base + 3, shape + 'Sqrt', t, 'pr%sSqrt(x[i])' % suffix, binary=False)
    for i, (name, operator) in enumerate([('Add', '+'), ('Sub', '-'), ('Mul', '*'), ('Div', '/')]):
        lanewise(base + 4 + i, shape + name, t, 'x[i] %s y[i]' % operator)
    lanewise(base + 8, shape + 'Min', t, 'wasmMin%s(x[i], y[i])' % suffix)
    lanewise(base + 9, shape + 'Max', t, 'wasmMax%s(x[i], y[i])' % suffix)
    lanewise(base + 10, shape + 'Pmin', t, 'y[i] < x[i] ? y[i] : x[i]')
    lanewise(base + 11, shape + 'Pmax', t, 'x[i] < y[i] ? y[i] : x[i]')
    functions = ['ceil', 'floor', 'trunc', 'nearest']
    for code, function in zip(rounding, functions):
        if bits == 32:
            call = 'wasm%sF32(x[i])' % function.capitalize()
        else:
            call = 'wasmNearestF64(x[i])' if function == 'nearest' else 'prF64%s(x[i])' % function.capitalize()
        lanewise(code, shape + function.capitalize(), t, call, binary=False)

lanewise(0xf8, 'I32x4TruncSatF32x4S', 'f32', 'satS32OfF32(x[i])', 's32', binary=False)
lanewise(0xf9, 'I32x4TruncSatF32x4U', 'f32', 'satU32OfF32(x[i])', 'u32', binary=False)
lanewise(0xfa, 'F32x4ConvertI32x4S', 's32', '(float)x[i]', 'f32', binary=False)
lanewise(0xfb, 'F32x4ConvertI32x4U', 'u32', '(float)x[i]', 'f32', binary=False)
lanewise(0xfc, 'I32x4TruncSatF64x2SZero', 'f64', 'i < 2 ? satS32OfF64(x[i]) : 0', 's32', binary=False)
lanewise(0xfd, 'I32x4TruncSatF64x2UZero', 'f64', 'i < 2 ? satU32OfF64(x[i]) : 0', 'u32', binary=False)
lanewise(0xfe, 'F64x2ConvertLowI32x4S', 's32', '(double)x[i]', 'f64', binary=False)
lanewise(0xff, 'F64x2ConvertLowI32x4U', 'u32', '(double)x[i]', 'f64', binary=False)


# ----------------------------------------------------------------------------------------------------------------------
# Output

# Saturates an integer to a lane's range, and truncates a float to an i32 lane's, as the handlers' bodies do.
HELPERS = """// Saturates an integer to a lane's range.
static inline int8_t satS8(int32_t v) {
    return (int8_t)(v < INT8_MIN ? INT8_MIN : v > INT8_MAX ? INT8_MAX : v);
}

static inline uint8_t satU8(int32_t v) {
    return (uint8_t)(v < 0 ? 0 : v > UINT8_MAX ? UINT8_MAX : v);
}

static inline int16_t satS16(int32_t v) {
    return (int16_t)(v < INT16_MIN ? INT16_MIN : v > INT16_MAX ? INT16_MAX : v);
}

static inline uint16_t satU16(int32_t v) {
    return (uint16_t)(v < 0 ? 0 : v > UINT16_MAX ? UINT16_MAX : v);
}

// The saturating truncations of a lane: NaN is 0, and a value past the range is its nearest end.
static inline int32_t satS32OfF32(float x) {
    if (x != x)
        return 0;
    if (x < -2147483648.0f)
        return INT32_MIN;
    return x >= 2147483648.0f ? INT32_MAX : (int32_t)x;
}

static inline uint32_t satU32OfF32(float x) {
    if (x != x || x <= 0)
        return 0;
    return x >= 4294967296.0f ? UINT32_MAX : (uint32_t)x;
}

static inline int32_t satS32OfF64(double x) {
    if (x != x)
        return 0;
    if (x < -2147483648.0)
        return INT32_MIN;
    return x >= 2147483648.0 ? INT32_MAX : (int32_t)x;
}

static inline uint32_t satU32OfF64(double x) {
    if (x != x || x <= 0)
        return 0;
    return x >= 4294967296.0 ? UINT32_MAX : (uint32_t)x;
}
"""

KIND = {"load": "Load", "loadlane": "LoadLane", "storelane": "StoreLane", "unary": "Unary", "binary": "Binary",
        "ternary": "Ternary", "test": "Test", "shift": "Shift", "splat": "Splat", "extract": "Extract",
        "replace": "Replace", "shuffle": "Shuffle"}


def write_list():
    names = ["X(%s)" % name for _, name, _, _, _ in ops]
    lines = []
    line = "   "
    for name in names:
        if len(line) + 1 + len(name) > 107:
            lines.append(line)
            line = "   "
        line += " " + name
    lines.append(line)
    text = "#define WASM_SIMD_OPS(X)".ljust(108) + "\\\n" + "".join(l.ljust(108) + "\\\n" for l in lines[:-1])
    text += lines[-1] + "\n"
    write(os.path.join(SRC, "wasm_simd.h"), [
        banner(__file__), "//\n// The vector instructions, which wasm_simd.c handles.\n\n#pragma once\n\n",
        '#include "pr/base.h"\n\nPR_ASSUME_NONNULL_BEGIN\n\n',
        "// The vector instructions by the names of the interpreter, which wasm_exec.h lists with its others",
        " (WASM_OPS).\n", text, "\nPR_ASSUME_NONNULL_END\n"])


def write_handlers():
    out = [banner(__file__),
           "//\n// The vector instructions' handlers (wasm-core-2/#vector-instructions), each a loop over its lanes.\n\n",
           '#include "wasm/src/wasm_handler.h"\n\nPR_ASSUME_NONNULL_BEGIN\n\n', HELPERS]
    for code, name, kind, info, body in ops:
        out.append("\nWASM_HANDLER(%s) {\n%s" % (name, body))
        if "DISPATCH" not in body:
            out.append("    NEXT();\n")
        out.append("}\n")
    out.append("\nPR_ASSUME_NONNULL_END\n")
    write(os.path.join(SRC, "wasm_simd.c"), out)


def write_table():
    entries = {}
    for code, name, kind, info, body in ops:
        if kind in ("load", "loadlane", "storelane"):
            param, scalar = info, "None"
        elif kind == "splat":
            param, scalar = 0, info
        elif kind in ("extract", "replace"):
            param, scalar = info[1], info[0]
        else:
            param, scalar = 0, "None"
        entries[code] = "{WasmSimdKind_%s, %d, PrWasmValueType_%s, WasmOpcode_%s}" % (KIND[kind], param, scalar, name)
    rows = "".join("    %s,\n" % entries.get(code, "{}") for code in range(256))
    write(os.path.join(SRC, "wasm_simd_table.h"), namespaced([
        banner(__file__),
        "//\n// The forms of the vector instructions (wasm-core-2/#vector-instructions), which the compiler validates",
        " and compiles them by.\n\n#pragma once\n\n#include \"pr/wasm.h\"\n\n#include \"wasm/src/wasm_exec.h\"\n"], [
        """
// The forms of the vector instructions, by their operands and immediates.
enum {
    WasmSimdKind_None,              // a code that names no instruction
    WasmSimdKind_Load,              // [i32] -> [v128], with a memarg
    WasmSimdKind_LoadLane,          // [i32 v128] -> [v128], with a memarg and a lane
    WasmSimdKind_StoreLane,         // [i32 v128] -> [], with a memarg and a lane
    WasmSimdKind_Shuffle,           // [v128 v128] -> [v128], with 16 lanes
    WasmSimdKind_Unary,             // [v128] -> [v128]
    WasmSimdKind_Binary,            // [v128 v128] -> [v128]
    WasmSimdKind_Ternary,           // [v128 v128 v128] -> [v128]
    WasmSimdKind_Test,              // [v128] -> [i32]
    WasmSimdKind_Shift,             // [v128 i32] -> [v128]
    WasmSimdKind_Splat,             // [scalar] -> [v128]
    WasmSimdKind_Extract,           // [v128] -> [scalar], with a lane
    WasmSimdKind_Replace,           // [v128 scalar] -> [v128], with a lane
};
typedef uint8_t WasmSimdKind;

// A vector instruction's form, its parameter, and its scalar: the log2 of a memory access's natural alignment, or a
// lane instruction's lanes, and the type of a splat's operand or a lane's value.
struct WasmSimdInstruction {
    WasmSimdKind kind;
    uint8_t param;
    PrWasmValueType scalar;
    WasmOpcode opcode;
};

// The vector instructions by code, but for v128.load, v128.store and v128.const, which the compiler takes itself.
constexpr WasmSimdInstruction kWasmSimdInstructions[256] = {
""" + rows + "};\n"]))


def main():
    codes = [o[0] for o in ops]
    assert len(codes) == len(set(codes)), sorted(c for c in codes if codes.count(c) > 1)
    ops.sort()
    write_list()
    write_handlers()
    write_table()


if __name__ == "__main__":
    main()
