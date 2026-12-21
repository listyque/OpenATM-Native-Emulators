#pragma once
#include <stdint.h>
#include <string.h>
#ifdef __ARM_NEON
#include <arm_neon.h>

static inline void nead_neon_adpcm_residuals(
    int16_t *dst, const int16_t *src,
    const int16_t *cb_entry, const int16_t *last_samples)
{
    const int16_t *book1 = cb_entry;
    const int16_t *book2 = cb_entry + 8;
    const int16_t l1 = last_samples[0];
    const int16_t l2 = last_samples[1];

    int16x8_t vs = vld1q_s16(src);
    int16x4_t s_lo = vget_low_s16(vs);
    int16x4_t s_hi = vget_high_s16(vs);
    int16x4_t b1_lo = vld1_s16(book1);
    int16x4_t b1_hi = vld1_s16(book1 + 4);
    int16x4_t b2_lo = vld1_s16(book2);
    int16x4_t b2_hi = vld1_s16(book2 + 4);
    int16x4_t z = vdup_n_s16(0);

    int32x4_t acc_lo = vshll_n_s16(s_lo, 11);
    int32x4_t acc_hi = vshll_n_s16(s_hi, 11);
    acc_lo = vmlal_n_s16(acc_lo, b1_lo, l1);
    acc_hi = vmlal_n_s16(acc_hi, b1_hi, l1);
    acc_lo = vmlal_n_s16(acc_lo, b2_lo, l2);
    acc_hi = vmlal_n_s16(acc_hi, b2_hi, l2);

    /* rdot(i, book2, src) = sum_{k=0..i-1} book2[k] * src[i - 1 - k], mod 2^32 */
    int16x4_t t0 = vext_s16(z, s_lo, 3); /* [0, s0, s1, s2] */
    int16x4_t t1 = vext_s16(z, s_lo, 2); /* [0,  0, s0, s1] */
    int16x4_t t2 = vext_s16(z, s_lo, 1); /* [0,  0,  0, s0] */
    acc_lo = vmlal_n_s16(acc_lo, t0, book2[0]);
    acc_lo = vmlal_n_s16(acc_lo, t1, book2[1]);
    acc_lo = vmlal_n_s16(acc_lo, t2, book2[2]);

    acc_hi = vmlal_n_s16(acc_hi, vext_s16(s_lo, s_hi, 3), book2[0]);
    acc_hi = vmlal_n_s16(acc_hi, vext_s16(s_lo, s_hi, 2), book2[1]);
    acc_hi = vmlal_n_s16(acc_hi, vext_s16(s_lo, s_hi, 1), book2[2]);
    acc_hi = vmlal_n_s16(acc_hi, s_lo, book2[3]);
    acc_hi = vmlal_n_s16(acc_hi, t0, book2[4]);
    acc_hi = vmlal_n_s16(acc_hi, t1, book2[5]);
    acc_hi = vmlal_n_s16(acc_hi, t2, book2[6]);

    vst1_s16(dst, vqshrn_n_s32(acc_lo, 11));
    vst1_s16(dst + 4, vqshrn_n_s32(acc_hi, 11));
}

static inline int nead_neon_adpcm_predict4(
    const uint8_t *buf, int16_t *dst, uint16_t dmemi, unsigned int rshift)
{
    uint16_t off = dmemi & 0xfffu;
    uint16_t base = off & ~3u;
    if (base > 0xff0u) return 0;
    uint8x8_t b0 = vrev32_u8(vld1_u8(buf + base));
    uint8x8_t b1 = vrev32_u8(vld1_u8(buf + base + 8));
    uint8x8_t bytes;
    switch (off & 3u) {
    case 0: bytes = b0; break;
    case 1: bytes = vext_u8(b0, b1, 1); break;
    case 2: bytes = vext_u8(b0, b1, 2); break;
    default: bytes = vext_u8(b0, b1, 3); break;
    }
    uint16x8_t w = vmovl_u8(bytes);
    int16x8_t sh = vdupq_n_s16(-(int16_t)rshift);
    int16x8_t hi = vshlq_s16(vreinterpretq_s16_u16(vshlq_n_u16(vandq_u16(w, vdupq_n_u16(0xf0)), 8)), sh);
    int16x8_t lo = vshlq_s16(vreinterpretq_s16_u16(vshlq_n_u16(w, 12)), sh);
    int16x8x2_t z = vzipq_s16(hi, lo);
    vst1q_s16(dst, z.val[0]);
    vst1q_s16(dst + 8, z.val[1]);
    return 1;
}

