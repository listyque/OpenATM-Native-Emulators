"""Materialize the pinned NEAD reference and adapt its RDRAM bus to big endian."""
from pathlib import Path
import subprocess
import tarfile

import os
up=Path(os.environ["PARALLEL_N64"]).resolve()
rev="bf4c214e13876b0e2b3c87eb7465712708abbfae"
ref=Path("nead/mupen64plus-rsp-hle/src")
with subprocess.Popen(["git","-c","safe.directory="+str(up),"-C",str(up),"archive",rev,
                       "mupen64plus-rsp-hle/src","libretro-common/include/boolean.h"],
                      stdout=subprocess.PIPE) as archive:
    with tarfile.open(fileobj=archive.stdout,mode="r|") as files:
        files.extractall("nead",filter="data")
    assert archive.wait()==0

def patch_once(text, old, new):
    assert text.count(old) == 1, f"expected 1 match for: {old[:60]!r}"
    return text.replace(old, new)

import re
for file in ("alist.c","alist_nead.c"):
    text=(ref/file).read_text()
    # DMEM remains in upstream word order. Only RDRAM and the DMA bus change.
    text=re.sub(r"\*dram_u16\(hle, ([^;]+?)\) =\s*([^;]+);",
                lambda m: "bus_put16("+m[1]+", "+m[2]+");",text)
    text=text.replace("*dram_u16(hle, ","bus_get16(")
    text=text.replace("*(alist++)","bus_get32(alist++)")
    text=text.replace("hle->dram + address + i;","hle->dram + ((address + i) & 0x7ffff8);")
    text=text.replace("memcpy(ram, sp, 8);","bus_save(ram, sp);")
    text=text.replace("memcpy(sp, ram, 8);","bus_load(sp, ram);")
    for n in (16,32):
        for op in ("load","store"):
            text=text.replace(f"dram_{op}_u{n}(hle, ",f"bus_{op}{n}(")
    if file == "alist.c":
        text = patch_once(text,
            "    while(count != 0) {\n        *alist_u8(hle, dmem++) = 0;\n        --count;\n    }",
            "#ifdef __ARM_NEON\n    if (!((dmem | count) & 3u) && dmem <= 0x1000u - count) {\n        memset(hle->alist_buffer + dmem, 0, count);\n        return;\n    }\n#endif\n    while(count != 0) {\n        *alist_u8(hle, dmem++) = 0;\n        --count;\n    }")
        text = patch_once(text,
            "    for (i = 0; i < count; i += 8) {\n        uint8_t* const sp  = hle->alist_buffer + ((dmem + i) & 0xff8);\n        uint8_t* const ram = hle->dram + ((address + i) & 0x7ffff8);\n\n        if (to_dram)\n            bus_save(ram, sp);\n        else\n            bus_load(sp, ram);\n    }",
            "#ifdef __ARM_NEON\n    nead_neon_dma(hle->alist_buffer, hle->dram, dmem, address, count, to_dram);\n    (void)i;\n#else\n    for (i = 0; i < count; i += 8) {\n        uint8_t* const sp  = hle->alist_buffer + ((dmem + i) & 0xff8);\n        uint8_t* const ram = hle->dram + ((address + i) & 0x7ffff8);\n\n        if (to_dram)\n            bus_save(ram, sp);\n        else\n            bus_load(sp, ram);\n    }\n#endif")
        text = patch_once(text,
            "    while (count != 0) {\n        *alist_u8(hle, dmemo++) = *alist_u8(hle, dmemi++);\n        --count;\n    }",
            "#ifdef __ARM_NEON\n    if (nead_neon_move(hle->alist_buffer, dmemo, dmemi, count))\n        return;\n#endif\n    while (count != 0) {\n        *alist_u8(hle, dmemo++) = *alist_u8(hle, dmemi++);\n        --count;\n    }")
        text = patch_once(text,
            "            for (i = 0; i < 8; ++i) {\n                int16_t s = in[i^S];\n                int16_t l = (int16_t)(((int32_t)s * v[0 + lane]) >> 16) ^ xors[0];\n                int16_t r = (int16_t)(((int32_t)s * v[2 + lane]) >> 16) ^ xors[1];\n                int16_t l2 = (int16_t)((((int32_t)l * v[4 + lane]) >> 16) ^ xors[2]);\n                int16_t r2 = (int16_t)((((int32_t)r * v[4 + lane]) >> 16) ^ xors[3]);\n\n                dl[i^S] = clamp_s16(dl[i^S] + l);\n                dr[i^S] = clamp_s16(dr[i^S] + r);\n                if (!skip_wet) {\n                    wl[i^S] = clamp_s16(wl[i^S] + l2);\n                    wr[i^S] = clamp_s16(wr[i^S] + r2);\n                }\n            }",
            "#ifdef __ARM_NEON\n            nead_neon_envmix_half(in, dl, dr, wl, wr,\n                v[0 + lane], v[2 + lane], v[4 + lane], xors, skip_wet);\n            (void)i;\n#else\n            for (i = 0; i < 8; ++i) {\n                int16_t s = in[i^S];\n                int16_t l = (int16_t)(((int32_t)s * v[0 + lane]) >> 16) ^ xors[0];\n                int16_t r = (int16_t)(((int32_t)s * v[2 + lane]) >> 16) ^ xors[1];\n                int16_t l2 = (int16_t)((((int32_t)l * v[4 + lane]) >> 16) ^ xors[2]);\n                int16_t r2 = (int16_t)((((int32_t)r * v[4 + lane]) >> 16) ^ xors[3]);\n\n                dl[i^S] = clamp_s16(dl[i^S] + l);\n                dr[i^S] = clamp_s16(dr[i^S] + r);\n                if (!skip_wet) {\n                    wl[i^S] = clamp_s16(wl[i^S] + l2);\n                    wr[i^S] = clamp_s16(wr[i^S] + r2);\n                }\n            }\n#endif")
        text = patch_once(text,
            "    pitch_accu = (uint16_t)*alist_s16(hle, slab + 0x8);\n    ipos = in >> 1;\n\n    while (count != 0) {",
            "    pitch_accu = (uint16_t)*alist_s16(hle, slab + 0x8);\n    ipos = in >> 1;\n    int hq_audio = resample_hq_enabled();\n#ifdef __ARM_NEON\n    if (!hq_audio && nead_neon_resample(hle->alist_buffer, &ipos, opos, count, pitch, &pitch_accu, RESAMPLE_LUT)) {\n        opos += count;\n        count = 0;\n    }\n#endif\n\n    while (count != 0) {")
        text = patch_once(text,
            "            if (resample_hq_sample(hle, ipos, pitch, pitch_accu, &hq_out)) {\n                block[lane] = hq_out;\n            }",
            "            if (hq_audio && resample_hq_sample(hle, ipos, pitch, pitch_accu, &hq_out)) {\n                block[lane] = hq_out;\n            }")
        text = patch_once(text,
            "    pitch_accu = (uint16_t)*alist_s16(hle, slab + 0x8);\n\n    while (count != 0) {",
            "    pitch_accu = (uint16_t)*alist_s16(hle, slab + 0x8);\n    int hq_active = resample_hq_enabled();\n#ifdef __ARM_NEON\n    if (!hq_active && nead_neon_resample(hle->alist_buffer, &ipos, opos, count, pitch, &pitch_accu, RESAMPLE_LUT)) {\n        count = 0;\n    }\n#endif\n\n    while (count != 0) {")
        rs_pos = text.index("void alist_resample_nead(")
        head, tail = text[:rs_pos], text[rs_pos:]
        tail = patch_once(tail,
            "        if (resample_hq_sample(hle, ipos, pitch, pitch_accu, &hq_out)) {",
            "        if (hq_active && resample_hq_sample(hle, ipos, pitch, pitch_accu, &hq_out)) {")
        text = head + tail
        text = patch_once(text,
            "    for(i = 0; i < 8; ++i) {\n        uint8_t byte = *alist_u8(hle, dmemi++);\n\n        *(dst++) = adpcm_predict_sample(byte, 0xf0,  8, rshift);\n        *(dst++) = adpcm_predict_sample(byte, 0x0f, 12, rshift);\n    }",
            "#ifdef __ARM_NEON\n    if (nead_neon_adpcm_predict4(hle->alist_buffer, dst, dmemi, rshift))\n        return 8;\n#endif\n    for(i = 0; i < 8; ++i) {\n        uint8_t byte = *alist_u8(hle, dmemi++);\n\n        *(dst++) = adpcm_predict_sample(byte, 0xf0,  8, rshift);\n        *(dst++) = adpcm_predict_sample(byte, 0x0f, 12, rshift);\n    }")
        text = patch_once(text,
            "        for(i = 0; i < 16; ++i, dmemo += 2)\n            *alist_s16(hle, dmemo) = last_frame[i];",
            "#ifdef __ARM_NEON\n        if (nead_neon_adpcm_store16(hle->alist_buffer, dmemo, last_frame))\n            dmemo += 32;\n        else\n#endif\n        for(i = 0; i < 16; ++i, dmemo += 2)\n            *alist_s16(hle, dmemo) = last_frame[i];")
        text = patch_once(text,
            "void alist_mix_nead(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count, int16_t gain)\n{\n",
            "void alist_mix_nead(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count, int16_t gain)\n{\n#ifdef __ARM_NEON\n    if (nead_neon_mix_nead(hle->alist_buffer, dmemo, dmemi, count, gain))\n        return;\n#endif\n")
        text = patch_once(text,
            "        for (i = 0; i < 8; ++i) {\n            cur[i] = *alist_s16(hle, dmem + (uint16_t)(i << 1));\n            win[7 + i] = cur[i];\n        }\n\n        for (i = 0; i < 8; ++i) {\n            int64_t acc = 0x8000;\n            unsigned int k;\n            for (k = 0; k < 8; ++k)\n                acc += 2 * (int64_t)((int32_t)t[k] * (int32_t)win[i + 7 - k]);\n            acc >>= 16;\n            if (acc >  32767) acc =  32767;\n            if (acc < -32768) acc = -32768;\n            out[i] = (int16_t)acc;\n        }\n\n        for (i = 0; i < 8; ++i)\n            *alist_s16(hle, dmem + (uint16_t)(i << 1)) = out[i];",
            "#ifdef __ARM_NEON\n        if (!nead_neon_filter_step(hle->alist_buffer, dmem, cur, win, t)) {\n#else\n        {\n#endif\n            for (i = 0; i < 8; ++i) {\n                cur[i] = *alist_s16(hle, dmem + (uint16_t)(i << 1));\n                win[7 + i] = cur[i];\n            }\n\n            for (i = 0; i < 8; ++i) {\n                int64_t acc = 0x8000;\n                unsigned int k;\n                for (k = 0; k < 8; ++k)\n                    acc += 2 * (int64_t)((int32_t)t[k] * (int32_t)win[i + 7 - k]);\n                acc >>= 16;\n                if (acc >  32767) acc =  32767;\n                if (acc < -32768) acc = -32768;\n                out[i] = (int16_t)acc;\n            }\n\n            for (i = 0; i < 8; ++i)\n                *alist_s16(hle, dmem + (uint16_t)(i << 1)) = out[i];\n        }")
        (ref/file).write_text('#include "nead-bus.h"\n#include "nead-neon.h"\n'+text)
    else:
        (ref/file).write_text('#include "nead-bus.h"\n'+text)

audio_file = ref / "audio.c"
audio_text = audio_file.read_text()
audio_text = patch_once(audio_text,
    "    assert(count <= 8);\n",
    "    assert(count <= 8);\n#ifdef __ARM_NEON\n    if (count == 8) {\n        nead_neon_adpcm_residuals(dst, src, cb_entry, last_samples);\n        return;\n    }\n#endif\n")
audio_file.write_text('#include "nead-neon.h"\n' + audio_text)
