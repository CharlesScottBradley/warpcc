// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley

#pragma once
#include "ir/ir.h"

namespace Ftl::IR {

// Clean ARM64 NEON vector operation tags stored in Inst::imm for Op::VOp on a64.
// Keeps a64 codegen completely independent of x86 VEX/EVEX opcode bitfields.
enum class A64VOp : u32 {
    None = 0,
    // Floating-point comparisons (4s / 2d -> all-1s / all-0s mask)
    FCmEq,
    FCmGt,
    FCmGe,
    // Floating-point / integer lane conversions
    FcvtZS,   // f32x4 -> i32x4 or f64x2 -> i32x2 (in low 64b)
    ScvtF,    // i32x4 -> f32x4 or i32x2 (in low 64b) -> f64x2
    FcvtL,    // f32x2 (low 64b) -> f64x2
    FcvtN,    // f64x2 -> f32x2 (low 64b)
    // Widening / narrowing integer transforms
    Sxtl,     // low half sign-extend (8b->8h, 4h->4s, 2s->2d)
    Uxtl,     // low half zero-extend (8b->8h, 4h->4s, 2s->2d)
    Sxtl2,    // high half sign-extend
    Uxtl2,    // high half zero-extend
    Saddw,    // wide + sign-extended low half
    Uaddw,    // wide + zero-extended low half
    Saddw2,   // wide + sign-extended high half
    Uaddw2,   // wide + zero-extended high half
    Xtn,      // narrow to low half (8h->8b, 4s->4h, 2d->2s)
    Xtn2,     // narrow into high half (takes dst_lo, src_wide)
    Shrn,     // narrowing right shift by imm (8h->8b, 4s->4h, 2d->2s)
    // Widening multiply / MAC / dot product
    Smull,    // low half widening signed mul (8b->8h, 4h->4s, 2s->2d)
    Umull,    // low half widening unsigned mul
    Smull2,   // high half widening signed mul
    Umull2,   // high half widening unsigned mul
    Smlal,    // acc + low half signed widening mul (ops: acc, a, b)
    Umlal,    // acc + low half unsigned widening mul (ops: acc, a, b)
    Smlal2,   // acc + high half signed widening mul (ops: acc, a, b)
    Umlal2,   // acc + high half unsigned widening mul (ops: acc, a, b)
    Sdot,     // acc.4s + sdot(a.16b, b.16b) (ops: acc, a, b)
    Udot,     // acc.4s + udot(a.16b, b.16b) (ops: acc, a, b)
    // Integer min / max / abs / saturating / avg / high-mul
    SMin,
    SMax,
    UMin,
    UMax,
    Abs,
    SqAdd,
    UqAdd,
    SqSub,
    UqSub,
    UhAdd,
    UrhAdd,
    SMulHi16, // signed 16x16 >> 16 (8h)
    UMulHi16, // unsigned 16x16 >> 16 (8h)
    // Horizontal & pairwise reductions (result in lane 0)
    AddV,     // 16b/8h/4s horizontal sum -> lane 0
    AddP,     // i64x2 -> i64 or f64x2 -> f64 pairwise sum in lane 0
    FAddP,    // f32x4 / f64x2 vector pairwise add
    SAddLV,   // widening signed horizontal sum (16b->h, 8h->s, 4s->d)
    UAddLV,   // widening unsigned horizontal sum
    SMaxV,
    SMinV,
    UMaxV,
    UMinV,
    // Permutes, shuffles, byte/lane manipulation, variable shifts
    Rev16,
    Rev32,
    Rev64,
    Ext,      // byte extract at imm offset
    Zip1,
    Zip2,
    Uzp1,
    Uzp2,
    Trn1,
    Trn2,
    Tbl1,     // 1-reg 16-byte table lookup (pshufb equivalent)
    DupLane,  // splat lane imm of op0 across vector
    InsLane,  // insert lane from op1[src_idx] into op0[dst_idx]
    SShl,     // variable signed shift left (negative = arithmetic right)
    UShl,     // variable unsigned shift left (negative = logical right)
    ShrVar,   // variable logical right shift by non-negative lane count
    SarVar,   // variable arithmetic right shift by non-negative lane count
    MoveMaskShrn, // shrn.8b v, v, #4 (4-bit-per-byte search mask in low 64b)
    BitSelect,    // (mask, t, f) -> bsl mask, t, f
    Perm32,       // 4-lane i32 permute by 8-bit imm (pshufd imm)
};

// Encoding of A64VOp in Inst::imm:
//   bits [7:0]   : A64VOp kind
//   bits [15:8]  : lane Ty (I8/I16/I32/I64/F32/F64)
//   bits [31:16] : optional immediate (shift count, byte offset, lane idx, perm imm)
constexpr i64 a64_vop_enc(A64VOp op, Ty lane, u32 imm = 0) {
    return i64(u64(u32(op)) | (u64(u8(lane)) << 8) | (u64(imm & 0xFFFFu) << 16));
}
constexpr A64VOp a64_vop_kind(i64 enc) { return static_cast<A64VOp>(u32(enc) & 0xFFu); }
constexpr Ty a64_vop_lane(i64 enc) { return static_cast<Ty>((u32(enc) >> 8) & 0xFFu); }
constexpr u32 a64_vop_imm(i64 enc) { return (u32(enc) >> 16) & 0xFFFFu; }

}