static inline int nead_neon_adpcm_store16(uint8_t *buf, uint16_t dmemo, const int16_t *src)
{
    uint16_t off = dmemo & 0xfffu;
    if ((off & 3u) || off > 0xfe0u) return 0;
    int16x8_t a = vrev32q_s16(vld1q_s16(src));
    int16x8_t b = vrev32q_s16(vld1q_s16(src + 8));
    vst1q_s16((int16_t*)(buf + off), a);
    vst1q_s16((int16_t*)(buf + off + 16), b);
    return 1;
}

static inline int nead_neon_resample(
    uint8_t *buf, uint16_t *ipos_io, uint16_t opos, uint16_t count,
    uint32_t pitch, uint32_t *accu_io, const int16_t *lut_base)
{
    if (!count || count > 2048 || (opos & 1u)) return 0;
    uint32_t ipos = *ipos_io;
    uint32_t accu = *accu_io;
    uint32_t max_ipos = ipos + (uint32_t)((((uint64_t)count * pitch) + accu) >> 16);
    uint32_t start = ipos & ~1u;
    uint32_t end = (max_ipos + 5u) & ~1u;
    if (end > 0x800u || (uint32_t)opos + count > 0x800u) return 0;
    if (end - start > 2048u) return 0;
    if (!((uint32_t)opos + count <= ipos || max_ipos + 4u <= (uint32_t)opos)) return 0;

    int16_t in_lin[2048];
    uint32_t n_in = end - start;
    const int16_t *src = (const int16_t*)buf + start;
    uint32_t i = 0;
    for (; i + 8 <= n_in; i += 8)
        vst1q_s16(in_lin + i, vrev32q_s16(vld1q_s16(src + i)));
    for (; i + 2 <= n_in; i += 2) {
        in_lin[i] = src[i + 1];
        in_lin[i + 1] = src[i];
    }

    const int16_t *in_base = in_lin - start;
    int16_t *dst = (int16_t*)buf + opos;
    uint32_t k = 0;
    for (; k + 4u <= count; k += 4u) {
        int16x4_t s0 = vld1_s16(in_base + ipos);
        int16x4_t l0 = vld1_s16(lut_base + ((accu & 0xfc00u) >> 8));
        accu += pitch; ipos += accu >> 16; accu &= 0xffffu;

        int16x4_t s1 = vld1_s16(in_base + ipos);
        int16x4_t l1 = vld1_s16(lut_base + ((accu & 0xfc00u) >> 8));
        accu += pitch; ipos += accu >> 16; accu &= 0xffffu;

        int16x4_t s2 = vld1_s16(in_base + ipos);
        int16x4_t l2 = vld1_s16(lut_base + ((accu & 0xfc00u) >> 8));
        accu += pitch; ipos += accu >> 16; accu &= 0xffffu;

        int16x4_t s3 = vld1_s16(in_base + ipos);
        int16x4_t l3 = vld1_s16(lut_base + ((accu & 0xfc00u) >> 8));
        accu += pitch; ipos += accu >> 16; accu &= 0xffffu;

        int16x4_t q0 = vqrdmulh_s16(s0, l0);
        int16x4_t q1 = vqrdmulh_s16(s1, l1);
        int16x4_t q2 = vqrdmulh_s16(s2, l2);
        int16x4_t q3 = vqrdmulh_s16(s3, l3);

        int16x4x2_t t01 = vtrn_s16(q0, q1);
        int16x4x2_t t23 = vtrn_s16(q2, q3);
        int32x2x2_t r02 = vtrn_s32(vreinterpret_s32_s16(t01.val[0]), vreinterpret_s32_s16(t23.val[0]));
        int32x2x2_t r13 = vtrn_s32(vreinterpret_s32_s16(t01.val[1]), vreinterpret_s32_s16(t23.val[1]));

        int16x4_t tap0 = vreinterpret_s16_s32(r02.val[0]);
        int16x4_t tap1 = vreinterpret_s16_s32(r13.val[0]);
        int16x4_t tap2 = vreinterpret_s16_s32(r02.val[1]);
        int16x4_t tap3 = vreinterpret_s16_s32(r13.val[1]);

        int16x4_t out4 = vqadd_s16(vqadd_s16(tap0, tap1), vqadd_s16(tap2, tap3));
        vst1_s16(dst + k, vrev32_s16(out4));
    }
    for (; k < count; ++k) {
        const int16_t *lut = lut_base + ((accu & 0xfc00u) >> 8);
        int16x4_t vs = vld1_s16(in_base + ipos);
        int16x4_t vl = vld1_s16(lut);
        int16x4_t q = vqrdmulh_s16(vs, vl);
        int16x4_t p = vqadd_s16(q, vext_s16(q, q, 1));
        int16x4_t sum = vqadd_s16(p, vext_s16(p, p, 2));
        dst[k ^ 1u] = vget_lane_s16(sum, 0);
        accu += pitch;
        ipos += accu >> 16;
        accu &= 0xffffu;
    }

    *ipos_io = (uint16_t)ipos;
    *accu_io = accu;
    return 1;
}

