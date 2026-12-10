// ScriptHookVI - native handler scanner (shared by the core DLL and the offline test).
//
// Every script native handler in the Series build looks like this:
//
//   start:  push ... / sub rsp, N          (16-byte aligned function start)
//           cmp  dword ptr [rcx+10h], 0    83 79 10 00
//           (mov rsi, rcx)
//           js   stub
//   body:   ...
//   stub:   mov  rax, [rsi]
//           movabs rcx, HASH               48 B9 imm64
//           mov  [rax], rcx
//           jmp  body
//
// so the 64-bit native hash can be read straight out of each handler.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <vector>

struct ScanHit { uint64_t hash; uint8_t* start; uint8_t prologue; /* bytes of whole instructions before the cmp */ };

// Length of one prologue instruction at p, 0 if it is not one we know to be position independent.
static inline size_t ShviPrologueInsn(const uint8_t* p)
{
    if (p[0] >= 0x50 && p[0] <= 0x57) return 1;                              // push r64
    if (p[0] == 0x41 && p[1] >= 0x50 && p[1] <= 0x57) return 2;              // push r8..r15
    if (p[0] == 0x48 && p[1] == 0x83 && p[2] == 0xEC) return 4;              // sub rsp, imm8
    if (p[0] == 0x48 && p[1] == 0x81 && p[2] == 0xEC) return 7;              // sub rsp, imm32
    if (p[0] == 0xC5 && (p[1] == 0xF8 || p[1] == 0x78) && p[2] == 0x29) {    // vmovaps [rsp+d], xmm
        uint8_t modrm = p[3];
        if ((modrm & 7) != 4 || p[4] != 0x24) return 0;
        if ((modrm >> 6) == 1) return 6;
        if ((modrm >> 6) == 2) return 9;
        if ((modrm >> 6) == 0) return 5;
        return 0;
    }
    if (p[0] == 0x48 && p[1] == 0x8D && p[2] == 0x6C && p[3] == 0x24) return 5; // lea rbp, [rsp+d8]
    if (p[0] == 0x48 && p[1] == 0x8D && p[2] == 0xAC && p[3] == 0x24) return 8; // lea rbp, [rsp+d32]
    return 0;
}

// Walks whole prologue instructions from 'start'; true if it lands exactly on 'cmp'.
static inline bool ShviPrologueReaches(const uint8_t* start, const uint8_t* cmp)
{
    const uint8_t* p = start;
    while (p < cmp) {
        size_t n = ShviPrologueInsn(p);
        if (!n) return false;
        p += n;
    }
    return p == cmp;
}

// Scans [lo, hi) for native handlers. Memory must be readable.
static inline void ShviScanNatives(uint8_t* lo, uint8_t* hi, std::vector<ScanHit>& out)
{
    if (hi - lo < 256) return;
    uint8_t* end = hi - 32;
    for (uint8_t* p = lo + 64; p < end; ++p) {
        if ((p[0] != 0x48 && p[0] != 0x49) || (p[1] & 0xF8) != 0xB8) continue;   // movabs r64, imm64
        const uint8_t* q = p + 10;
        if ((q[0] & 0xF8) != 0x48 || q[1] != 0x89 || q[2] >= 0x40) continue;     // mov [reg], reg
        uint8_t* tgt;
        if (q[3] == 0xE9) tgt = (uint8_t*)q + 8 + *(const int32_t*)(q + 4);
        else if (q[3] == 0xEB) tgt = (uint8_t*)q + 5 + (int8_t)q[4];
        else continue;
        if (tgt < lo + 64 || tgt >= p || p - tgt > 0x40000) continue;            // jumps back into the body
        // the instruction right before 'body' is the js that leads to this stub
        const uint8_t* js; const uint8_t* jsDest;
        if (tgt[-2] == 0x78) { js = tgt - 2; jsDest = tgt + (int8_t)tgt[-1]; }
        else if (tgt[-6] == 0x0F && tgt[-5] == 0x88) { js = tgt - 6; jsDest = tgt + *(const int32_t*)(tgt - 4); }
        else continue;
        if (jsDest > p || p - jsDest > 8) continue;                              // stub = (mov rax,[rsi]) + movabs
        // cmp dword ptr [rcx+10h], 0 shortly before the js
        const uint8_t* cmp = nullptr;
        for (const uint8_t* c = js - 4; c >= js - 12; --c)
            if (c[0] == 0x83 && c[1] == 0x79 && c[2] == 0x10 && c[3] == 0x00) { cmp = c; break; }
        if (!cmp) continue;
        // function start: 16-byte aligned, at most a few lines above the cmp
        uint8_t* start = nullptr; uint8_t* soft = nullptr;
        uint8_t* a = (uint8_t*)((uintptr_t)cmp & ~(uintptr_t)15);
        for (int k = 0; k < 6 && a >= lo + 16; ++k, a -= 16) {
            // keep the farthest candidate that decodes cleanly; padding (int3) in front ends the search
            if (ShviPrologueReaches(a, cmp)) start = a;
            if (a[-1] == 0xCC && a != cmp) { if (!start) soft = a; break; }
        }
        if (!start) start = soft;
        if (!start) continue;
        ScanHit h; h.hash = *(const uint64_t*)(p + 2); h.start = start;
        // bytes of whole, relocatable instructions at the start (for a 5-byte detour)
        size_t n = 0;
        while (start + n < cmp) { size_t l = ShviPrologueInsn(start + n); if (!l) break; n += l; }
        h.prologue = (uint8_t)(n > 255 ? 255 : n);
        out.push_back(h);
    }
}
