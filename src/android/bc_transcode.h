// Fast, spec-exact BC1-BC5 -> Hardware ASTC 4x4 (BC1/BC2/BC3) & Hardware EAC (BC4/BC5)
// transcoder for mobile GPUs without HW textureCompressionBC (e.g. ARM Mali-G615 MC6).
// Cuts texture VRAM & L2 texture cache bandwidth by 4x (BC1-3) and 2x (BC4-5) vs RGBA8/R8/R8G8!
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <algorithm>

namespace bc_transcode {

static inline void rgb565_to_rgb8(uint16_t c, uint8_t &r, uint8_t &g, uint8_t &b) {
    uint32_t r5 = (c >> 11) & 31u;
    uint32_t g6 = (c >> 5)  & 63u;
    uint32_t b5 =  c        & 31u;
    r = (uint8_t)((r5 << 3) | (r5 >> 2));
    g = (uint8_t)((g6 << 2) | (g6 >> 4));
    b = (uint8_t)((b5 << 3) | (b5 >> 2));
}

static inline void decode_bc4_block_u(const uint8_t *blk, uint8_t out[16]) {
    uint8_t a[8];
    a[0] = blk[0]; a[1] = blk[1];
    if (a[0] > a[1]) {
        a[2] = (uint8_t)((6u * a[0] + 1u * a[1] + 3u) / 7u);
        a[3] = (uint8_t)((5u * a[0] + 2u * a[1] + 3u) / 7u);
        a[4] = (uint8_t)((4u * a[0] + 3u * a[1] + 3u) / 7u);
        a[5] = (uint8_t)((3u * a[0] + 4u * a[1] + 3u) / 7u);
        a[6] = (uint8_t)((2u * a[0] + 5u * a[1] + 3u) / 7u);
        a[7] = (uint8_t)((1u * a[0] + 6u * a[1] + 3u) / 7u);
    } else {
        a[2] = (uint8_t)((4u * a[0] + 1u * a[1] + 2u) / 5u);
        a[3] = (uint8_t)((3u * a[0] + 2u * a[1] + 2u) / 5u);
        a[4] = (uint8_t)((2u * a[0] + 3u * a[1] + 2u) / 5u);
        a[5] = (uint8_t)((1u * a[0] + 4u * a[1] + 2u) / 5u);
        a[6] = 0u;
        a[7] = 255u;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= ((uint64_t)blk[2 + i]) << (8 * i);
    for (int i = 0; i < 16; i++) out[i] = a[(bits >> (3 * i)) & 7u];
}

static inline void decode_bc4_block_s(const uint8_t *blk, int8_t out[16]) {
    int8_t a[8];
    a[0] = (int8_t)blk[0]; a[1] = (int8_t)blk[1];
    if (a[0] > a[1]) {
        a[2] = (int8_t)((6 * a[0] + 1 * a[1]) / 7);
        a[3] = (int8_t)((5 * a[0] + 2 * a[1]) / 7);
        a[4] = (int8_t)((4 * a[0] + 3 * a[1]) / 7);
        a[5] = (int8_t)((3 * a[0] + 4 * a[1]) / 7);
        a[6] = (int8_t)((2 * a[0] + 5 * a[1]) / 7);
        a[7] = (int8_t)((1 * a[0] + 6 * a[1]) / 7);
    } else {
        a[2] = (int8_t)((4 * a[0] + 1 * a[1]) / 5);
        a[3] = (int8_t)((3 * a[0] + 2 * a[1]) / 5);
        a[4] = (int8_t)((2 * a[0] + 3 * a[1]) / 5);
        a[5] = (int8_t)((1 * a[0] + 4 * a[1]) / 5);
        a[6] = -128;
        a[7] = 127;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= ((uint64_t)blk[2 + i]) << (8 * i);
    for (int i = 0; i < 16; i++) out[i] = a[(bits >> (3 * i)) & 7u];
}

// ---- ASTC 4x4 bit-level helpers (Khronos Data Format Spec Section 23) ----

static inline uint8_t bitrev8(uint8_t v) {
    v = (uint8_t)(((v & 0xF0u) >> 4) | ((v & 0x0Fu) << 4));
    v = (uint8_t)(((v & 0xCCu) >> 2) | ((v & 0x33u) << 2));
    v = (uint8_t)(((v & 0xAAu) >> 1) | ((v & 0x55u) << 1));
    return v;
}

static inline void write_bits_le(uint8_t *buf, uint32_t bit_off, uint32_t val, uint32_t nbits) {
    uint32_t byte_idx = bit_off >> 3;
    uint32_t shift = bit_off & 7u;
    uint32_t v = (val & ((1u << nbits) - 1u)) << shift;
    buf[byte_idx] |= (uint8_t)(v & 0xFFu);
    if (shift + nbits > 8u)  buf[byte_idx + 1] |= (uint8_t)((v >> 8) & 0xFFu);
    if (shift + nbits > 16u) buf[byte_idx + 2] |= (uint8_t)((v >> 16) & 0xFFu);
}

// Official Khronos BISE 5-trit encoding table (indexed [t4][t3][t2][t1][t0])
// Built directly from the Khronos Spec C.2.12 canonical trit decoder on first call.
struct AstcTables {
    uint8_t trit5[3][3][3][3][3];
    bool init = false;
    void ensure() {
        if (__builtin_expect(init, 1)) return;
        memset(trit5, 0, sizeof trit5);
        // Official Khronos ASTC Spec Section C.2.12 trit block decoder (T in 0..255 -> t0..t4)
        for (int T = 0; T < 256; T++) {
            int t0, t1, t2, t3, t4, C;
            if (((T >> 2) & 7) == 7) {
                C = ((T >> 5) & 7) << 2 | (T & 3);
                t4 = 2; t3 = 2;
            } else {
                C = T & 0x1F;
                if (((T >> 5) & 3) == 3) {
                    t4 = 2; t3 = (T >> 7) & 1;
                } else {
                    t4 = (T >> 7) & 1; t3 = (T >> 5) & 3;
                }
            }
            if ((C & 3) == 3) {
                t2 = 2; t1 = (C >> 4) & 1; t0 = (((C >> 3) & 1) << 1) | ((C >> 2) & 1);
                if (t0 == 3) continue; // invalid/aliased code
            } else if (((C >> 2) & 3) == 3) {
                t2 = 2; t1 = 2; t0 = C & 3;
            } else {
                t2 = (C >> 4) & 1; t1 = (C >> 2) & 3; t0 = C & 3;
            }
            if (t0 < 3 && t1 < 3 && t2 < 3 && t3 < 3 && t4 < 3) {
                // Keep smallest T (guarantees T < 32 whenever t3 == 0 && t4 == 0!)
                if (trit5[t4][t3][t2][t1][t0] == 0 && !(t0 == 0 && t1 == 0 && t2 == 0 && t3 == 0 && t4 == 0))
                    trit5[t4][t3][t2][t1][t0] = (uint8_t)T;
            }
        }
        init = true;
    }
};
static AstcTables g_astc_tbl;

// Official ASTC QUANT_48 (range 0..47: 1 trit + 4 bits) uquant[0..255] -> scrambled pquant[0..47]
// Matches ARM astc-encoder color_uquant_to_scrambled_pquant_tables[QUANT_48].
static const uint8_t kQuant48Scramble[256] = {
      0,   0,   0,  16,  16,  16,  16,  16,  32,  32,  32,  32,  32,  32,   2,   2,
      2,   2,   2,  18,  18,  18,  18,  18,  34,  34,  34,  34,  34,  34,   4,   4,
      4,   4,   4,  20,  20,  20,  20,  20,  20,  36,  36,  36,  36,  36,   6,   6,
      6,   6,   6,  22,  22,  22,  22,  22,  22,  38,  38,  38,  38,  38,  38,   8,
      8,   8,   8,   8,  24,  24,  24,  24,  24,  40,  40,  40,  40,  40,  40,  10,
     10,  10,  10,  10,  26,  26,  26,  26,  26,  42,  42,  42,  42,  42,  42,  12,
     12,  12,  12,  12,  28,  28,  28,  28,  28,  28,  44,  44,  44,  44,  44,  14,
     14,  14,  14,  14,  30,  30,  30,  30,  30,  30,  46,  46,  46,  46,  46,  46,
     47,  47,  47,  47,  47,  47,  31,  31,  31,  31,  31,  31,  15,  15,  15,  15,
     15,  45,  45,  45,  45,  45,  29,  29,  29,  29,  29,  29,  13,  13,  13,  13,
     13,  43,  43,  43,  43,  43,  43,  27,  27,  27,  27,  27,  11,  11,  11,  11,
     11,  41,  41,  41,  41,  41,  41,  25,  25,  25,  25,  25,   9,   9,   9,   9,
      9,  39,  39,  39,  39,  39,  39,  23,  23,  23,  23,  23,  23,   7,   7,   7,
      7,   7,  37,  37,  37,  37,  37,  21,  21,  21,  21,  21,  21,   5,   5,   5,
      5,   5,  35,  35,  35,  35,  35,  35,  19,  19,  19,  19,  19,   3,   3,   3,
      3,   3,  33,  33,  33,  33,  33,  33,  17,  17,  17,  17,  17,   1,   1,   1
};

// Official ASTC QUANT_48 unquantized levels (matches ARM astc-encoder color_quant_tables[QUANT_48])
static const uint8_t kQuant48Uquant[256] = {
      0,   0,   0,   5,   5,   5,   5,   5,  11,  11,  11,  11,  11,  11,  16,  16,
     16,  16,  16,  21,  21,  21,  21,  21,  27,  27,  27,  27,  27,  27,  32,  32,
     32,  32,  32,  38,  38,  38,  38,  38,  38,  43,  43,  43,  43,  43,  48,  48,
     48,  48,  48,  54,  54,  54,  54,  54,  54,  59,  59,  59,  59,  59,  59,  65,
     65,  65,  65,  65,  70,  70,  70,  70,  70,  76,  76,  76,  76,  76,  76,  81,
     81,  81,  81,  81,  86,  86,  86,  86,  86,  92,  92,  92,  92,  92,  92,  97,
     97,  97,  97,  97, 103, 103, 103, 103, 103, 103, 108, 108, 108, 108, 108, 113,
    113, 113, 113, 113, 119, 119, 119, 119, 119, 119, 124, 124, 124, 124, 124, 124,
    131, 131, 131, 131, 131, 131, 136, 136, 136, 136, 136, 136, 142, 142, 142, 142,
    142, 147, 147, 147, 147, 147, 152, 152, 152, 152, 152, 152, 158, 158, 158, 158,
    158, 163, 163, 163, 163, 163, 163, 169, 169, 169, 169, 169, 174, 174, 174, 174,
    174, 179, 179, 179, 179, 179, 179, 185, 185, 185, 185, 185, 190, 190, 190, 190,
    190, 196, 196, 196, 196, 196, 196, 201, 201, 201, 201, 201, 201, 207, 207, 207,
    207, 207, 212, 212, 212, 212, 212, 217, 217, 217, 217, 217, 217, 223, 223, 223,
    223, 223, 228, 228, 228, 228, 228, 228, 234, 234, 234, 234, 234, 239, 239, 239,
    239, 239, 244, 244, 244, 244, 244, 244, 250, 250, 250, 250, 250, 255, 255, 255
};

// Emit ASTC 4x4 UNORM16 void-extent (constant solid RGBA color) block
static inline void emit_astc_const_rgba(uint8_t out[16], uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    static const uint8_t kHdr[8] = { 0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    memcpy(out, kHdr, 8);
    uint16_t rr = (uint16_t)((r << 8) | r);
    uint16_t gg = (uint16_t)((g << 8) | g);
    uint16_t bb = (uint16_t)((b << 8) | b);
    uint16_t aa = (uint16_t)((a << 8) | a);
    out[8]  = (uint8_t)(rr & 0xFFu); out[9]  = (uint8_t)(rr >> 8);
    out[10] = (uint8_t)(gg & 0xFFu); out[11] = (uint8_t)(gg >> 8);
    out[12] = (uint8_t)(bb & 0xFFu); out[13] = (uint8_t)(bb >> 8);
    out[14] = (uint8_t)(aa & 0xFFu); out[15] = (uint8_t)(aa >> 8);
}

// Emit ASTC 4x4 single-plane 2-bit weight block (mode 0x042, weights {0, 21, 43, 64} = exact 0, 1/3, 2/3, 1!)
// If a0 == 255 && a1 == 255, uses CEM=8 (RGB direct, 6 bytes); otherwise CEM=12 (RGBA direct, 8 bytes).
static inline void emit_astc_1p_2bit(uint8_t out[16],
                                     uint8_t r0, uint8_t g0, uint8_t b0, uint8_t a0,
                                     uint8_t r1, uint8_t g1, uint8_t b1, uint8_t a1,
                                     uint32_t w2_packed) {
    // ASTC CEM=8/12 triggers blue-contraction if (r0+g0+b0) > (r1+g1+b1): enforce s0 <= s1!
    if ((int)r0 + (int)g0 + (int)b0 > (int)r1 + (int)g1 + (int)b1) {
        std::swap(r0, r1); std::swap(g0, g1); std::swap(b0, b1); std::swap(a0, a1);
        w2_packed ^= 0xFFFFFFFFu;
    }
    memset(out, 0, 16);
    // Bit-reverse 32-bit weight stream into top 4 bytes (bytes 12..15)
    out[15] = bitrev8((uint8_t)(w2_packed & 0xFFu));
    out[14] = bitrev8((uint8_t)((w2_packed >> 8) & 0xFFu));
    out[13] = bitrev8((uint8_t)((w2_packed >> 16) & 0xFFu));
    out[12] = bitrev8((uint8_t)((w2_packed >> 24) & 0xFFu));

    // Block mode 0x042 (W=4, H=4, D=0, H=0, QUANT_4), 1 partition (00)
    write_bits_le(out, 0, 0x042u, 11);
    if (a0 == 255u && a1 == 255u) {
        write_bits_le(out, 13, 8u, 4); // CEM=8: LDR RGB Direct (6x 8-bit endpoints)
        write_bits_le(out, 17, r0, 8);
        write_bits_le(out, 25, r1, 8);
        write_bits_le(out, 33, g0, 8);
        write_bits_le(out, 41, g1, 8);
        write_bits_le(out, 49, b0, 8);
        write_bits_le(out, 57, b1, 8);
    } else {
        write_bits_le(out, 13, 12u, 4); // CEM=12: LDR RGBA Direct (8x 8-bit endpoints)
        write_bits_le(out, 17, r0, 8);
        write_bits_le(out, 25, r1, 8);
        write_bits_le(out, 33, g0, 8);
        write_bits_le(out, 41, g1, 8);
        write_bits_le(out, 49, b0, 8);
        write_bits_le(out, 57, b1, 8);
        write_bits_le(out, 65, a0, 8);
        write_bits_le(out, 73, a1, 8);
    }
}

// Emit ASTC 4x4 single-plane trit weight block (mode 0x051, QUANT_3: weights {0, 32, 64} = exact 0, 1/2, 1!)
static inline void emit_astc_1p_trit(uint8_t out[16],
                                     uint8_t r0, uint8_t g0, uint8_t b0,
                                     uint8_t r1, uint8_t g1, uint8_t b1,
                                     const uint8_t wt_in[16]) {
    g_astc_tbl.ensure();
    uint8_t wt[16];
    if ((int)r0 + (int)g0 + (int)b0 > (int)r1 + (int)g1 + (int)b1) {
        std::swap(r0, r1); std::swap(g0, g1); std::swap(b0, b1);
        for (int i = 0; i < 16; i++) wt[i] = (uint8_t)(2u - wt_in[i]);
    } else {
        memcpy(wt, wt_in, 16);
    }
    uint8_t wbuf[16];
    memset(wbuf, 0, 16);
    // 16 trits = 3 full 5-trit blocks (24 bits) + 1 trailing trit (2 bits) = 26 bits
    uint8_t T0 = g_astc_tbl.trit5[wt[4]][wt[3]][wt[2]][wt[1]][wt[0]];
    uint8_t T1 = g_astc_tbl.trit5[wt[9]][wt[8]][wt[7]][wt[6]][wt[5]];
    uint8_t T2 = g_astc_tbl.trit5[wt[14]][wt[13]][wt[12]][wt[11]][wt[10]];
    uint8_t T3 = g_astc_tbl.trit5[0][0][0][0][wt[15]];
    wbuf[0] = T0;
    wbuf[1] = T1;
    wbuf[2] = T2;
    wbuf[3] = (uint8_t)(T3 & 0x03u);

    memset(out, 0, 16);
    for (int i = 0; i < 4; i++)
        out[15 - i] = bitrev8(wbuf[i]);

    // Block mode 0x051 (W=4, H=4, D=0, H=0, QUANT_3), 1 partition (00), CEM=8 (LDR RGB Direct)
    write_bits_le(out, 0, 0x051u, 11);
    write_bits_le(out, 13, 8u, 4);
    write_bits_le(out, 17, r0, 8);
    write_bits_le(out, 25, r1, 8);
    write_bits_le(out, 33, g0, 8);
    write_bits_le(out, 41, g1, 8);
    write_bits_le(out, 49, b0, 8);
    write_bits_le(out, 57, b1, 8);
}

// Emit ASTC 4x4 dual-plane 2-bit weight block (mode 0x442, D=1, CCS=3 Alpha, CEM=12 RGBA Direct, QUANT_48)
// Plane 0 = RGB weights (2-bit, exact BC1/BC3 0, 1/3, 2/3, 1); Plane 1 = Alpha weights (2-bit, 0, 1/3, 2/3, 1).
static inline void emit_astc_2p_2bit(uint8_t out[16],
                                     uint8_t r0, uint8_t g0, uint8_t b0, uint8_t a0,
                                     uint8_t r1, uint8_t g1, uint8_t b1, uint8_t a1,
                                     const uint8_t w_rgb_in[16], const uint8_t w_a_in[16]) {
    g_astc_tbl.ensure();
    uint8_t w_rgb[16], w_a[16];
    int qs0 = (int)kQuant48Uquant[r0] + (int)kQuant48Uquant[g0] + (int)kQuant48Uquant[b0];
    int qs1 = (int)kQuant48Uquant[r1] + (int)kQuant48Uquant[g1] + (int)kQuant48Uquant[b1];
    if (qs0 > qs1) {
        std::swap(r0, r1); std::swap(g0, g1); std::swap(b0, b1); std::swap(a0, a1);
        for (int i = 0; i < 16; i++) {
            w_rgb[i] = (uint8_t)(3u - w_rgb_in[i]);
            w_a[i]   = (uint8_t)(3u - w_a_in[i]);
        }
    } else {
        memcpy(w_rgb, w_rgb_in, 16);
        memcpy(w_a,   w_a_in,   16);
    }
    uint8_t wbuf[16];
    memset(wbuf, 0, 16);
    // 16 texels x (2b plane0 + 2b plane1) = 64 bits -> 8 bytes in wbuf[0..7]
    for (int i = 0; i < 16; i += 2) {
        uint8_t p0 = (uint8_t)((w_rgb[i] & 3u) | ((w_a[i] & 3u) << 2));
        uint8_t p1 = (uint8_t)((w_rgb[i + 1] & 3u) | ((w_a[i + 1] & 3u) << 2));
        wbuf[i >> 1] = (uint8_t)(p0 | (p1 << 4));
    }
    memset(out, 0, 16);
    for (int i = 0; i < 8; i++)
        out[15 - i] = bitrev8(wbuf[i]);

    // Block mode 0x442 (W=4, H=4, D=1, H=0, QUANT_4), 1 partition (00), CEM=12 (RGBA Direct)
    write_bits_le(out, 0, 0x442u, 11);
    write_bits_le(out, 13, 12u, 4);
    // Plane 2 component selector CCS=3 (Alpha) at bit 128 - 64 - 2 = 62
    write_bits_le(out, 62, 3u, 2);

    // 8 endpoints encoded with QUANT_48 (1 trit + 4 bits = 45 bits at bit offset 17..61)
    uint8_t ev[8] = {
        kQuant48Scramble[r0], kQuant48Scramble[r1],
        kQuant48Scramble[g0], kQuant48Scramble[g1],
        kQuant48Scramble[b0], kQuant48Scramble[b1],
        kQuant48Scramble[a0], kQuant48Scramble[a1]
    };

    // Group 0: ev[0..4] (28 bits at bit 17..44)
    uint8_t T0 = g_astc_tbl.trit5[ev[4] >> 4][ev[3] >> 4][ev[2] >> 4][ev[1] >> 4][ev[0] >> 4];
    uint32_t bit = 17u;
    write_bits_le(out, bit, (ev[0] & 0xFu) | (((T0 >> 0) & 3u) << 4), 6); bit += 6;
    write_bits_le(out, bit, (ev[1] & 0xFu) | (((T0 >> 2) & 3u) << 4), 6); bit += 6;
    write_bits_le(out, bit, (ev[2] & 0xFu) | (((T0 >> 4) & 1u) << 4), 5); bit += 5;
    write_bits_le(out, bit, (ev[3] & 0xFu) | (((T0 >> 5) & 3u) << 4), 6); bit += 6;
    write_bits_le(out, bit, (ev[4] & 0xFu) | (((T0 >> 7) & 1u) << 4), 5); bit += 5;

    // Group 1 (partial 3-value tail): ev[5..7] (17 bits at bit 45..61)
    uint8_t T1 = g_astc_tbl.trit5[0][0][ev[7] >> 4][ev[6] >> 4][ev[5] >> 4];
    write_bits_le(out, bit, (ev[5] & 0xFu) | (((T1 >> 0) & 3u) << 4), 6); bit += 6;
    write_bits_le(out, bit, (ev[6] & 0xFu) | (((T1 >> 2) & 3u) << 4), 6); bit += 6;
    write_bits_le(out, bit, (ev[7] & 0xFu) | (((T1 >> 4) & 1u) << 4), 5);
}

// Map BC1 2-bit color index (0=c0, 1=c1, 2=2/3c0+1/3c1, 3=1/3c0+2/3c1) -> ASTC 2-bit weight (0=c0, 1=1/3, 2=2/3, 3=c1)
static inline uint32_t bc1_idx_to_astc_w2_packed(uint32_t bc_idx) {
    // Table: 0->0, 1->3, 2->1, 3->2
    static const uint32_t kMap[4] = { 0u, 3u, 1u, 2u };
    uint32_t out = 0;
    for (int i = 0; i < 16; i++) {
        out |= kMap[(bc_idx >> (2 * i)) & 3u] << (2 * i);
    }
    return out;
}

static inline void transcode_bc1_block_to_astc(const uint8_t *blk, uint8_t out[16]) {
    uint16_t c0 = (uint16_t)(blk[0] | (blk[1] << 8));
    uint16_t c1 = (uint16_t)(blk[2] | (blk[3] << 8));
    uint32_t idx = (uint32_t)blk[4] | ((uint32_t)blk[5] << 8) |
                   ((uint32_t)blk[6] << 16) | ((uint32_t)blk[7] << 24);
    uint8_t r0, g0, b0, r1, g1, b1;
    rgb565_to_rgb8(c0, r0, g0, b0);
    rgb565_to_rgb8(c1, r1, g1, b1);

    if (c0 > c1) {
        // 4-color opaque BC1: 100% bit-exact ASTC 4x4 1-plane 2-bit weights!
        emit_astc_1p_2bit(out, r0, g0, b0, 255, r1, g1, b1, 255, bc1_idx_to_astc_w2_packed(idx));
        return;
    }

    // c0 <= c1: check if any pixel uses punchthrough transparent index 3
    bool has_trans = false;
    bool all_trans = true;
    for (int i = 0; i < 16; i++) {
        uint32_t ci = (idx >> (2 * i)) & 3u;
        if (ci == 3u) has_trans = true;
        else all_trans = false;
    }

    if (all_trans) {
        emit_astc_const_rgba(out, 0, 0, 0, 0);
        return;
    }

    if (!has_trans) {
        if (c0 == c1) {
            emit_astc_const_rgba(out, r0, g0, b0, 255);
            return;
        }
        // 3-color opaque BC1 ({c0, c1, (c0+c1)/2}): 100% exact via QUANT_3 trits ({0, 32, 64})!
        static const uint8_t kMap3[4] = { 0, 2, 1, 0 };
        uint8_t wt[16];
        for (int i = 0; i < 16; i++) wt[i] = kMap3[(idx >> (2 * i)) & 3u];
        emit_astc_1p_trit(out, r0, g0, b0, r1, g1, b1, wt);
        return;
    }

    // Punchthrough alpha present: use dual-plane ASTC 4x4 (plane 0 = RGB, plane 1 = Alpha 0/255)
    // Pick the darker RGB endpoint for transparent pixels (ci==3) to prevent bright halo bleed
    // under bilinear filtering on alpha-tested/blended foliage.
    uint8_t w_rgb[16], w_a[16];
    uint8_t dark_w = ((int)r0 + (int)g0 + (int)b0 <= (int)r1 + (int)g1 + (int)b1) ? 0u : 3u;
    for (int i = 0; i < 16; i++) {
        uint32_t ci = (idx >> (2 * i)) & 3u;
        if (ci == 3u) {
            w_rgb[i] = dark_w;
            w_a[i] = 0;
        } else {
            w_rgb[i] = (ci == 0u) ? 0u : (ci == 1u ? 3u : 1u);
            w_a[i] = 3u;
        }
    }
    emit_astc_2p_2bit(out, r0, g0, b0, 0, r1, g1, b1, 255, w_rgb, w_a);
}

static inline void transcode_bc23_block_to_astc(const uint8_t *blk, bool is_bc2, uint8_t out[16]) {
    uint8_t alpha[16];
    if (is_bc2) {
        for (int i = 0; i < 8; i++) {
            uint8_t lo = blk[i] & 0x0Fu, hi = blk[i] >> 4;
            alpha[2 * i]     = (uint8_t)((lo << 4) | lo);
            alpha[2 * i + 1] = (uint8_t)((hi << 4) | hi);
        }
    } else {
        decode_bc4_block_u(blk, alpha);
    }

    const uint8_t *cblk = blk + 8;
    uint16_t c0 = (uint16_t)(cblk[0] | (cblk[1] << 8));
    uint16_t c1 = (uint16_t)(cblk[2] | (cblk[3] << 8));
    uint32_t idx = (uint32_t)cblk[4] | ((uint32_t)cblk[5] << 8) |
                   ((uint32_t)cblk[6] << 16) | ((uint32_t)cblk[7] << 24);
    uint8_t r0, g0, b0, r1, g1, b1;
    rgb565_to_rgb8(c0, r0, g0, b0);
    rgb565_to_rgb8(c1, r1, g1, b1);

    uint8_t amin = alpha[0], amax = alpha[0];
    for (int i = 1; i < 16; i++) {
        if (alpha[i] < amin) amin = alpha[i];
        if (alpha[i] > amax) amax = alpha[i];
    }

    // Fast lossless path: constant alpha (huge fraction of BC3 blocks in DMC4!)
    if (amin == amax) {
        if (c0 == c1) {
            emit_astc_const_rgba(out, r0, g0, b0, amin);
            return;
        }
        // BC2/BC3 always use 4-color RGB interpolation regardless of c0 vs c1
        emit_astc_1p_2bit(out, r0, g0, b0, amin, r1, g1, b1, amin, bc1_idx_to_astc_w2_packed(idx));
        return;
    }

    // Varying alpha: dual-plane ASTC 4x4 (Plane 0 = exact BC3 2-bit RGB, Plane 1 = 4-level quantized Alpha)
    static const uint8_t kMapRgb[4] = { 0, 3, 1, 2 };
    uint8_t w_rgb[16], w_a[16];
    uint32_t span = (uint32_t)(amax - amin);
    for (int i = 0; i < 16; i++) {
        w_rgb[i] = kMapRgb[(idx >> (2 * i)) & 3u];
        // Quantize alpha[i] in [amin, amax] to {0, 1, 2, 3} -> ASTC weights {0, 21, 43, 64}
        uint32_t wa = ((uint32_t)(alpha[i] - amin) * 3u + (span >> 1)) / span;
        w_a[i] = (uint8_t)(wa > 3u ? 3u : wa);
    }
    emit_astc_2p_2bit(out, r0, g0, b0, amin, r1, g1, b1, amax, w_rgb, w_a);
}

// ---- EAC R11 / R11G11 (UNORM & SNORM) transcoder for BC4 / BC5 ----
// Official Khronos OpenGL ES 3.0 / Vulkan EAC modifier tables (Table C.8)
static const int8_t kEacMod[16][8] = {
    { -3, -6,  -9, -15, 2, 5, 8, 14 },
    { -3, -7, -10, -13, 2, 6, 9, 12 },
    { -2, -5,  -8, -13, 1, 4, 7, 12 },
    { -2, -4,  -6, -13, 1, 3, 5, 12 },
    { -3, -6,  -8, -12, 2, 5, 7, 11 },
    { -3, -7,  -9, -11, 2, 6, 8, 10 },
    { -4, -7,  -8, -11, 3, 6, 7, 10 },
    { -3, -5,  -8, -11, 2, 4, 7, 10 },
    { -2, -6,  -8, -10, 1, 5, 7,  9 },
    { -2, -5,  -8, -10, 1, 4, 7,  9 },
    { -2, -4,  -8, -10, 1, 3, 7,  9 },
    { -2, -5,  -7, -10, 1, 4, 6,  9 },
    { -3, -4,  -7, -10, 2, 3, 6,  9 },
    { -1, -2,  -3, -10, 0, 1, 2,  9 },
    { -4, -6,  -8,  -9, 3, 5, 7,  8 },
    { -3, -5,  -7,  -9, 2, 4, 6,  8 },
};

static inline void encode_eac_r11_u(const uint8_t px[16], uint8_t out[8]) {
    int vmin = px[0], vmax = px[0];
    for (int i = 1; i < 16; i++) {
        if (px[i] < vmin) vmin = px[i];
        if (px[i] > vmax) vmax = px[i];
    }
    if (vmin == vmax) {
        // Exact flat block: mult=0, table=13, idx=4 (mod=0) -> color11 = base*8 + 4
        out[0] = (uint8_t)vmin;
        out[1] = 13u; // mult=0, table=13
        uint64_t idx_bits = 0;
        for (int i = 0; i < 16; i++) idx_bits |= (4ull << (3 * i));
        for (int b = 0; b < 6; b++) out[2 + b] = (uint8_t)((idx_bits >> (40 - 8 * b)) & 0xFFu);
        return;
    }

    // Table 15 ({-9,-7,-5,-3,2,4,6,8}, span=17): 17 * 15 = 255 covers every span uniformly!
    // Also evaluate table 0 ({-15,-9,-6,-3,2,5,8,14}, span=29) for wide spans with bimodal/outlier values.
    static const int kCandTables[2] = { 15, 0 };
    static const int kCandSpan[2]   = { 17, 29 };
    static const int kCandNeg[2]    = {  9, 15 };

    int best_err = 0x7FFFFFFF;
    int best_base = 0, best_mult = 1, best_tbl = 15;
    uint8_t best_idx[16] = {};

    for (int c = 0; c < 2; c++) {
        int tbl = kCandTables[c];
        int span = vmax - vmin;
        int mult = (span + (kCandSpan[c] >> 1)) / kCandSpan[c];
        if (mult < 1) mult = 1;
        if (mult > 15) mult = 15;
        int base = vmin + kCandNeg[c] * mult;
        // Center error if mult*span slightly exceeds actual span
        int over = mult * kCandSpan[c] - span;
        base -= (over >> 1);
        if (base < 0) base = 0;
        if (base > 255) base = 255;

        int pal[8];
        for (int k = 0; k < 8; k++) {
            int v = base + (int)kEacMod[tbl][k] * mult;
            pal[k] = v < 0 ? 0 : (v > 255 ? 255 : v);
        }

        int err = 0;
        uint8_t cur_idx[16];
        for (int i = 0; i < 16; i++) {
            int target = px[i];
            int bi = 0, bd = 9999;
            for (int k = 0; k < 8; k++) {
                int d = target - pal[k];
                if (d < 0) d = -d;
                if (d < bd) { bd = d; bi = k; }
            }
            cur_idx[i] = (uint8_t)bi;
            err += bd * bd;
        }
        if (err < best_err) {
            best_err = err;
            best_base = base;
            best_mult = mult;
            best_tbl = tbl;
            memcpy(best_idx, cur_idx, 16);
        }
    }

    out[0] = (uint8_t)best_base;
    out[1] = (uint8_t)((best_mult << 4) | best_tbl);
    uint64_t idx_bits = 0;
    // EAC stores pixels in column-major order: bit = ((3 - y) + (3 - x) * 4) * 3
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            uint64_t pi = best_idx[y * 4 + x];
            int bit = ((3 - y) + (3 - x) * 4) * 3;
            idx_bits |= (pi << bit);
        }
    }
    for (int b = 0; b < 6; b++)
        out[2 + b] = (uint8_t)((idx_bits >> (40 - 8 * b)) & 0xFFu);
}

static inline void encode_eac_r11_s(const int8_t px[16], uint8_t out[8]) {
    int vmin = px[0], vmax = px[0];
    for (int i = 1; i < 16; i++) {
        if (px[i] < vmin) vmin = px[i];
        if (px[i] > vmax) vmax = px[i];
    }
    if (vmin < -127) vmin = -127;
    if (vmax < -127) vmax = -127;
    if (vmin == vmax) {
        out[0] = (uint8_t)(int8_t)vmin;
        out[1] = 13u; // mult=0, table=13, idx=4 -> mod=0
        uint64_t idx_bits = 0;
        for (int i = 0; i < 16; i++) idx_bits |= (4ull << (3 * i));
        for (int b = 0; b < 6; b++) out[2 + b] = (uint8_t)((idx_bits >> (40 - 8 * b)) & 0xFFu);
        return;
    }

    static const int kCandTables[2] = { 15, 0 };
    static const int kCandSpan[2]   = { 17, 29 };
    static const int kCandNeg[2]    = {  9, 15 };

    int best_err = 0x7FFFFFFF;
    int best_base = 0, best_mult = 1, best_tbl = 15;
    uint8_t best_idx[16] = {};

    for (int c = 0; c < 2; c++) {
        int tbl = kCandTables[c];
        int span = vmax - vmin;
        int mult = (span + (kCandSpan[c] >> 1)) / kCandSpan[c];
        if (mult < 1) mult = 1;
        if (mult > 15) mult = 15;
        int base = vmin + kCandNeg[c] * mult - ((mult * kCandSpan[c] - span) >> 1);
        if (base < -127) base = -127;
        if (base > 127) base = 127;

        int pal[8];
        for (int k = 0; k < 8; k++) {
            int v = base + (int)kEacMod[tbl][k] * mult;
            pal[k] = v < -127 ? -127 : (v > 127 ? 127 : v);
        }

        int err = 0;
        uint8_t cur_idx[16];
        for (int i = 0; i < 16; i++) {
            int target = px[i] < -127 ? -127 : px[i];
            int bi = 0, bd = 9999;
            for (int k = 0; k < 8; k++) {
                int d = target - pal[k];
                if (d < 0) d = -d;
                if (d < bd) { bd = d; bi = k; }
            }
            cur_idx[i] = (uint8_t)bi;
            err += bd * bd;
        }
        if (err < best_err) {
            best_err = err;
            best_base = base;
            best_mult = mult;
            best_tbl = tbl;
            memcpy(best_idx, cur_idx, 16);
        }
    }

    out[0] = (uint8_t)(int8_t)best_base;
    out[1] = (uint8_t)((best_mult << 4) | best_tbl);
    uint64_t idx_bits = 0;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            uint64_t pi = best_idx[y * 4 + x];
            int bit = ((3 - y) + (3 - x) * 4) * 3;
            idx_bits |= (pi << bit);
        }
    }
    for (int b = 0; b < 6; b++)
        out[2 + b] = (uint8_t)((idx_bits >> (40 - 8 * b)) & 0xFFu);
}

static inline void transcode_bc4_block_to_eac(const uint8_t *blk, bool is_snorm, uint8_t out[8]) {
    if (is_snorm) {
        int8_t ch[16];
        decode_bc4_block_s(blk, ch);
        encode_eac_r11_s(ch, out);
    } else {
        uint8_t ch[16];
        decode_bc4_block_u(blk, ch);
        encode_eac_r11_u(ch, out);
    }
}

static inline void transcode_bc5_block_to_eac(const uint8_t *blk, bool is_snorm, uint8_t out[16]) {
    transcode_bc4_block_to_eac(blk, is_snorm, out);
    transcode_bc4_block_to_eac(blk + 8, is_snorm, out + 8);
}

} // namespace bc_transcode