static inline void nead_neon_envmix_half(
    const int16_t *in, int16_t *dl, int16_t *dr, int16_t *wl, int16_t *wr,
    uint16_t v0, uint16_t v2, uint16_t v4, const int16_t *xors, int skip_wet)
{
    int16x8_t vs = vld1q_s16(in);
    int32x4_t slo = vmovl_s16(vget_low_s16(vs));
    int32x4_t shi = vmovl_s16(vget_high_s16(vs));
    int32x4_t vv0 = vdupq_n_s32((int32_t)v0);
    int32x4_t vv2 = vdupq_n_s32((int32_t)v2);

    int16x8_t vl = veorq_s16(
        vcombine_s16(vshrn_n_s32(vmulq_s32(slo, vv0), 16),
                     vshrn_n_s32(vmulq_s32(shi, vv0), 16)),
        vdupq_n_s16(xors[0]));
    int16x8_t vr = veorq_s16(
        vcombine_s16(vshrn_n_s32(vmulq_s32(slo, vv2), 16),
                     vshrn_n_s32(vmulq_s32(shi, vv2), 16)),
        vdupq_n_s16(xors[1]));

    vst1q_s16(dl, vqaddq_s16(vld1q_s16(dl), vl));
    vst1q_s16(dr, vqaddq_s16(vld1q_s16(dr), vr));

    if (!skip_wet && (v4 | (uint16_t)xors[2] | (uint16_t)xors[3])) {
        int32x4_t vv4 = vdupq_n_s32((int32_t)v4);
        int16x8_t vl2 = veorq_s16(
            vcombine_s16(vshrn_n_s32(vmulq_s32(vmovl_s16(vget_low_s16(vl)), vv4), 16),
                         vshrn_n_s32(vmulq_s32(vmovl_s16(vget_high_s16(vl)), vv4), 16)),
            vdupq_n_s16(xors[2]));
        int16x8_t vr2 = veorq_s16(
            vcombine_s16(vshrn_n_s32(vmulq_s32(vmovl_s16(vget_low_s16(vr)), vv4), 16),
                         vshrn_n_s32(vmulq_s32(vmovl_s16(vget_high_s16(vr)), vv4), 16)),
            vdupq_n_s16(xors[3]));
        vst1q_s16(wl, vqaddq_s16(vld1q_s16(wl), vl2));
        vst1q_s16(wr, vqaddq_s16(vld1q_s16(wr), vr2));
    }
}

static inline int nead_neon_mix_nead(
    uint8_t *buf, uint16_t dmemo, uint16_t dmemi, uint16_t count, int16_t gain)
{
    if ((dmemo | dmemi) & 15u) return 0;
    int32_t remaining = (int32_t)count;
    int16x8_t d0 = vld1q_s16((const int16_t*)(buf + (dmemo & 0xff0u)));
    int16x8_t s0 = vld1q_s16((const int16_t*)(buf + (dmemi & 0xff0u)));
    int16x8_t d1 = vld1q_s16((const int16_t*)(buf + ((dmemo + 0x10u) & 0xff0u)));
    int16x8_t s1 = vld1q_s16((const int16_t*)(buf + ((dmemi + 0x10u) & 0xff0u)));
    do {
        int32x4_t a0l = vmlal_n_s16(vmull_n_s16(vget_low_s16(d0), 0x7fff), vget_low_s16(s0), gain);
        int32x4_t a0h = vmlal_n_s16(vmull_n_s16(vget_high_s16(d0), 0x7fff), vget_high_s16(s0), gain);
        int16x8_t r0 = vcombine_s16(vqrshrn_n_s32(a0l, 15), vqrshrn_n_s32(a0h, 15));

        int32x4_t a1l = vmlal_n_s16(vmull_n_s16(vget_low_s16(d1), 0x7fff), vget_low_s16(s1), gain);
        int32x4_t a1h = vmlal_n_s16(vmull_n_s16(vget_high_s16(d1), 0x7fff), vget_high_s16(s1), gain);
        int16x8_t r1 = vcombine_s16(vqrshrn_n_s32(a1l, 15), vqrshrn_n_s32(a1h, 15));

        remaining -= 0x20;
        dmemi += 0x20u;

        s0 = vld1q_s16((const int16_t*)(buf + (dmemi & 0xff0u)));
        vst1q_s16((int16_t*)(buf + (dmemo & 0xff0u)), r0);
        d0 = vld1q_s16((const int16_t*)(buf + ((dmemo + 0x20u) & 0xff0u)));
        vst1q_s16((int16_t*)(buf + ((dmemo + 0x10u) & 0xff0u)), r1);
        s1 = vld1q_s16((const int16_t*)(buf + ((dmemi + 0x10u) & 0xff0u)));
        dmemo += 0x20u;
        d1 = vld1q_s16((const int16_t*)(buf + ((dmemo + 0x10u) & 0xff0u)));
    } while (remaining > 0);
    return 1;
}

