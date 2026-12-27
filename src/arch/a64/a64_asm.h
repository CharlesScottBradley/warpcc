// MIT License, see LICENSE
// Copyright (c) 2026 Rysana, Inc.

#pragma once
#include "support/common.h"

namespace Ftl::A64 {

constexpr u32 SP = 31, ZR = 31, FP = 29, LR = 30;

enum Cond : u32 { EQ = 0, NE, HS, LO, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };
inline Cond invert(Cond c) { return static_cast<Cond>(c ^ 1); }

inline u32 add_imm(u32 sf, u32 rd, u32 rn, u32 imm12, u32 lsl12 = 0) {
    return 0x11000000u | sf << 31 | lsl12 << 22 | (imm12 & 0xFFF) << 10 | rn << 5 | rd;
}
inline u32 adds_imm(u32 sf, u32 rd, u32 rn, u32 imm12, u32 lsl12 = 0) {
    return 0x31000000u | sf << 31 | lsl12 << 22 | (imm12 & 0xFFF) << 10 | rn << 5 | rd;
}
inline u32 sub_imm(u32 sf, u32 rd, u32 rn, u32 imm12, u32 lsl12 = 0) {
    return 0x51000000u | sf << 31 | lsl12 << 22 | (imm12 & 0xFFF) << 10 | rn << 5 | rd;
}
inline u32 subs_imm(u32 sf, u32 rd, u32 rn, u32 imm12, u32 lsl12 = 0) {
    return 0x71000000u | sf << 31 | lsl12 << 22 | (imm12 & 0xFFF) << 10 | rn << 5 | rd;
}
inline u32 cmp_imm(u32 sf, u32 rn, u32 imm12) { return subs_imm(sf, ZR, rn, imm12); }
inline u32 cmn_imm(u32 sf, u32 rn, u32 imm12) { return 0x31000000u | sf << 31 | (imm12 & 0xFFF) << 10 | rn << 5 | ZR; }
inline u32 add_reg(u32 sf, u32 rd, u32 rn, u32 rm, u32 shift = 0, u32 amt = 0) {
    return 0x0B000000u | sf << 31 | shift << 22 | rm << 16 | amt << 10 | rn << 5 | rd;
}
inline u32 adds_reg(u32 sf, u32 rd, u32 rn, u32 rm, u32 shift = 0, u32 amt = 0) {
    return 0x2B000000u | sf << 31 | shift << 22 | rm << 16 | amt << 10 | rn << 5 | rd;
}
inline u32 sub_reg(u32 sf, u32 rd, u32 rn, u32 rm, u32 shift = 0, u32 amt = 0) {
    return 0x4B000000u | sf << 31 | shift << 22 | rm << 16 | amt << 10 | rn << 5 | rd;
}
inline u32 add_ext(bool sub, u32 rd, u32 rn, u32 rm, u32 option, u32 imm3) {
    return (sub ? 0xCB200000u : 0x8B200000u) | rm << 16 | option << 13 | imm3 << 10 | rn << 5 | rd;
}
inline u32 subs_reg(u32 sf, u32 rd, u32 rn, u32 rm, u32 shift = 0, u32 amt = 0) {
    return 0x6B000000u | sf << 31 | shift << 22 | rm << 16 | amt << 10 | rn << 5 | rd;
}
inline u32 adc(u32 sf, u32 rd, u32 rn, u32 rm) { return 0x1A000000u | sf << 31 | rm << 16 | rn << 5 | rd; }
inline u32 sbc(u32 sf, u32 rd, u32 rn, u32 rm) { return 0x5A000000u | sf << 31 | rm << 16 | rn << 5 | rd; }
inline u32 cmp_reg(u32 sf, u32 rn, u32 rm) { return subs_reg(sf, ZR, rn, rm); }
inline u32 mov_sp(u32 rd, u32 rn) { return add_imm(1, rd, rn, 0); }

enum class Logic : u32 { And = 0x0A000000, Orr = 0x2A000000, Eor = 0x4A000000, Ands = 0x6A000000 };
inline u32 logic_reg(Logic op, u32 sf, u32 rd, u32 rn, u32 rm, bool invert_rm = false, u32 shift = 0, u32 amt = 0) {
    return u32(op) | sf << 31 | shift << 22 | u32{invert_rm} << 21 | rm << 16 | amt << 10 | rn << 5 | rd;
}
inline u32 mov_reg(u32 sf, u32 rd, u32 rm) { return logic_reg(Logic::Orr, sf, rd, ZR, rm); }
inline u32 mvn(u32 sf, u32 rd, u32 rm) { return logic_reg(Logic::Orr, sf, rd, ZR, rm, true); }
inline i32 bitmask_imm(u64 v, u32 sf) {
    if (!sf) v = (v & 0xFFFFFFFFu) | v << 32;
    if (v == 0 || v == ~u64{0}) return -1;
    u32 size = 64;
    while (size > 2) {
        u32 h = size / 2;
        u64 mask = (u64{1} << h) - 1;
        if ((v & mask) != ((v >> h) & mask)) break;
        size = h;
    }
    u64 emask = size == 64 ? ~u64{0} : (u64{1} << size) - 1;
    u64 e = v & emask;
    for (u32 r = 0; r < size; ++r) {
        u64 rot = r == 0 ? e : ((e >> r) | (e << (size - r))) & emask;
        if (rot & 1 && ((rot + 1) & rot) == 0) {
            u32 ones = u32(__builtin_popcountll(rot));
            u32 immr = (size - r) % size;
            u32 imms = (~(size * 2 - 1) & 0x3F) | (ones - 1);
            u32 n = size == 64 ? 1 : 0;
            return i32(n << 12 | immr << 6 | (imms & 0x3F));
        }
    }
    return -1;
}
inline u32 logic_imm(Logic op, u32 sf, u32 rd, u32 rn, u32 nimm) {
    u32 opc = u32(op) >> 29;
    return 0x12000000u | sf << 31 | opc << 29 | nimm << 10 | rn << 5 | rd;
}

inline u32 movz(u32 sf, u32 rd, u32 imm16, u32 hw = 0) { return 0x52800000u | sf << 31 | hw << 21 | (imm16 & 0xFFFF) << 5 | rd; }
inline u32 movn(u32 sf, u32 rd, u32 imm16, u32 hw = 0) { return 0x12800000u | sf << 31 | hw << 21 | (imm16 & 0xFFFF) << 5 | rd; }
inline u32 movk(u32 sf, u32 rd, u32 imm16, u32 hw = 0) { return 0x72800000u | sf << 31 | hw << 21 | (imm16 & 0xFFFF) << 5 | rd; }

inline u32 madd(u32 sf, u32 rd, u32 rn, u32 rm, u32 ra) { return 0x1B000000u | sf << 31 | rm << 16 | ra << 10 | rn << 5 | rd; }
inline u32 msub(u32 sf, u32 rd, u32 rn, u32 rm, u32 ra) {
    return 0x1B008000u | sf << 31 | rm << 16 | ra << 10 | rn << 5 | rd;
}
inline u32 mul(u32 sf, u32 rd, u32 rn, u32 rm) { return madd(sf, rd, rn, rm, ZR); }
inline u32 smulh(u32 rd, u32 rn, u32 rm) { return 0x9B407C00u | rm << 16 | rn << 5 | rd; }
inline u32 umulh(u32 rd, u32 rn, u32 rm) { return 0x9BC07C00u | rm << 16 | rn << 5 | rd; }
inline u32 sdiv(u32 sf, u32 rd, u32 rn, u32 rm) { return 0x1AC00C00u | sf << 31 | rm << 16 | rn << 5 | rd; }
inline u32 udiv(u32 sf, u32 rd, u32 rn, u32 rm) { return 0x1AC00800u | sf << 31 | rm << 16 | rn << 5 | rd; }
inline u32 lslv(u32 sf, u32 rd, u32 rn, u32 rm) { return 0x1AC02000u | sf << 31 | rm << 16 | rn << 5 | rd; }
inline u32 lsrv(u32 sf, u32 rd, u32 rn, u32 rm) { return 0x1AC02400u | sf << 31 | rm << 16 | rn << 5 | rd; }
inline u32 asrv(u32 sf, u32 rd, u32 rn, u32 rm) { return 0x1AC02800u | sf << 31 | rm << 16 | rn << 5 | rd; }
inline u32 rorv(u32 sf, u32 rd, u32 rn, u32 rm) { return 0x1AC02C00u | sf << 31 | rm << 16 | rn << 5 | rd; }
inline u32 rbit(u32 sf, u32 rd, u32 rn) { return 0x5AC00000u | sf << 31 | rn << 5 | rd; }
inline u32 rev(u32 sf, u32 rd, u32 rn) { return (sf ? 0xDAC00C00u : 0x5AC00800u) | rn << 5 | rd; }
inline u32 clz(u32 sf, u32 rd, u32 rn) { return 0x5AC01000u | sf << 31 | rn << 5 | rd; }
inline u32 sbfm(u32 sf, u32 rd, u32 rn, u32 immr, u32 imms) {
    return 0x13000000u | sf << 31 | sf << 22 | immr << 16 | imms << 10 | rn << 5 | rd;
}
inline u32 ubfm(u32 sf, u32 rd, u32 rn, u32 immr, u32 imms) {
    return 0x53000000u | sf << 31 | sf << 22 | immr << 16 | imms << 10 | rn << 5 | rd;
}
inline u32 lsl_imm(u32 sf, u32 rd, u32 rn, u32 s) {
    u32 w = sf ? 64 : 32;
    return ubfm(sf, rd, rn, (w - s) % w, w - 1 - s);
}
inline u32 lsr_imm(u32 sf, u32 rd, u32 rn, u32 s) { return ubfm(sf, rd, rn, s, sf ? 63 : 31); }
inline u32 asr_imm(u32 sf, u32 rd, u32 rn, u32 s) { return sbfm(sf, rd, rn, s, sf ? 63 : 31); }
inline u32 ror_imm(u32 sf, u32 rd, u32 rn, u32 s) {
    return (sf ? 0x93C00000u : 0x13800000u) | rn << 16 | s << 10 | rn << 5 | rd;
}
inline u32 sxtb(u32 sf, u32 rd, u32 rn) { return sbfm(sf, rd, rn, 0, 7); }
inline u32 sxth(u32 sf, u32 rd, u32 rn) { return sbfm(sf, rd, rn, 0, 15); }
inline u32 sxtw(u32 rd, u32 rn) { return sbfm(1, rd, rn, 0, 31); }
inline u32 uxtb(u32 rd, u32 rn) { return ubfm(0, rd, rn, 0, 7); }
inline u32 uxth(u32 rd, u32 rn) { return ubfm(0, rd, rn, 0, 15); }
inline u32 csel(u32 sf, u32 rd, u32 rn, u32 rm, Cond c) { return 0x1A800000u | sf << 31 | rm << 16 | c << 12 | rn << 5 | rd; }
inline u32 csinc(u32 sf, u32 rd, u32 rn, u32 rm, Cond c) {
    return 0x1A800400u | sf << 31 | rm << 16 | c << 12 | rn << 5 | rd;
}
inline u32 cset(u32 sf, u32 rd, Cond c) { return csinc(sf, rd, ZR, ZR, invert(c)); }
inline u32 csneg(u32 sf, u32 rd, u32 rn, u32 rm, Cond c) { return 0x5A800400u | sf << 31 | rm << 16 | c << 12 | rn << 5 | rd; }
inline u32 ccmp_reg(u32 sf, u32 rn, u32 rm, u32 nzcv, Cond c) { return 0x7A400000u | sf << 31 | rm << 16 | c << 12 | rn << 5 | nzcv; }
inline u32 ccmp_imm(u32 sf, u32 rn, u32 imm5, u32 nzcv, Cond c) { return ccmp_reg(sf, rn, imm5, nzcv, c) | 1u << 11; }
inline u32 ccmn_imm(u32 sf, u32 rn, u32 imm5, u32 nzcv, Cond c) { return ccmp_imm(sf, rn, imm5, nzcv, c) & ~(1u << 30); }
inline u32 nzcv_failing(Cond c) {
    static constexpr u32 f[] = {0b0000, 0b0100, 0b0000, 0b0010, 0b0000, 0b1000, 0b0000, 0b0001,
                                0b0000, 0b0010, 0b1000, 0b0000, 0b0100, 0b0000};
    return f[c];
}

inline u32 b(i64 off) { return 0x14000000u | (u32(off >> 2) & 0x3FFFFFF); }
inline u32 bl(i64 off) { return 0x94000000u | (u32(off >> 2) & 0x3FFFFFF); }
inline u32 b_cond(Cond c, i64 off) { return 0x54000000u | (u32(off >> 2) & 0x7FFFF) << 5 | c; }
inline u32 cbz(u32 sf, u32 rt, i64 off) { return 0x34000000u | sf << 31 | (u32(off >> 2) & 0x7FFFF) << 5 | rt; }
inline u32 tbz(u32 rt, u32 bit, i64 off) {
    return 0x36000000u | (bit >> 5) << 31 | (bit & 31) << 19 | (u32(off >> 2) & 0x3FFF) << 5 | rt;
}
inline u32 tbnz(u32 rt, u32 bit, i64 off) { return tbz(rt, bit, off) | 1u << 24; }
inline u32 cbnz(u32 sf, u32 rt, i64 off) {
    return 0x35000000u | sf << 31 | (u32(off >> 2) & 0x7FFFF) << 5 | rt;
}
inline u32 br(u32 rn) { return 0xD61F0000u | rn << 5; }
inline u32 ret() { return 0xD65F03C0u; }
inline u32 adr(u32 rd, i64 off) {
    auto o = u32(off);
    return 0x10000000u | (o & 3) << 29 | ((o >> 2) & 0x7FFFF) << 5 | rd;
}

inline u32 ldst_size(u32 size, u32 opc) { return (size & 3) << 30 | (opc | (size >> 2) << 1) << 22; }
inline u32 ldst_uimm(u32 size, u32 opc, bool fp, u32 rt, u32 rn, u32 byte_off) {
    return ldst_size(size, opc) | 0x39000000u | u32{fp} << 26 | ((byte_off >> size) & 0xFFF) << 10 | rn << 5 | rt;
}
inline u32 prfm(u32 op, u32 rn) { return 0xF9800000u | rn << 5 | op; }
inline u32 ldst_unscaled(u32 size, u32 opc, bool fp, u32 rt, u32 rn, i32 off) {
    return ldst_size(size, opc) | 0x38000000u | u32{fp} << 26 | (u32(off) & 0x1FF) << 12 | rn << 5 | rt;
}
inline u32 ldst_post(u32 size, u32 opc, bool fp, u32 rt, u32 rn, i32 off) {
    return ldst_unscaled(size, opc, fp, rt, rn, off) | 0x400;
}
inline u32 ldst_pre(u32 size, u32 opc, bool fp, u32 rt, u32 rn, i32 off) {
    return ldst_unscaled(size, opc, fp, rt, rn, off) | 0xC00;
}
inline u32 ldst_reg(u32 size, u32 opc, bool fp, u32 rt, u32 rn, u32 rm, bool scaled = false, u32 option = 3) {
    return ldst_size(size, opc) | 0x38200800u | u32{fp} << 26 | rm << 16 | option << 13 | u32{scaled} << 12 | rn << 5 | rt;
}
inline u32 ldstp(bool load, bool fp, u32 mode, u32 rt, u32 rt2, u32 rn, i32 off) {
    return (fp ? 0x6C000000u : 0xA8000000u) | mode << 23 | u32{load} << 22 | (u32(off / 8) & 0x7F) << 15
        | rt2 << 10 | rn << 5 | rt;
}
inline u32 ldstp_w(bool load, bool fp, u32 rt, u32 rt2, u32 rn, i32 off) {
    return (fp ? 0x2D000000u : 0x29000000u) | u32{load} << 22 | (u32(off / 4) & 0x7F) << 15 | rt2 << 10 | rn << 5 | rt;
}
inline u32 ldstp_q(bool load, u32 mode, u32 rt, u32 rt2, u32 rn, i32 off) {
    return 0xAC000000u | mode << 23 | u32{load} << 22 | (u32(off / 16) & 0x7F) << 15 | rt2 << 10 | rn << 5 | rt;
}
inline i32 fp_imm8(u64 bits, bool dbl) {
    u32 low = dbl ? 48 : 19, rep = dbl ? 8 : 5;
    if (bits & ((u64{1} << low) - 1)) return -1;
    if (!dbl && bits >> 32) return -1;
    u32 top = dbl ? 63 : 31, b = u32(bits >> (top - 2)) & 1;
    u64 bs = (bits >> (low + 6)) & ((u64{1} << rep) - 1);
    if (((bits >> (top - 1)) & 1) == b || bs != (b ? (u64{1} << rep) - 1 : 0)) return -1;
    return i32((bits >> top) << 7 | b << 6 | ((bits >> low) & 0x3F));
}
inline u32 fmov_imm(u32 dbl, u32 rd, u32 imm8) { return 0x1E201000u | dbl << 22 | imm8 << 13 | rd; }
inline u32 ldar(u32 size, u32 rt, u32 rn) { return size << 30 | 0x08DFFC00u | rn << 5 | rt; }
inline u32 stlr(u32 size, u32 rt, u32 rn) { return size << 30 | 0x089FFC00u | rn << 5 | rt; }
inline u32 ldaxr(u32 size, u32 rt, u32 rn) { return size << 30 | 0x085FFC00u | rn << 5 | rt; }
inline u32 stlxr(u32 size, u32 rs, u32 rt, u32 rn) { return size << 30 | 0x0800FC00u | rs << 16 | rn << 5 | rt; }
inline u32 cas(u32 size, u32 ar, u32 rs, u32 rt, u32 rn) {
    return size << 30 | 0x08A07C00u | ((ar >> 1) & 1) << 22 | (ar & 1) << 15 | rs << 16 | rn << 5 | rt;
}
inline u32 casal(u32 size, u32 rs, u32 rt, u32 rn) { return cas(size, 3, rs, rt, rn); }
inline u32 caspal(u32 rs, u32 rt, u32 rn) { return 0x4860FC00u | rs << 16 | rn << 5 | rt; }
inline u32 swp(u32 size, u32 ar, u32 rs, u32 rt, u32 rn) {
    return size << 30 | 0x38208000u | (ar & 3) << 22 | rs << 16 | rn << 5 | rt;
}
inline u32 swpal(u32 size, u32 rs, u32 rt, u32 rn) { return swp(size, 3, rs, rt, rn); }
enum class LdOp : u32 { Add = 0, Clr = 1, Eor = 2, Set = 3 };
inline u32 ldop(LdOp op, u32 size, u32 ar, u32 rs, u32 rt, u32 rn) {
    return size << 30 | 0x38200000u | (ar & 3) << 22 | rs << 16 | u32(op) << 12 | rn << 5 | rt;
}
inline u32 ldopal(LdOp op, u32 size, u32 rs, u32 rt, u32 rn) { return ldop(op, size, 3, rs, rt, rn); }
inline u32 svc0() { return 0xD4000001u; }
inline u32 nop() { return 0xD503201Fu; }
inline u32 yield() { return 0xD503203Fu; }
inline u32 dmb_ish() { return 0xD5033BBFu; }
inline u32 brk0() { return 0xD4200000u; }
inline u32 mrs_tpidr(u32 rt) { return 0xD53BD040u | rt; }
inline u32 msr_tpidr(u32 rt) { return 0xD51BD040u | rt; }
inline u32 mrs_tpidrro(u32 rt) { return 0xD53BD060u | rt; }
inline u32 mrs_fpcr(u32 rt) { return 0xD53B4400u | rt; }
inline u32 msr_fpcr(u32 rt) { return 0xD51B4400u | rt; }
inline u32 mrs_fpsr(u32 rt) { return 0xD53B4420u | rt; }
inline u32 msr_fpsr(u32 rt) { return 0xD51B4420u | rt; }

enum class FBin : u32 { Mul = 0x0800, Div = 0x1800, Add = 0x2800, Sub = 0x3800, Max = 0x4800, Min = 0x5800 };
inline u32 fbin(FBin op, u32 dbl, u32 rd, u32 rn, u32 rm) {
    return 0x1E200000u | dbl << 22 | rm << 16 | u32(op) | rn << 5 | rd;
}
enum class FpUnary : u32 { Mov = 0x4000, Abs = 0xC000, Neg = 0x14000, Sqrt = 0x1C000, RintN = 0x44000, RintP = 0x4C000,
    RintM = 0x54000, RintZ = 0x5C000, RintA = 0x64000, RintX = 0x74000, RintI = 0x7C000 };
inline u32 fp_unary(FpUnary op, u32 dbl, u32 rd, u32 rn) {
    return 0x1E200000u | dbl << 22 | u32(op) | rn << 5 | rd;
}
inline u32 fcvt_d_s(u32 rd, u32 rn) { return 0x1E22C000u | rn << 5 | rd; }
inline u32 fcvt_s_d(u32 rd, u32 rn) { return 0x1E624000u | rn << 5 | rd; }
inline u32 fcmp(u32 dbl, u32 rn, u32 rm) { return 0x1E202000u | dbl << 22 | rm << 16 | rn << 5; }
inline u32 fcmpe(u32 dbl, u32 rn, u32 rm) { return fcmp(dbl, rn, rm) | 0x10; }
inline u32 fcsel(u32 dbl, u32 rd, u32 rn, u32 rm, Cond c) {
    return 0x1E200C00u | dbl << 22 | rm << 16 | c << 12 | rn << 5 | rd;
}
inline u32 fmadd(u32 dbl, u32 rd, u32 rn, u32 rm, u32 ra) {
    return 0x1F000000u | dbl << 22 | rm << 16 | ra << 10 | rn << 5 | rd;
}
inline u32 fmsub(u32 dbl, u32 rd, u32 rn, u32 rm, u32 ra) {
    return 0x1F008000u | dbl << 22 | rm << 16 | ra << 10 | rn << 5 | rd;
}
inline u32 fnmadd(u32 dbl, u32 rd, u32 rn, u32 rm, u32 ra) {
    return 0x1F200000u | dbl << 22 | rm << 16 | ra << 10 | rn << 5 | rd;
}
inline u32 fnmsub(u32 dbl, u32 rd, u32 rn, u32 rm, u32 ra) {
    return 0x1F208000u | dbl << 22 | rm << 16 | ra << 10 | rn << 5 | rd;
}
inline u32 scvtf(u32 sf, u32 dbl, u32 rd, u32 rn) { return 0x1E220000u | sf << 31 | dbl << 22 | rn << 5 | rd; }
inline u32 ucvtf(u32 sf, u32 dbl, u32 rd, u32 rn) { return 0x1E230000u | sf << 31 | dbl << 22 | rn << 5 | rd; }
inline u32 fcvtzs(u32 sf, u32 dbl, u32 rd, u32 rn) { return 0x1E380000u | sf << 31 | dbl << 22 | rn << 5 | rd; }
inline u32 fmov_to_gpr(u32 sf, u32 rd, u32 vn) { return (sf ? 0x9E660000u : 0x1E260000u) | vn << 5 | rd; }
inline u32 fmov_from_gpr(u32 sf, u32 vd, u32 rn) { return (sf ? 0x9E670000u : 0x1E270000u) | rn << 5 | vd; }
enum class VOp3 : u32 { FAdd = 0x4E20D400, FSub = 0x4EA0D400, FMul = 0x6E20DC00, FDiv = 0x6E20FC00, Orr = 0x4EA01C00 };
inline u32 vop3(VOp3 op, u32 dbl, u32 rd, u32 rn, u32 rm) { return u32(op) | dbl << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vfsqrt(u32 dbl, u32 rd, u32 rn) { return 0x6EA1F800u | dbl << 22 | rn << 5 | rd; }
inline u32 vmov(u32 rd, u32 rn) { return vop3(VOp3::Orr, 0, rd, rn, rn); }
inline u32 vdup_lane0(u32 dbl, u32 rd, u32 rn) { return (dbl ? 0x4E080400u : 0x4E040400u) | rn << 5 | rd; }
inline u32 vdup_byte(u32 rd, u32 rn) { return 0x4E010C00u | rn << 5 | rd; }
inline u32 vmovi_zero(u32 rd) { return 0x6F00E400u | rd; }
inline u32 vmovi_16b(u32 rd, u32 imm8) {
    return 0x4F00E400u | ((imm8 >> 5) & 7u) << 16 | (imm8 & 31u) << 5 | rd;
}
inline u32 vins_d1(u32 rd, u32 rn) { return 0x4E181C00u | rn << 5 | rd; }
inline u32 cnt8b(u32 vd, u32 vn) { return 0x0E205800u | vn << 5 | vd; }
inline u32 addv8b(u32 vd, u32 vn) { return 0x0E31B800u | vn << 5 | vd; }

// ---- ARM64 Advanced SIMD (NEON) 128-bit & widening/narrowing/DotProd encoders ----
// sz: 0=B(16b), 1=H(8h), 2=S(4s), 3=D(2d)
inline u32 vadd(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E208400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vsub(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E208400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vmul(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E209C00u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vmla(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E209400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vmls(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E209400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vand(u32 rd, u32 rn, u32 rm) { return 0x4E201C00u | rm << 16 | rn << 5 | rd; }
inline u32 vbic(u32 rd, u32 rn, u32 rm) { return 0x4E601C00u | rm << 16 | rn << 5 | rd; }
inline u32 vorr(u32 rd, u32 rn, u32 rm) { return 0x4EA01C00u | rm << 16 | rn << 5 | rd; }
inline u32 veor(u32 rd, u32 rn, u32 rm) { return 0x6E201C00u | rm << 16 | rn << 5 | rd; }
inline u32 vbsl(u32 rd, u32 rn, u32 rm) { return 0x6E601C00u | rm << 16 | rn << 5 | rd; }
inline u32 vbit(u32 rd, u32 rn, u32 rm) { return 0x6EA01C00u | rm << 16 | rn << 5 | rd; }
inline u32 vbif(u32 rd, u32 rn, u32 rm) { return 0x6EE01C00u | rm << 16 | rn << 5 | rd; }
inline u32 vmvn(u32 rd, u32 rn) { return 0x6E205800u | rn << 5 | rd; }
inline u32 vneg(u32 sz, u32 rd, u32 rn) { return 0x6E20B800u | sz << 22 | rn << 5 | rd; }
inline u32 vabs(u32 sz, u32 rd, u32 rn) { return 0x4E20B800u | sz << 22 | rn << 5 | rd; }

inline u32 vcmeq(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E208C00u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vcmgt(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E203400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vcmge(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E203C00u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vcmhi(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E203400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vcmhs(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E203C00u | sz << 22 | rm << 16 | rn << 5 | rd; }

inline u32 vsmax(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E206400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vsmin(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E206C00u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vumax(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E206400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vumin(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E206C00u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vsqadd(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E200C00u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vuqadd(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E200C00u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vsqsub(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E202C00u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vuqsub(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E202C00u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vuhadd(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E200400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vurhadd(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E201400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vuabd(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E207400u | sz << 22 | rm << 16 | rn << 5 | rd; }

inline u32 vshl_imm(u32 sz, u32 rd, u32 rn, u32 amt) {
    u32 imm = (8u << sz) + amt;
    return 0x4F005400u | imm << 16 | rn << 5 | rd;
}
inline u32 vsshr_imm(u32 sz, u32 rd, u32 rn, u32 amt) {
    u32 imm = (16u << sz) - amt;
    return 0x4F000400u | imm << 16 | rn << 5 | rd;
}
inline u32 vushr_imm(u32 sz, u32 rd, u32 rn, u32 amt) {
    u32 imm = (16u << sz) - amt;
    return 0x6F000400u | imm << 16 | rn << 5 | rd;
}
inline u32 vshrn(u32 dst_sz, bool hi, u32 rd, u32 rn, u32 amt) {
    u32 imm = (16u << dst_sz) - amt;
    return 0x0F008400u | u32{hi} << 30 | imm << 16 | rn << 5 | rd;
}
inline u32 vsshl(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E204400u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vushl(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x6E204400u | sz << 22 | rm << 16 | rn << 5 | rd; }

// Widening / narrowing / DotProd
inline u32 vsxtl(u32 src_sz, bool hi, u32 rd, u32 rn) {
    return 0x0F00A400u | u32{hi} << 30 | (8u << src_sz) << 16 | rn << 5 | rd;
}
inline u32 vuxtl(u32 src_sz, bool hi, u32 rd, u32 rn) {
    return 0x2F00A400u | u32{hi} << 30 | (8u << src_sz) << 16 | rn << 5 | rd;
}
inline u32 vxtn(u32 dst_sz, bool hi, u32 rd, u32 rn) {
    return 0x0E212800u | u32{hi} << 30 | dst_sz << 22 | rn << 5 | rd;
}
inline u32 vsaddw(u32 src_sz, bool hi, u32 rd, u32 rn, u32 rm) {
    return 0x0E201000u | u32{hi} << 30 | src_sz << 22 | rm << 16 | rn << 5 | rd;
}
inline u32 vuaddw(u32 src_sz, bool hi, u32 rd, u32 rn, u32 rm) {
    return 0x2E201000u | u32{hi} << 30 | src_sz << 22 | rm << 16 | rn << 5 | rd;
}
inline u32 vsmull(u32 src_sz, bool hi, u32 rd, u32 rn, u32 rm) {
    return 0x0E20C000u | u32{hi} << 30 | src_sz << 22 | rm << 16 | rn << 5 | rd;
}
inline u32 vumull(u32 src_sz, bool hi, u32 rd, u32 rn, u32 rm) {
    return 0x2E20C000u | u32{hi} << 30 | src_sz << 22 | rm << 16 | rn << 5 | rd;
}
inline u32 vsmlal(u32 src_sz, bool hi, u32 rd, u32 rn, u32 rm) {
    return 0x0E208000u | u32{hi} << 30 | src_sz << 22 | rm << 16 | rn << 5 | rd;
}
inline u32 vumlal(u32 src_sz, bool hi, u32 rd, u32 rn, u32 rm) {
    return 0x2E208000u | u32{hi} << 30 | src_sz << 22 | rm << 16 | rn << 5 | rd;
}
inline u32 vsdot(u32 rd, u32 rn, u32 rm) { return 0x4E809400u | rm << 16 | rn << 5 | rd; }
inline u32 vudot(u32 rd, u32 rn, u32 rm) { return 0x6E809400u | rm << 16 | rn << 5 | rd; }
inline u32 vuaddlp(u32 src_sz, u32 rd, u32 rn) { return 0x6E202800u | src_sz << 22 | rn << 5 | rd; }
inline u32 vsaddlp(u32 src_sz, u32 rd, u32 rn) { return 0x4E202800u | src_sz << 22 | rn << 5 | rd; }
inline u32 vuadalp(u32 src_sz, u32 rd, u32 rn) { return 0x6E206800u | src_sz << 22 | rn << 5 | rd; }

// Horizontal & pairwise reductions
inline u32 vaddv(u32 sz, u32 rd, u32 rn) { return 0x4E31B800u | sz << 22 | rn << 5 | rd; }
inline u32 vsaddlv(u32 sz, u32 rd, u32 rn) { return 0x4E303800u | sz << 22 | rn << 5 | rd; }
inline u32 vuaddlv(u32 sz, u32 rd, u32 rn) { return 0x6E303800u | sz << 22 | rn << 5 | rd; }
inline u32 vsmaxv(u32 sz, u32 rd, u32 rn) { return 0x4E30A800u | sz << 22 | rn << 5 | rd; }
inline u32 vsminv(u32 sz, u32 rd, u32 rn) { return 0x4E31A800u | sz << 22 | rn << 5 | rd; }
inline u32 vumaxv(u32 sz, u32 rd, u32 rn) { return 0x6E30A800u | sz << 22 | rn << 5 | rd; }
inline u32 vuminv(u32 sz, u32 rd, u32 rn) { return 0x6E31A800u | sz << 22 | rn << 5 | rd; }
inline u32 vaddp(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E20BC00u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vaddp_d(u32 rd, u32 rn) { return 0x5EF1B800u | rn << 5 | rd; }
inline u32 vfaddp_d(u32 rd, u32 rn) { return 0x7E70D800u | rn << 5 | rd; }
inline u32 vfaddp_s(u32 rd, u32 rn) { return 0x7E30D800u | rn << 5 | rd; }
inline u32 vfaddp(u32 dbl, u32 rd, u32 rn, u32 rm) { return 0x6E20D400u | dbl << 22 | rm << 16 | rn << 5 | rd; }

// Floating-point NEON (dbl: 0=4s, 1=2d)
inline u32 vfmla(u32 dbl, u32 rd, u32 rn, u32 rm) { return 0x4E20CC00u | dbl << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vfmls(u32 dbl, u32 rd, u32 rn, u32 rm) { return 0x4EA0CC00u | dbl << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vfabs(u32 dbl, u32 rd, u32 rn) { return 0x4EA0F800u | dbl << 22 | rn << 5 | rd; }
inline u32 vfneg(u32 dbl, u32 rd, u32 rn) { return 0x6EA0F800u | dbl << 22 | rn << 5 | rd; }
inline u32 vfcmeq(u32 dbl, u32 rd, u32 rn, u32 rm) { return 0x4E20E400u | dbl << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vfcmge(u32 dbl, u32 rd, u32 rn, u32 rm) { return 0x6E20E400u | dbl << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vfcmgt(u32 dbl, u32 rd, u32 rn, u32 rm) { return 0x6EA0E400u | dbl << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vfcvtzs(u32 dbl, u32 rd, u32 rn) { return 0x4EA1B800u | dbl << 22 | rn << 5 | rd; }
inline u32 vscvtf(u32 dbl, u32 rd, u32 rn) { return 0x4E21D800u | dbl << 22 | rn << 5 | rd; }
inline u32 vfcvtl(bool hi, u32 rd, u32 rn) { return 0x0E617800u | u32{hi} << 30 | rn << 5 | rd; }
inline u32 vfcvtn(bool hi, u32 rd, u32 rn) { return 0x0E616800u | u32{hi} << 30 | rn << 5 | rd; }

// Dup / insert / extract / permute / table lookup / ld1 / st1
inline u32 vdup_gpr(u32 sz, u32 rd, u32 rn) { return 0x4E000C00u | (1u << sz) << 16 | rn << 5 | rd; }
inline u32 vdup_lane(u32 sz, u32 rd, u32 rn, u32 idx) {
    u32 imm5 = (idx << (sz + 1)) | (1u << sz);
    return 0x4E000400u | imm5 << 16 | rn << 5 | rd;
}
inline u32 vins_gpr(u32 sz, u32 rd, u32 idx, u32 rn) {
    u32 imm5 = (idx << (sz + 1)) | (1u << sz);
    return 0x4E001C00u | imm5 << 16 | rn << 5 | rd;
}
inline u32 vins_lane(u32 sz, u32 rd, u32 dst_idx, u32 rn, u32 src_idx) {
    u32 imm5 = (dst_idx << (sz + 1)) | (1u << sz);
    u32 imm4 = src_idx << sz;
    return 0x6E000400u | imm5 << 16 | imm4 << 11 | rn << 5 | rd;
}
inline u32 vumov(u32 sz, u32 rd, u32 rn, u32 idx) {
    u32 imm5 = (idx << (sz + 1)) | (1u << sz);
    return (sz == 3 ? 0x4E003C00u : 0x0E003C00u) | imm5 << 16 | rn << 5 | rd;
}
inline u32 vsmov(u32 sf, u32 sz, u32 rd, u32 rn, u32 idx) {
    u32 imm5 = (idx << (sz + 1)) | (1u << sz);
    return (sf ? 0x4E002C00u : 0x0E002C00u) | imm5 << 16 | rn << 5 | rd;
}
inline u32 vext(u32 rd, u32 rn, u32 rm, u32 imm4) {
    return 0x6E000000u | rm << 16 | (imm4 & 15u) << 11 | rn << 5 | rd;
}
inline u32 vrev64(u32 sz, u32 rd, u32 rn) { return 0x4E200800u | sz << 22 | rn << 5 | rd; }
inline u32 vrev32(u32 sz, u32 rd, u32 rn) { return 0x6E200800u | sz << 22 | rn << 5 | rd; }
inline u32 vrev16(u32 rd, u32 rn) { return 0x4E201800u | rn << 5 | rd; }
inline u32 vuzp1(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E001800u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vtrn1(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E002800u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vzip1(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E003800u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vuzp2(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E005800u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vtrn2(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E006800u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vzip2(u32 sz, u32 rd, u32 rn, u32 rm) { return 0x4E007800u | sz << 22 | rm << 16 | rn << 5 | rd; }
inline u32 vtbl1(u32 rd, u32 rn, u32 rm) { return 0x4E000000u | rm << 16 | rn << 5 | rd; }
inline u32 vld1(u32 sz, u32 rt, u32 rn) { return 0x4C407000u | sz << 10 | rn << 5 | rt; }
inline u32 vst1(u32 sz, u32 rt, u32 rn) { return 0x4C007000u | sz << 10 | rn << 5 | rt; }

struct A64Asm {
    Vec<u8> code;
    [[nodiscard]] usize pos() const { return code.size(); }
    void ins(u32 w) {
        for (int k = 0; k < 4; ++k) code.push_back(u8(w >> (8 * k)));
    }
    static_assert(std::endian::native == std::endian::little, "set() stores the word's host bytes");
    void set(usize p, u32 w) { std::memcpy(&code[p], &w, 4); }
    void mov_imm(u32 sf, u32 rd, u64 v) {
        u32 n = sf ? 4 : 2;
        if (!sf) v &= 0xFFFFFFFFu;
        u64 all = sf ? ~u64{0} : 0xFFFFFFFFu;
        int zeros = 0, ones = 0;
        for (u32 k = 0; k < n; ++k) {
            u32 h = (v >> (16 * k)) & 0xFFFF;
            zeros += h == 0, ones += h == 0xFFFF;
        }
        if (zeros < int(n) - 1 && ones < int(n) - 1)
            if (i32 m = bitmask_imm(v, sf); m >= 0) return ins(logic_imm(Logic::Orr, sf, rd, 31, u32(m)));
        bool inv = ones > zeros;
        u64 base = inv ? all : 0;
        bool first = true;
        for (u32 k = 0; k < n; ++k) {
            u32 h = (v >> (16 * k)) & 0xFFFF;
            if (h == ((base >> (16 * k)) & 0xFFFF)) continue;
            if (first) ins(inv ? movn(sf, rd, ~h & 0xFFFF, k) : movz(sf, rd, h, k));
            else ins(movk(sf, rd, h, k));
            first = false;
        }
        if (first) ins(inv ? movn(sf, rd, 0, 0) : movz(sf, rd, 0, 0));
    }
};

}
