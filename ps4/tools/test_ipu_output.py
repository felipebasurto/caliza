#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the actual IPU command loops with a bounded, stalling output FIFO."""
from pathlib import Path
import os
import platform
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2] / "pcsx2/IPU"
def part(name, start, end):
    text = (root / name).read_text()
    i = text.rindex(start) if start == "__fi static void ipu_csc" else text.index(start)
    return text[i:text.index(end, i)]

source = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <limits>
#include <vector>
#if defined(__x86_64__)
#include <emmintrin.h>
#define _M_X86 1
#define ARCH_X86 1
#define yuv2rgb yuv2rgb_sse2
#else
#define yuv2rgb yuv2rgb_reference
#endif
#define MULTI_ISA_UNSHARED_START
#define __ri __attribute__((noinline))
#define __fi inline
using u8=uint8_t; using u16=uint16_t; using u32=uint32_t;
using s8=int8_t; using s16=int16_t; using s32=int32_t;
"""
source += part("IPU_MultiISA.h", "struct macroblock_8", "struct decoder_t")
source += r"""
alignas(16) struct Decoder {
    macroblock_8 mb8;
    macroblock_rgb32 rgb32;
    macroblock_rgb16 rgb16;
    u8 guard[512];
} decoder;
u16 g_ipu_thresh[2];
rgb16_t g_ipu_vqclut[16]{};
alignas(16) u8 g_ipu_indx4[128];
struct tIPU_CMD_CSC { int MBC, OFM, DTE; void log_from_YCbCr(){} void log_from_RGB32(){} };
struct { int index, pos[2]; } ipu_cmd;
struct { bool WaitingOnIPUFrom; } IPUCoreStatus;
std::vector<u8> input, output;
int cursor, budget, room;
bool getBits64(u8* p, int) {
    if (!budget) return false;
    --budget;
    assert(cursor+8 <= int(input.size()));
    memcpy(p, input.data()+cursor, 8);
    cursor+=8;
    return true;
}
struct { struct {
    int write(const u32* data, int q) {
        const int n=std::min(q, room);
        const auto* p=reinterpret_cast<const u8*>(data);
        output.insert(output.end(), p, p+16*n);
        room-=n;
        return n;
    }
} out; } ipu_fifo;
"""
source += part("yuv2rgb.cpp", "#define IPU_Y_BIAS", "#elif defined(ARCH_ARM64)") + "\n#endif\n"
source += part("IPUdither.cpp", "MULTI_ISA_UNSHARED_START", "MULTI_ISA_UNSHARED_END")
source += part("IPU_MultiISA.cpp", "__fi static void ipu_csc", "__noinline void IPUWorker")
source += part("IPU_MultiISA.cpp", "__ri static bool ipuCSC", "// --------------------------------------------------------------------------------------\n//  CORE Functions")
source += r"""
int main() {
    unsigned seed=7919;
    input.resize(1024*64);
    for(auto& x: input) { seed=1664525u*seed+1013904223u; x=seed>>24; }
    memcpy(&decoder.mb8,input.data(),384);
    if (!std::getenv("IPU_BENCH_ONLY"))
    for (int low : {0, 1, 23, 255, 511}) for (int high : {0, 40, 256, 511}) {
        g_ipu_thresh[0]=low; g_ipu_thresh[1]=high;
        memset(&decoder.rgb16,0x55,512); memset(decoder.guard,0x55,512);
        ipu_csc(decoder.mb8,decoder.rgb32,0);
        auto expected=decoder.rgb32;
        ipu_csc(decoder.mb8,decoder.rgb32,1);
        for(auto& row:expected.c) for(auto& p:row) {p.r^=128;p.g^=128;p.b^=128;}
        assert(!memcmp(&expected,&decoder.rgb32,1024));
        for(auto b:decoder.guard) assert(b==0x55);
        for(int i=0;i<512;i++) assert(((u8*)&decoder.rgb16)[i]==0x55);
    }
    for(int pack:{0,1}) for(int ofm:{0,1}) for(int dte:{0,1}) {
        auto run=[&](int size, bool stalls) {
            cursor=0; output.clear(); ipu_cmd={}; decoder={};
            tIPU_CMD_CSC cmd{64,ofm,dte};
            for(int i=1;;++i) {
                assert(i<50000);
                room=stalls ? (i%9) : size;
                budget=stalls ? 13 : 65536;
                if(pack ? ipuPACK(cmd) : ipuCSC(cmd)) break;
                // The indexed scratch buffer is absent from save states.
                memset(g_ipu_indx4,0xab,sizeof(g_ipu_indx4));
            }
            assert(cursor==64*(pack?1024:384));
            assert(output.size()==64*(ofm?512u:pack?128u:1024u));
        };
        g_ipu_thresh[0]=12; g_ipu_thresh[1]=87;
        run(64,false); const auto ref=output;
        for(int q:{1,3,7,8}) { run(q,false); assert(ref==output); }
        run(8,true); assert(ref==output);
        if(pack && !ofm) continue;
        g_ipu_thresh[0]=g_ipu_thresh[1]=0;
        std::array<double,7> times;
        for(double& elapsed:times) {
            const auto start=std::chrono::steady_clock::now();
            for(int i=0;i<80;i++) run(8,false);
            elapsed=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
        }
        std::sort(times.begin(),times.end());
        uint32_t hash=2166136261u;
        for(auto b:output) hash=(hash^b)*16777619u;
        printf("%s OFM=%d DTE=%d 5120 blocks %.0f us hash=%08x\n", pack?"PACK":"CSC",ofm,dte,times[3],hash);
    }
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "ipu"
    flags = ["-arch", "x86_64"] if platform.system() == "Darwin" and os.getenv("IPU_X86") else []
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O3", *flags, "-x", "c++", "-", "-o", exe],
                   input=source, text=True, check=True)
    subprocess.run([exe], check=True)