static inline int nead_neon_filter_step(
    uint8_t *buf, uint16_t dmem, int16_t *cur, int16_t *win, const int16_t *t)
{
    uint16_t off = dmem & 0xfffu;
    if ((off & 3u) || off > 0xff0u) return 0;
    int16x8_t vc = vrev32q_s16(vld1q_s16((const int16_t*)(buf + off)));
    vst1q_s16(cur, vc);
    vst1q_s16(win + 7, vc);

    int64x2_t a0 = vdupq_n_s64(0x4000);
    int64x2_t a1 = a0, a2 = a0, a3 = a0;
    int16x8_t w0 = vld1q_s16(win);
    int16x8_t w1s = vextq_s16(vc, vc, 1);
    int16x4_t t_lo = vld1_s16(t);
    int16x4_t t_hi = vld1_s16(t + 4);
#define FIR_TAP(shift, tvec, tlane) do { \
    int16x8_t wx = (shift) == 0 ? w0 : vextq_s16(w0, w1s, (shift)); \
    int32x4_t p0 = vmull_lane_s16(vget_low_s16(wx), (tvec), (tlane)); \
    int32x4_t p1 = vmull_lane_s16(vget_high_s16(wx), (tvec), (tlane)); \
    a0 = vaddw_s32(a0, vget_low_s32(p0)); \
    a1 = vaddw_s32(a1, vget_high_s32(p0)); \
    a2 = vaddw_s32(a2, vget_low_s32(p1)); \
    a3 = vaddw_s32(a3, vget_high_s32(p1)); \
} while (0)
    FIR_TAP(7, t_lo, 0);
    FIR_TAP(6, t_lo, 1);
    FIR_TAP(5, t_lo, 2);
    FIR_TAP(4, t_lo, 3);
    FIR_TAP(3, t_hi, 0);
    FIR_TAP(2, t_hi, 1);
    FIR_TAP(1, t_hi, 2);
    FIR_TAP(0, t_hi, 3);
#undef FIR_TAP
    int32x4_t s0 = vcombine_s32(vqmovn_s64(vshrq_n_s64(a0, 15)), vqmovn_s64(vshrq_n_s64(a1, 15)));
    int32x4_t s1 = vcombine_s32(vqmovn_s64(vshrq_n_s64(a2, 15)), vqmovn_s64(vshrq_n_s64(a3, 15)));
    int16x8_t vo = vcombine_s16(vqmovn_s32(s0), vqmovn_s32(s1));
    vst1q_s16((int16_t*)(buf + off), vrev32q_s16(vo));
    return 1;
}

static inline int nead_neon_move(uint8_t *buf, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    if (((dmemo | dmemi | count) & 3u) || dmemo > 0x1000u - count || dmemi > 0x1000u - count)
        return 0;
    if (dmemo <= dmemi || (uint32_t)dmemo >= (uint32_t)dmemi + count) {
        memmove(buf + dmemo, buf + dmemi, count);
        return 1;
    }
    if (dmemo - dmemi < 16u) return 0;
    uint16_t i = 0;
    for (; i + 16u <= count; i += 16u)
        vst1q_u8(buf + dmemo + i, vld1q_u8(buf + dmemi + i));
    for (; i < count; i += 4u) {
        uint32_t v;
        memcpy(&v, buf + dmemi + i, 4);
        memcpy(buf + dmemo + i, &v, 4);
    }
    return 1;
}

#ifdef NEAD_BUS_H
static inline void nead_neon_dma(uint8_t *buf, uint8_t *dram, uint16_t dmem, uint32_t address,
                                 uint16_t count, int to_dram)
{
    if (!count) return;
    if ((uint32_t)dmem + count <= 0x1000u && (uint32_t)address + count <= 0x800000u) {
        uint32_t i = 0;
        for (; i + 16u <= count; i += 16u) {
            if (to_dram)
                vst1q_u8(dram + address + i, vrev32q_u8(vld1q_u8(buf + dmem + i)));
            else
                vst1q_u8(buf + dmem + i, vrev32q_u8(vld1q_u8(dram + address + i)));
        }
        for (; i < count; i += 8u) {
            if (to_dram) bus_load(dram + address + i, buf + dmem + i);
            else bus_load(buf + dmem + i, dram + address + i);
        }
        if (to_dram) nead_changed(address, count);
    } else {
        for (uint32_t i = 0; i < count; i += 8u) {
            uint8_t *sp = buf + ((dmem + i) & 0xff8u);
            uint8_t *ram = dram + ((address + i) & 0x7ffff8u);
            if (to_dram) bus_save(ram, sp);
            else bus_load(sp, ram);
        }
    }
}
#endif
#endif
