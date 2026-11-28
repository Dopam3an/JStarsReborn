// JStarsReborn ISA emulator: MOVBE + BMI1 (+ LZCNT/TZCNT decode) for pre-Haswell hosts.
// See jstars_isa.h for the contract. GPL-2.0-or-later.
#define _GNU_SOURCE
#include "jstars_isa.h"
#include "jstars_os.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__)
#include <cpuid.h>
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <sys/ucontext.h>
#include <ucontext.h>
#endif

void rt_logf(const char *fmt, ...);

JsiCpuWords jsi_cpu_words(void) {
    JsiCpuWords w = {0, 0, 0};
#if defined(__GNUC__)
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (__get_cpuid(1, &a, &b, &c, &d)) w.leaf1_ecx = c;
    if (__get_cpuid_count(7, 0, &a, &b, &c, &d)) w.leaf7_ebx = b;
    if (__get_cpuid(0x80000001u, &a, &b, &c, &d)) w.ext1_ecx = c;
#else
    // MSVC fallback (the runtime exe itself builds with mingw GCC; this is for completeness).
    // Without <cpuid.h> we report nothing and the startup check warns instead of stopping.
#endif
    return w;
}

typedef struct { const char *name; int word; uint32_t bit; unsigned set; } JsiSet;
enum { W1 = 0, W7, WX };
static const JsiSet fatal_sets[] = {
    {"SSE4.2", W1, 1u << 20, 0}, {"POPCNT", W1, 1u << 23, 0}, {"AVX", W1, 1u << 28, 0},
};
static const JsiSet rewritable_sets[] = {
    {"MOVBE", W1, 1u << 22, JSI_SET_MOVBE}, {"F16C", W1, 1u << 29, JSI_SET_F16C},
    {"BMI1", W7, 1u << 3, JSI_SET_BMI1}, {"LZCNT", WX, 1u << 5, JSI_SET_LZCNT},
};

static int collect(const JsiSet *sets, size_t n, JsiCpuWords w, char *out, size_t size, unsigned *mask) {
    const uint32_t v[3] = {w.leaf1_ecx, w.leaf7_ebx, w.ext1_ecx};
    int miss = 0;
    size_t used = 0;
    *mask = 0;
    if (out && size) out[0] = 0;
    for (size_t i = 0; i < n; ++i) {
        if (v[sets[i].word] & sets[i].bit) continue;
        if (out && used < size) {
            int k = snprintf(out + used, size - used, "%s%s", miss ? ", " : "", sets[i].name);
            if (k < 0) break;
            used += (size_t)k;
            if (used >= size) { used = size - 1; break; }
        }
        *mask |= sets[i].set;
        ++miss;
    }
    return miss;
}

unsigned jsi_missing_rewritable(JsiCpuWords w, char *out, size_t n) {
    unsigned m = 0;
    collect(rewritable_sets, sizeof rewritable_sets / sizeof *rewritable_sets, w, out, n, &m);
    return m;
}

int jsi_missing_fatal(JsiCpuWords w, char *out, size_t n) {
    unsigned m = 0;
    return collect(fatal_sets, sizeof fatal_sets / sizeof *fatal_sets, w, out, n, &m);
}

void jsi_log_startup(void) {
    JsiCpuWords w = jsi_cpu_words();
    char fatal[128] = {0}, rw[128] = {0};
    int nf = jsi_missing_fatal(w, fatal, sizeof fatal);
    unsigned rwmask = jsi_missing_rewritable(w, rw, sizeof rw);
    if (nf) {
        rt_logf("CPU check: FATAL missing %s (needs SSE4.2/POPCNT/AVX: Sandy Bridge 2011+ or newer)", fatal);
    } else if (rwmask) {
        rt_logf("CPU check: missing %s; MOVBE/BMI1 faults will be emulated; LZCNT/TZCNT sites are rewritten at load (see jsi_patch_code)", rw);
    } else {
        rt_logf("CPU check: complete (MOVBE BMI1 LZCNT F16C present)");
    }
}

// ---- decoder/emulator -------------------------------------------------------

enum { NOREG = 0xFF };
enum { K_MOVBE_LOAD = 1, K_MOVBE_STORE, K_LZCNT, K_TZCNT, K_ANDN, K_BEXTR, K_BLSI, K_BLSMSK, K_BLSR };

static uint64_t width_mask(int w) { return w == 64 ? ~0ull : (1ull << w) - 1; }

static uint64_t zf_sf(int width, uint64_t r) {
    return (r == 0 ? (uint64_t)JSI_ZF : 0) | ((r >> (width - 1)) & 1 ? (uint64_t)JSI_SF : 0);
}

static uint64_t bswap_for(int width, uint64_t v) {
    if (width == 16) return (uint64_t)__builtin_bswap16((uint16_t)v);
    if (width == 32) return (uint64_t)__builtin_bswap32((uint32_t)v);
    return __builtin_bswap64(v);
}

// Decoded memory operand.
typedef struct {
    int is_mem;      // 0 = register direct (no emulation needed here)
    int rip_rel;     // RIP-relative: addr = rip + len + disp
    int base;        // 0..15 or NOREG
    int index;       // 0..15 or NOREG
    int scale;       // 1/2/4/8
    int64_t disp;
    int addr32;      // 0x67 addressing: use low 32 bits of base/index
    size_t len;      // total instruction length once disp is known
} MemDec;

// Decode ModRM (+SIB+disp) at bytes[modrm] with R/X/B extensions.
// start = instruction start index (for length), rip = fault RIP (for RIP-relative).
// Returns 0 on truncation/invalid, else 1 with *m filled (is_mem=0 for mod==3).
static int decode_modrm(const uint8_t *b, size_t avail, size_t modrm, int R, int X, int B,
                        int addr32, uintptr_t rip, size_t start, MemDec *m, int *reg_out) {
    (void)rip; // only mem_addr needs it; decoding stores disp for later
    if (modrm >= avail) return 0;
    uint8_t modrmb = b[modrm];
    int mod = modrmb >> 6, reg = ((modrmb >> 3) & 7) | (R << 3), rm = (modrmb & 7) | (B << 3);
    if (reg_out) *reg_out = reg;
    m->is_mem = (mod != 3);
    m->rip_rel = 0; m->base = NOREG; m->index = NOREG; m->scale = 1; m->disp = 0; m->addr32 = addr32;
    if (!m->is_mem) { m->len = modrm + 1 - start; return 1; }
    size_t p = modrm + 1;
    int base = -1, index = -1, scale = 1;
    if ((modrmb & 7) == 4) { // SIB
        if (p >= avail) return 0;
        uint8_t sib = b[p++];
        scale = 1 << (sib >> 6);
        index = ((sib >> 3) & 7) | (X << 3);
        base = (sib & 7) | (B << 3);
        if (base == 5 && mod == 0) base = -1; // SIB base 101 (RBP/R13 without B): disp32, no base
        if ((sib >> 3 & 7) == 4 && X == 0) index = -1; // ESP/RSP cannot be index (without X)
        // With X==1, index 4|8=RSP/R12 is a valid index register.
    } else {
        base = rm;
    }
    size_t disp_len = 0;
    if (rm == 5 && mod == 0 && (modrmb & 7) != 4) {
        // mod==00, r/m==101 (RBP/RIP without B): RIP-relative. With B==1 rm==13 ([R13]+disp32).
        m->rip_rel = 1; disp_len = 4;
    } else if ((modrmb & 7) == 5 && mod == 0) {
        disp_len = 4; // REX.B: [R13]+disp32 (base already holds 13, not RIP-relative)
    } else if (mod == 1) {
        disp_len = 1;
    } else if (mod == 2) {
        disp_len = 4;
    } else if (mod == 0 && base == -1) {
        disp_len = 4; // SIB with no base
    }
    if (p + disp_len > avail) return 0;
    int64_t disp = 0;
    if (disp_len == 1) disp = (int8_t)b[p];
    else if (disp_len == 4) disp = (int32_t)((uint32_t)b[p] | (uint32_t)b[p+1] << 8 | (uint32_t)b[p+2] << 16 | (uint32_t)b[p+3] << 24);
    m->len = p + disp_len - start;
    if (m->rip_rel) {
        m->disp = disp; // resolved later as rip + len + disp
        return 1;
    }
    if (base >= 0) m->base = base;
    if (index >= 0) m->index = index;
    m->scale = scale;
    m->disp = disp;
    return 1;
}

static uintptr_t mem_addr(const MemDec *m, const JsiRegs *r, uintptr_t rip) {
    if (m->rip_rel) return rip + m->len + (uint64_t)(int64_t)m->disp;
    uint64_t a = (uint64_t)(uint64_t)m->disp;
    if (m->base != NOREG) {
        uint64_t bv = r->gpr[m->base];
        if (m->addr32) bv = (uint32_t)bv;
        a += bv;
    }
    if (m->index != NOREG) {
        uint64_t iv = r->gpr[m->index];
        if (m->addr32) iv = (uint32_t)iv;
        a += iv * (uint64_t)m->scale;
    }
    if (m->addr32) a = (uint32_t)a;
    return (uintptr_t)a;
}

static uint64_t read_reg(const JsiRegs *r, int reg, int width) {
    if (reg == NOREG) return 0;
    return r->gpr[reg] & width_mask(width);
}

static void write_dst(JsiRegs *r, int dst, int width, uint64_t v, int is_mem_dst, uintptr_t addr) {
    if (is_mem_dst) {
        if (width == 16) { uint16_t t = (uint16_t)v; os_safe_write((void *)addr, &t, 2); }
        else if (width == 32) { uint32_t t = (uint32_t)v; os_safe_write((void *)addr, &t, 4); }
        else os_safe_write((void *)addr, &v, 8);
        return;
    }
    if (width == 64) r->gpr[dst] = v;
    else if (width == 32) r->gpr[dst] = (uint32_t)v;
    else r->gpr[dst] = (r->gpr[dst] & ~0xffffull) | (v & 0xffffull);
}

static uint64_t read_mem(const MemDec *m, const JsiRegs *r, uintptr_t rip, int width, int *ok) {
    uintptr_t a = mem_addr(m, r, rip);
    uint64_t v = 0;
    size_t want = width == 16 ? 2 : width == 32 ? 4 : 8;
    *ok = os_safe_read(&v, (const void *)a, want) == want;
    // os_safe_read writes the first bytes; mask off anything beyond want on short reads.
    if (want == 2) v &= 0xffffull;
    else if (want == 4) v &= 0xffffffffull;
    return v;
}

static void set_flags(JsiRegs *r, uint64_t mask, uint64_t v) {
    r->rflags = (r->rflags & ~mask) | (v & mask);
}

static void mn_copy(char *out, size_t cap, const char *s) {
    if (!out || !cap) return;
    snprintf(out, cap, "%s", s);
}

int jsi_emulate(const uint8_t *ip, size_t avail, JsiRegs *regs, size_t *out_len,
                char *mn_out, size_t mn_cap) {
    if (avail == 0) return 0;
    extern uintptr_t jsi_fault_rip_tls;
    uintptr_t rip = jsi_fault_rip_tls;
    // ---- VEX path (BMI1/BMI2/F16C) ----
    if (ip[0] == 0xC4) {
        if (avail < 5) return 0; // C4 + P1 + P2 + op + ModRM: 5 bytes minimum (register form)
        uint8_t p1 = ip[1], p2 = ip[2], op = ip[3];
        int m = p1 & 0x1F;
        int R = ((p1 >> 7) & 1) ^ 1, X = ((p1 >> 6) & 1) ^ 1, B = ((p1 >> 5) & 1) ^ 1;
        int W = (p2 >> 7) & 1, vvvv = ((~p2) >> 3) & 0xF, L = (p2 >> 2) & 1, pp = p2 & 3;
        if (m == 3) { mn_copy(mn_out, mn_cap, "F16C"); return -1; } // 0F3A: VCVTPH2PS/VCVTPS2PH
        if (m != 2) return 0; // not 0F38: some other VEX (AVX etc.), not ours
        if (L != 0 || pp != 0) return 0;
        if (op == 0xF5 || op == 0xF6) { mn_copy(mn_out, mn_cap, op == 0xF5 ? "PDEP" : "PEXT"); return -1; }
        if (op == 0xF2) { // ANDN dest, src1, src2
            int dest = 0;
            MemDec mem = {0};
            if (!decode_modrm(ip, avail, 4, R, X, B, 0, rip, 0, &mem, &dest)) return 0;
            int width = W ? 64 : 32;
            uint64_t s1 = read_reg(regs, vvvv, width), s2 = 0;
            if (!mem.is_mem) s2 = read_reg(regs, (ip[4] & 7) | (B << 3), width);
            else { int ok = 0; s2 = read_mem(&mem, regs, rip, width, &ok); if (!ok) return 0; }
            uint64_t res = (~s1 & s2) & width_mask(width);
            if (!mem.is_mem) {
                // dest is a register; mem.is_mem==0 means r/m was a register, dest=reg field.
                write_dst(regs, dest, width, res, 0, 0);
            } else {
                write_dst(regs, dest, width, res, 0, 0);
            }
            set_flags(regs, (uint64_t)(JSI_SF | JSI_ZF | JSI_CF | JSI_OF), zf_sf(width, res));
            if (out_len) *out_len = mem.len;
            mn_copy(mn_out, mn_cap, "ANDN");
            return 1;
        }
        if (op == 0xF7) { // BEXTR dest, src, control
            int dest = 0;
            MemDec mem = {0};
            if (!decode_modrm(ip, avail, 4, R, X, B, 0, rip, 0, &mem, &dest)) return 0;
            int width = W ? 64 : 32;
            uint64_t src = 0;
            if (!mem.is_mem) src = read_reg(regs, (ip[4] & 7) | (B << 3), width);
            else { int ok = 0; src = read_mem(&mem, regs, rip, width, &ok); if (!ok) return 0; }
            uint64_t ctrl = read_reg(regs, vvvv, width);
            uint64_t start = ctrl & 0xFF, len = (ctrl >> 8) & 0xFF, res = 0;
            if (start < (uint64_t)width && len != 0) {
                if (len > (uint64_t)width - start) len = (uint64_t)width - start;
                res = (src >> start) & (len == 64 ? ~0ull : ((len == 64 ? ~0ull : (1ull << len) - 1)));
            }
            write_dst(regs, dest, width, res, 0, 0);
            set_flags(regs, (uint64_t)(JSI_ZF | JSI_CF | JSI_OF), res == 0 ? (uint64_t)JSI_ZF : 0);
            if (out_len) *out_len = mem.len;
            mn_copy(mn_out, mn_cap, "BEXTR");
            return 1;
        }
        if (op == 0xF3) { // Group 17: dest=vvvv, src=r/m
            if (avail < 5) return 0;
            int ext = (ip[4] >> 3) & 7;
            const char *mn = ext == 1 ? "BLSR" : ext == 2 ? "BLSMSK" : ext == 3 ? "BLSI" : NULL;
            if (!mn) return 0;
            if (R != 0) return 0; // reg field is the fixed /1 /2 /3 extension
            int dest = vvvv;
            MemDec mem = {0};
            int dummy = 0;
            if (!decode_modrm(ip, avail, 4, 0, X, B, 0, rip, 0, &mem, &dummy)) return 0;
            int width = W ? 64 : 32;
            uint64_t src = 0;
            if (!mem.is_mem) src = read_reg(regs, (ip[4] & 7) | (B << 3), width);
            else { int ok = 0; src = read_mem(&mem, regs, rip, width, &ok); if (!ok) return 0; }
            src &= width_mask(width);
            uint64_t res = 0, fl = 0;
            if (ext == 3) { res = (src & (0 - src)) & width_mask(width); fl = zf_sf(width, res) | (src != 0 ? (uint64_t)JSI_CF : 0); }
            else if (ext == 2) { res = (src ^ (src - 1)) & width_mask(width); fl = (zf_sf(width, res) & (uint64_t)JSI_SF) | (src == 0 ? (uint64_t)JSI_CF : 0); }
            else { res = (src & (src - 1)) & width_mask(width); fl = zf_sf(width, res) | (src == 0 ? (uint64_t)JSI_CF : 0); }
            write_dst(regs, dest, width, res, 0, 0);
            set_flags(regs, (uint64_t)(JSI_SF | JSI_ZF | JSI_CF | JSI_OF), fl);
            if (out_len) *out_len = mem.len;
            mn_copy(mn_out, mn_cap, mn);
            return 1;
        }
        return 0;
    }
    if (ip[0] == 0xC5) return 0; // 2-byte VEX only encodes 0F map: AVX, never BMI1/MOVBE.

    // ---- legacy path: prefixes, then 0F 38 F0/F1 (MOVBE) or F3 0F BC/BD (TZCNT/LZCNT) ----
    {
        size_t p = 0;
        int has66 = 0, addr32 = 0, rep = 0, lock = 0, seg = 0;
        for (int k = 0; k < 5 && p < avail; ++k) {
            uint8_t c = ip[p];
            if (c == 0x66) { has66 = 1; ++p; }
            else if (c == 0x67) { addr32 = 1; ++p; }
            else if (c == 0xF2 || c == 0xF3) { rep = c; ++p; }
            else if (c == 0xF0) { lock = 1; ++p; }
            else if (c == 0x2E || c == 0x3E || c == 0x26 || c == 0x36 || c == 0x64 || c == 0x65) { seg = 1; ++p; }
            else break;
        }
        int rex = 0, W = 0, R = 0, X = 0, B = 0;
        if (p < avail && (ip[p] & 0xF0) == 0x40) {
            rex = ip[p++];
            W = (rex >> 3) & 1; R = (rex >> 2) & 1; X = (rex >> 1) & 1; B = rex & 1;
        }
        if (p + 1 >= avail) return 0;
        if (ip[p] != 0x0F) return 0;
        // MOVBE: 0F 38 F0/F1
        if (p + 2 < avail && ip[p+1] == 0x38 && (ip[p+2] == 0xF0 || ip[p+2] == 0xF1)) {
            if (lock || seg) { mn_copy(mn_out, mn_cap, "MOVBE"); return -1; }
            if (rep) return 0;
            int is_load = ip[p+2] == 0xF0;
            MemDec mem = {0};
            int reg = 0;
            (void)rex;
            if (!decode_modrm(ip, avail, p + 3, R, X, B, addr32, rip, 0, &mem, &reg)) return 0;
            if (!mem.is_mem) { mn_copy(mn_out, mn_cap, "MOVBE"); return -1; } // mod==3 is #UD
            int width = has66 ? 16 : (W ? 64 : 32);
            if (is_load) {
                int ok = 0;
                uint64_t v = read_mem(&mem, regs, rip, width, &ok);
                if (!ok) return 0;
                write_dst(regs, reg, width, bswap_for(width, v), 0, 0);
            } else {
                uint64_t v = read_reg(regs, reg, width);
                uintptr_t a = mem_addr(&mem, regs, rip);
                if (width == 16) { uint16_t t = (uint16_t)bswap_for(16, v); if (os_safe_write((void *)a, &t, 2) != 2) return 0; }
                else if (width == 32) { uint32_t t = (uint32_t)bswap_for(32, v); if (os_safe_write((void *)a, &t, 4) != 4) return 0; }
                else { uint64_t t = bswap_for(64, v); if (os_safe_write((void *)a, &t, 8) != 8) return 0; }
            }
            if (out_len) *out_len = mem.len;
            mn_copy(mn_out, mn_cap, "MOVBE");
            return 1;
        }
        // LZCNT/TZCNT: F3 0F BD/BC (2 opcode bytes: ModRM sits at p+2, unlike MOVBE's p+3)
        if (p + 2 < avail && rep == 0xF3 && ip[p] == 0x0F && (ip[p+1] == 0xBC || ip[p+1] == 0xBD)) {
            int is_lz = ip[p+1] == 0xBD;
            if (lock || seg) { mn_copy(mn_out, mn_cap, is_lz ? "LZCNT" : "TZCNT"); return -1; }
            MemDec mem = {0};
            int dest = 0;
            if (!decode_modrm(ip, avail, p + 2, R, X, B, addr32, rip, 0, &mem, &dest)) return 0;
            int width = has66 ? 16 : (W ? 64 : 32);
            uint64_t src = 0;
            if (!mem.is_mem) src = read_reg(regs, (ip[p+2] & 7) | (B << 3), width);
            else { int ok = 0; src = read_mem(&mem, regs, rip, width, &ok); if (!ok) return 0; }
            src &= width_mask(width);
            uint64_t res;
            if (src == 0) res = (uint64_t)width;
            else if (is_lz) res = (uint64_t)__builtin_clzll(src) - (64 - (uint64_t)width);
            else res = (uint64_t)__builtin_ctzll(src);
            write_dst(regs, dest, width, res, 0, 0);
            // CF/ZF exact per SDM; SF/OF/AF/PF are undefined after LZCNT/TZCNT, so
            // force them to 0 — the same value the inline block canonicalizes to —
            // keeping the fault path and the fast path indistinguishable.
            set_flags(regs, (uint64_t)(JSI_CF | JSI_ZF | JSI_SF | JSI_OF | JSI_AF | JSI_PF),
                      (src == 0 ? (uint64_t)JSI_CF : 0) | (res == 0 ? (uint64_t)JSI_ZF : 0));
            if (out_len) *out_len = mem.len;
            mn_copy(mn_out, mn_cap, is_lz ? "LZCNT" : "TZCNT");
            return 1;
        }
        return 0;
    }
}

// Decode-only for the fault log: no register or memory effects.
int jsi_decode(const uint8_t *ip, size_t avail, char *mn_out, size_t mn_cap, size_t *out_len) {
    if (avail == 0) return 0;
    if (ip[0] == 0xC4) {
        if (avail < 5) return 0;
        uint8_t p1 = ip[1], p2 = ip[2], op = ip[3];
        int m = p1 & 0x1F, L = (p2 >> 2) & 1, pp = p2 & 3;
        if (m == 3) {
            MemDec mem = {0};
            int R = ((p1 >> 7) & 1) ^ 1, X = ((p1 >> 6) & 1) ^ 1, B = ((p1 >> 5) & 1) ^ 1;
            int dummy = 0;
            if (!decode_modrm(ip, avail, 4, R, X, B, 0, 0, 0, &mem, &dummy)) return 0;
            if (out_len) *out_len = mem.len;
            mn_copy(mn_out, mn_cap, "F16C");
            return 1;
        }
        if (m != 2 || L != 0 || pp != 0) return 0;
        if (op == 0xF5) { MemDec mem = {0}; int R = ((p1 >> 7) & 1) ^ 1, X = ((p1 >> 6) & 1) ^ 1, B = ((p1 >> 5) & 1) ^ 1, d = 0;
            if (!decode_modrm(ip, avail, 4, R, X, B, 0, 0, 0, &mem, &d)) return 0;
            if (out_len) *out_len = mem.len; mn_copy(mn_out, mn_cap, "PDEP"); return 1; }
        if (op == 0xF6) { MemDec mem = {0}; int R = ((p1 >> 7) & 1) ^ 1, X = ((p1 >> 6) & 1) ^ 1, B = ((p1 >> 5) & 1) ^ 1, d = 0;
            if (!decode_modrm(ip, avail, 4, R, X, B, 0, 0, 0, &mem, &d)) return 0;
            if (out_len) *out_len = mem.len; mn_copy(mn_out, mn_cap, "PEXT"); return 1; }
        if (op == 0xF2 || op == 0xF7) {
            MemDec mem = {0};
            int R = ((p1 >> 7) & 1) ^ 1, X = ((p1 >> 6) & 1) ^ 1, B = ((p1 >> 5) & 1) ^ 1, d = 0;
            if (!decode_modrm(ip, avail, 4, R, X, B, 0, 0, 0, &mem, &d)) return 0;
            if (out_len) *out_len = mem.len;
            mn_copy(mn_out, mn_cap, op == 0xF2 ? "ANDN" : "BEXTR");
            return 1;
        }
        if (op == 0xF3) {
            if (avail < 5) return 0;
            int ext = (ip[4] >> 3) & 7;
            const char *mn = ext == 1 ? "BLSR" : ext == 2 ? "BLSMSK" : ext == 3 ? "BLSI" : NULL;
            if (!mn) return 0;
            MemDec mem = {0};
            int X = ((p1 >> 6) & 1) ^ 1, B = ((p1 >> 5) & 1) ^ 1, d = 0;
            if (!decode_modrm(ip, avail, 4, 0, X, B, 0, 0, 0, &mem, &d)) return 0;
            if (out_len) *out_len = mem.len;
            mn_copy(mn_out, mn_cap, mn);
            return 1;
        }
        return 0;
    }
    if (ip[0] == 0xC5) return 0;
    {
        size_t p = 0;
        int has66 = 0, addr32 = 0, rep = 0;
        for (int k = 0; k < 5 && p < avail; ++k) {
            uint8_t c = ip[p];
            if (c == 0x66) { has66 = 1; ++p; }
            else if (c == 0x67) { addr32 = 1; ++p; }
            else if (c == 0xF2 || c == 0xF3) { rep = c; ++p; }
            else if (c == 0xF0 || c == 0x2E || c == 0x3E || c == 0x26 || c == 0x36 || c == 0x64 || c == 0x65) { ++p; }
            else break;
        }
        int W = 0, R = 0, X = 0, B = 0;
        if (p < avail && (ip[p] & 0xF0) == 0x40) {
            uint8_t rex = ip[p++];
            W = (rex >> 3) & 1; R = (rex >> 2) & 1; X = (rex >> 1) & 1; B = rex & 1;
        }
        (void)has66;
        if (p + 2 >= avail || ip[p] != 0x0F) return 0;
        if (ip[p+1] == 0x38 && (ip[p+2] == 0xF0 || ip[p+2] == 0xF1)) {
            MemDec mem = {0};
            int d = 0;
            if (!decode_modrm(ip, avail, p + 3, R, X, B, addr32, 0, 0, &mem, &d)) return 0;
            if (out_len) *out_len = mem.len;
            mn_copy(mn_out, mn_cap, "MOVBE");
            return 1;
        }
        if (rep == 0xF3 && (ip[p+1] == 0xBC || ip[p+1] == 0xBD)) {
            MemDec mem = {0};
            int d = 0;
            if (!decode_modrm(ip, avail, p + 2, R, X, B, addr32, 0, 0, &mem, &d)) return 0;
            if (out_len) *out_len = mem.len;
            mn_copy(mn_out, mn_cap, ip[p+1] == 0xBD ? "LZCNT" : "TZCNT");
            return 1;
        }
        (void)W;
        return 0;
    }
}

// ---- LZCNT/TZCNT load-time rewrite ------------------------------------------------------------
// Without LZCNT (and BMI1 for TZCNT) the CPU runs F3 0F BD / F3 0F BC as BSR / BSF: no fault, but a
// different result (BSR returns the index of the top set bit, LZCNT the count of leading zeros; for a
// zero input both BSR and BSF leave the destination undefined). A fault handler can never see them,
// so at load time every such instruction in an executable segment is overwritten with UD2 (0F 0B).
// The original bytes are kept in a table keyed by the instruction address; jsi_handle_fault() looks the
// faulting RIP up there and emulates the saved bytes with jsi_emulate(), then resumes after them.
typedef struct { uintptr_t addr; uint8_t orig[15]; } JsiSite;
enum { JSI_MAX_SITES = 1024 };
static JsiSite g_sites[JSI_MAX_SITES];
static size_t g_nsites;

static const JsiSite *jsi_find_site(uintptr_t rip) {
    size_t lo = 0, hi = g_nsites;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (g_sites[mid].addr < rip) lo = mid + 1; else hi = mid;
    }
    return (lo < g_nsites && g_sites[lo].addr == rip) ? &g_sites[lo] : NULL;
}

static int jsi_add_site(uintptr_t addr, const uint8_t *orig15) {
    if (g_nsites >= JSI_MAX_SITES) return 0;
    size_t pos = 0;
    while (pos < g_nsites && g_sites[pos].addr < addr) ++pos;
    memmove(&g_sites[pos + 1], &g_sites[pos], (g_nsites - pos) * sizeof g_sites[0]);
    g_sites[pos].addr = addr;
    memcpy(g_sites[pos].orig, orig15, 15);
    ++g_nsites;
    return 1;
}

// Test hook for --selftest-host: 1 when jsi_patch_code[_ex] rewrote the instruction at addr.
int jsi_is_patched(const void *addr) { return jsi_find_site((uintptr_t)addr) != NULL; }

static int jsi_is_prefix_byte(uint8_t c) {
    return c == 0x66 || c == 0x67 || c == 0xF0 || c == 0xF2 || c == 0xF3 ||
           c == 0x2E || c == 0x36 || c == 0x3E || c == 0x26 || c == 0x64 || c == 0x65;
}

static int jsi_fast_defer_armed(void); // below (Windows thread / Linux stub)
static size_t jsi_fast_record_sites(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap,
                                    int need_lz, int need_tz);
static size_t jsi_fast_patch_recorded(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap,
                                      size_t used_in, int need_lz, int need_tz, size_t *used_out, int live);

size_t jsi_patch_code_ex(uint8_t *code, size_t size, int need_lz, int need_tz) {
    size_t nlz = 0, ntz = 0, skipped = 0;
    for (size_t i = 0; i + 4 <= size; ++i) {
        if (code[i] != 0xF3) continue;
        size_t j = i + 1;
        if ((code[j] & 0xF0) == 0x40) ++j;       // optional REX
        if (j + 2 >= size || code[j] != 0x0F) continue;
        int is_lz = code[j + 1] == 0xBD, is_tz = code[j + 1] == 0xBC;
        if (!((is_lz && need_lz) || (is_tz && need_tz))) continue;
        uint8_t buf[15];
        size_t n = size - i < sizeof buf ? size - i : sizeof buf;
        memset(buf, 0x90, sizeof buf);
        memcpy(buf, code + i, n);
        char mn[16] = {0};
        size_t len = 0;
        if (!jsi_decode(buf, n, mn, sizeof mn, &len) || len < 4 || len > 15) { ++skipped; continue; }
        // A byte before F3 that looks like a legacy prefix may be a real prefix (then the instruction starts
        // there and the fault RIP is that earlier byte) or just the tail of the previous instruction (then the
        // fault RIP is the F3 itself). jsi_handle_fault() resolves both, so every site is patched.
        if (!jsi_add_site((uintptr_t)(code + i), buf)) {
            rt_logf("ISA patch: site table full (%u); remaining LZCNT/TZCNT left untouched", (unsigned)JSI_MAX_SITES);
            ++skipped;
            break;
        }
        code[i] = 0x0F;
        code[i + 1] = 0x0B;                       // UD2
        if (is_lz) ++nlz; else ++ntz;
        i += len - 1;
    }
    if (nlz || ntz || skipped)
        rt_logf("ISA patch: %u LZCNT + %u TZCNT rewritten to UD2 in [%p, +0x%x), %u skipped",
                (unsigned)nlz, (unsigned)ntz, (void *)code, (unsigned)size, (unsigned)skipped);
    return nlz + ntz;
}

size_t jsi_patch_code(uint8_t *code, size_t size) {
    if (getenv("JSTARS_NO_LZCNT_PATCH")) return 0;   // A/B switch for diagnosis
    // v15.2: the UD2 rewrite ALWAYS runs, including deferred runs. Boot is
    // bit-identical to parked; the deferred selection was recorded while the
    // bytes were raw (jsi_fast_patch_lzcnt runs before us in the loader) and
    // the trigger patches the recorded list. (v15.1 skipped the rewrite in
    // defer mode and hung the boot 3/3 with a black screen after SubmitGfx #1.)
    JsiCpuWords w = jsi_cpu_words();
    int need_lz = !(w.ext1_ecx & (1u << 5));          // CPUID 80000001h:ECX.LZCNT
    int need_tz = !(w.leaf7_ebx & (1u << 3));         // CPUID 7:EBX.BMI1 (TZCNT)
    if (!need_lz && !need_tz) return 0;
    return jsi_patch_code_ex(code, size, need_lz, need_tz);
}

// ---- BMI1 fast path: ANDN / BEXTR / BLSR / BLSMSK / BLSI without a fault -------------------------------
// Emulating these through exceptions costs thousands of cycles per instruction and the hot loops of the game
// execute hundreds of thousands per second. For the sites listed in k_hot_sites (observed in real runs of
// J-Stars Victory VS+ US 01.02) the instruction is replaced at load time by "jmp rel32" to a short block that
// computes the same result and the same defined flags with ordinary instructions, then jumps back. Memory
// operands are first loaded into the destination register with the original ModRM/SIB/disp bytes.
// Forms that are not handled (RIP-relative, rsp as a register operand, register aliasing that needs a scratch
// we cannot spare) are left alone: they keep going through the fault handler.
typedef struct { uint8_t *p; uint8_t *end; int err; } JsiAsm;

static void a8(JsiAsm *a, unsigned v) { if (a->p >= a->end) { a->err = 1; return; } *a->p++ = (uint8_t)v; }
static void a32(JsiAsm *a, uint32_t v) { for (int i = 0; i < 4; ++i) a8(a, (v >> (8 * i)) & 0xFF); }
static void a_rex(JsiAsm *a, int w, int r, int x, int b) { a8(a, 0x40 | (w ? 8 : 0) | ((r & 1) << 2) | ((x & 1) << 1) | (b & 1)); }
// "op r/m, reg": 89 mov, 21 and, 31 xor, 85 test
static void a_op_rr(JsiAsm *a, int w, unsigned opc, int rm, int reg) {
    a_rex(a, w, reg >> 3, 0, rm >> 3); a8(a, opc); a8(a, 0xC0 | ((reg & 7) << 3) | (rm & 7));
}
// "op r/m" with an opcode extension: F7 /2 not, F7 /3 neg, FF /1 dec, D3 /4 shl cl, D3 /5 shr cl
static void a_grp(JsiAsm *a, int w, unsigned opc, int ext, int rm) {
    a_rex(a, w, 0, 0, rm >> 3); a8(a, opc); a8(a, 0xC0 | (ext << 3) | (rm & 7));
}
// "op r/m, imm8": C1 /5 shr, 83 /7 cmp, 83 /1 or
static void a_grp_i8(JsiAsm *a, int w, unsigned opc, int ext, int rm, unsigned imm) {
    a_grp(a, w, opc, ext, rm); a8(a, imm);
}
static void a_lea_dec(JsiAsm *a, int w, int dst, int src) {           // lea dst,[src-1]
    a_rex(a, w, dst >> 3, 0, src >> 3); a8(a, 0x8D);
    if ((src & 7) == 4) { a8(a, 0x44 | ((dst & 7) << 3)); a8(a, 0x24); }
    else a8(a, 0x40 | ((dst & 7) << 3) | (src & 7));
    a8(a, 0xFF);
}
static void a_rsp_adj(JsiAsm *a, int32_t d) { a8(a, 0x48); a8(a, 0x8D); a8(a, 0xA4); a8(a, 0x24); a32(a, (uint32_t)d); } // lea rsp,[rsp+d]: leaves flags alone
static void a_push(JsiAsm *a, int r) { if (r >= 8) a8(a, 0x41); a8(a, 0x50 + (r & 7)); }
static void a_pop(JsiAsm *a, int r) { if (r >= 8) a8(a, 0x41); a8(a, 0x58 + (r & 7)); }
static void a_mov_imm32(JsiAsm *a, int r, uint32_t v) { if (r >= 8) a8(a, 0x41); a8(a, 0xB8 + (r & 7)); a32(a, v); }
static void a16(JsiAsm *a, uint32_t v) { a8(a, v & 0xFF); a8(a, (v >> 8) & 0xFF); }
static void a_mov_imm16(JsiAsm *a, int r, uint32_t v) { a8(a, 0x66); if (r >= 8) a8(a, 0x41); a8(a, 0xB8 + (r & 7)); a16(a, v); } // 66 prefix: mov r16,imm16 (upper half preserved)
static void a_movzx8(JsiAsm *a, int dst, int src) {                   // movzx dst32, src8 (REX always present: sil/dil/r8b.. are intended)
    a_rex(a, 0, dst >> 3, 0, src >> 3); a8(a, 0x0F); a8(a, 0xB6); a8(a, 0xC0 | ((dst & 7) << 3) | (src & 7));
}
static uint8_t *a_j8(JsiAsm *a, unsigned opc) { a8(a, opc); a8(a, 0); return a->err ? NULL : a->p - 1; }
static void a_bind(JsiAsm *a, uint8_t *rel) {
    if (!rel || a->err) return;
    long d = (long)(a->p - (rel + 1));
    if (d > 127) { a->err = 1; return; }
    *rel = (uint8_t)d;
}

typedef struct {
    int op;                  // 0 ANDN, 1 BEXTR, 2 BLSR, 3 BLSMSK, 4 BLSI
    int w;                   // 1 = 64-bit operands
    int dst, a;              // ANDN: a = first source (inverted); BEXTR: a = control; BLS*: dst is VEX.vvvv, a unused
    int rm;                  // register operand, or -1 for a memory operand
    int vx, vb;              // VEX.X / VEX.B as REX bits (memory form)
    uint8_t mem[6];          // ModRM, SIB, displacement of the memory operand (verbatim)
    size_t memlen, len;
} JsiBmi;

static int jsi_bmi_parse(const uint8_t *p, size_t avail, JsiBmi *o) {
    if (avail < 5 || p[0] != 0xC4) return 0;
    unsigned b1 = p[1], b2 = p[2], opc = p[3], modrm = p[4];
    if ((b1 & 0x1F) != 2 || (b2 & 7) != 0) return 0;      // 0F38 map, L=0, pp=none
    int R = !(b1 & 0x80), X = !(b1 & 0x40), B = !(b1 & 0x20);
    int vvvv = (~b2 >> 3) & 15;
    int mod = modrm >> 6, reg = (modrm >> 3) & 7, rm = modrm & 7;
    memset(o, 0, sizeof *o);
    o->w = (b2 >> 7) & 1;
    switch (opc) {
        case 0xF2: o->op = 0; o->dst = reg | (R << 3); o->a = vvvv; break;
        case 0xF7: o->op = 1; o->dst = reg | (R << 3); o->a = vvvv; break;
        case 0xF3:
            if (reg < 1 || reg > 3) return 0;
            o->op = 1 + reg; o->dst = vvvv; o->a = -1; break;
        default: return 0;
    }
    size_t n = 5;
    if (mod == 3) { o->rm = rm | (B << 3); }
    else {
        if (mod == 0 && rm == 5) return 0;                // RIP-relative: not handled
        size_t extra = 0;
        if (rm == 4) {
            if (avail < 6) return 0;
            extra += 1;
            if (mod == 0 && (p[5] & 7) == 5) extra += 4;  // SIB without base: disp32
        }
        if (mod == 1) extra += 1; else if (mod == 2) extra += 4;
        n = 5 + extra;
        if (avail < n || 1 + extra > sizeof o->mem) return 0;
        o->rm = -1; o->vx = X; o->vb = B;
        memcpy(o->mem, p + 4, 1 + extra);
        o->memlen = 1 + extra;
    }
    o->len = n;
    return 1;
}

static int jsi_pick_scratch(unsigned used) {
    static const int order[] = {0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 5};
    for (size_t i = 0; i < sizeof order / sizeof *order; ++i)
        if (!(used & (1u << order[i]))) return order[i];
    return -1;
}

// Builds the replacement block for the BMI1 instruction at `insn` (placed at site_addr) into out/cap, to run at
// out_addr. Returns the block length, or 0 when the form is not handled. *len_out = length of the original insn.
size_t jsi_fast_build(uint8_t *out, size_t cap, uint64_t out_addr, const uint8_t *insn, size_t avail,
                      uint64_t site_addr, size_t *len_out) {
    JsiBmi d;
    if (!jsi_bmi_parse(insn, avail, &d)) return 0;
    JsiAsm A = {out, out + cap, 0}, *a = &A;
    int w = d.w, D = d.dst, S;
#define BIT(r) (1u << (r))
    if (D == 4) return 0;
    if (d.rm >= 0) {
        S = d.rm;
        if (S == 4 || (d.op < 2 && d.a == 4)) return 0;
    } else {
        if (d.op < 2 && (d.a == D || d.a == 4)) return 0;  // the load would destroy a source
        a_rex(a, w, D >> 3, d.vx, d.vb); a8(a, 0x8B);       // mov D,[mem] with the original addressing bytes
        a8(a, (d.mem[0] & 0xC7) | ((D & 7) << 3));
        for (size_t i = 1; i < d.memlen; ++i) a8(a, d.mem[i]);
        S = D;
    }
    if (d.op == 0) {                                         // ANDN: D = ~A & S
        int Aa = d.a;
        if (Aa == S) a_op_rr(a, 0, 0x31, D, D);
        else if (D == Aa) { a_grp(a, w, 0xF7, 2, D); a_op_rr(a, w, 0x21, D, S); }
        else if (D == S) { a_grp(a, 1, 0xF7, 2, Aa); a_op_rr(a, w, 0x21, D, Aa); a_grp(a, 1, 0xF7, 2, Aa); }
        else { a_op_rr(a, w, 0x89, D, Aa); a_grp(a, w, 0xF7, 2, D); a_op_rr(a, w, 0x21, D, S); }
    } else if (d.op == 1) {                                  // BEXTR: D = (S >> ctrl[7:0]) & mask(ctrl[15:8])
        int C = d.a, W = w ? 64 : 32;
        unsigned used = BIT(D) | BIT(S) | BIT(C) | BIT(1) | BIT(4);
        int T = jsi_pick_scratch(used), U = T < 0 ? -1 : jsi_pick_scratch(used | BIT(T));
        if (T < 0 || U < 0) return 0;
        a_rsp_adj(a, -136);                                  // step over the red zone
        if (D != 1) a_push(a, 1);
        a_push(a, T); a_push(a, U);
        a_op_rr(a, 1, 0x89, T, S);
        a_op_rr(a, 1, 0x89, U, C);
        a_movzx8(a, 1, U);                                   // ecx = start
        a_grp_i8(a, 0, 0x83, 7, 1, W);                       // cmp ecx,W
        uint8_t *jzero = a_j8(a, 0x73);                      // jae -> 0
        a_grp(a, w, 0xD3, 5, T);                             // shr T,cl
        a_grp_i8(a, 1, 0xC1, 5, U, 8);
        a_movzx8(a, 1, U);                                   // ecx = len
        a_grp_i8(a, 0, 0x83, 7, 1, W);
        uint8_t *jall = a_j8(a, 0x73);                       // len >= W: no mask
        a_mov_imm32(a, U, 1);
        a_grp(a, w, 0xD3, 4, U);                             // shl U,cl
        a_grp(a, w, 0xFF, 1, U);                             // dec U
        a_op_rr(a, w, 0x21, T, U);                           // and T,U   (flags: ZF, CF=OF=0)
        uint8_t *jd1 = a_j8(a, 0xEB);
        a_bind(a, jall);
        a_op_rr(a, w, 0x85, T, T);                           // test T,T
        uint8_t *jd2 = a_j8(a, 0xEB);
        a_bind(a, jzero);
        a_op_rr(a, 0, 0x31, T, T);                           // T = 0, ZF=1
        a_bind(a, jd1); a_bind(a, jd2);
        a_op_rr(a, w, 0x89, D, T);
        a_pop(a, U); a_pop(a, T); if (D != 1) a_pop(a, 1);
        a_rsp_adj(a, 136);
    } else {                                                 // BLSR / BLSMSK / BLSI: D = f(S)
        int T = jsi_pick_scratch(BIT(D) | BIT(S) | BIT(4));
        if (T < 0) return 0;
        a_rsp_adj(a, -136);
        a_push(a, T);
        if (d.op == 2) {                                     // BLSR: S & (S-1); CF = (S == 0)
            a_lea_dec(a, w, T, S);
            a_op_rr(a, w, 0x21, T, S);
            uint8_t *jok = a_j8(a, 0x75);                    // result != 0: flags are exact
            a_op_rr(a, w, 0x85, S, S);
            uint8_t *jpow = a_j8(a, 0x75);                   // S is a power of two: CF = 0
            a8(a, 0xF9);                                     // S == 0: stc
            uint8_t *jend = a_j8(a, 0xEB);
            a_bind(a, jpow);
            a_op_rr(a, 0, 0x31, T, T);                       // T = 0 with ZF=1, SF=0, CF=OF=0
            a_bind(a, jok); a_bind(a, jend);
        } else if (d.op == 3) {                              // BLSMSK: S ^ (S-1); CF = (S == 0)
            a_lea_dec(a, w, T, S);
            a_op_rr(a, w, 0x85, S, S);
            uint8_t *jnz = a_j8(a, 0x75);
            a_grp_i8(a, w, 0x83, 1, T, 0xFF);                // or T,-1  (ZF=0, SF=1, CF=OF=0)
            a8(a, 0xF9);                                     // stc
            uint8_t *jend = a_j8(a, 0xEB);
            a_bind(a, jnz);
            a_op_rr(a, w, 0x31, T, S);                       // xor T,S
            a_bind(a, jend);
        } else {                                             // BLSI: S & -S; CF = (S != 0)
            a_op_rr(a, w, 0x89, T, S);
            a_grp(a, w, 0xF7, 3, T);                         // neg T
            a_op_rr(a, w, 0x21, T, S);
            uint8_t *jz = a_j8(a, 0x74);
            a8(a, 0xF9);                                     // stc
            a_bind(a, jz);
        }
        a_op_rr(a, w, 0x89, D, T);
        a_pop(a, T);
        a_rsp_adj(a, 136);
    }
    // jmp site+len
    a8(a, 0xE9);
    int64_t rel = (int64_t)(site_addr + d.len) - (int64_t)(out_addr + (uint64_t)(a->p - out) + 4);
    if (rel > INT32_MAX || rel < INT32_MIN) return 0;
    a32(a, (uint32_t)(int32_t)rel);
#undef BIT
    if (a->err) return 0;
    if (len_out) *len_out = d.len;
    return (size_t)(a->p - out);
}

static const uint32_t k_hot_sites[] = {
    0x0222cb, 0x04c06b, 0x05082f, 0x05083d, 0x05084b, 0x050859, 0x05ac8c, 0x0607f3,
    0x0622ed, 0x06b70f, 0x07f1fb, 0x093a1c, 0x0d53de, 0x1f92ff, 0x1fa97d, 0x1fe727,
    0x203050, 0x20305e, 0x20306c, 0x20307a, 0x203642, 0x203650, 0x20365e, 0x244985,
    0x2453c4, 0x248854, 0x248e98, 0x273ce4, 0x321f69, 0x329114, 0x32afe0, 0x32b7a9,
    0x3324cf, 0x349e76, 0x34d6e4, 0x34d792, 0x34d941, 0x34f637, 0x34f9a8, 0x34f9b0,
    0x373882, 0x373d63, 0x37878d, 0x37882f, 0x378c46, 0x378d42, 0x3860a9, 0x3862c6,
    0x405a24, 0x406e68, 0x40796f, 0x407fc8, 0x422488, 0x428920, 0x456f54, 0x4570fd,
    0x45712d, 0x45715d, 0x45718d, 0x4571bd, 0x4573e3, 0x4573f9, 0x45740b, 0x45c21b,
    0x45c4ad, 0x45e1e5, 0x4723e5, 0x4727d5, 0x4727e8, 0x4727f2, 0x4727fc, 0x472f94,
    0x472f99, 0x472f9e, 0x472fa3, 0x472fad, 0x472fb2, 0x472fb7, 0x474a75, 0x475205,
    0x475265, 0x475292, 0x4752dc, 0x4752e6, 0x4752f6, 0x475300, 0x47530a, 0x47b14c,
    0x47b229, 0x47b76d, 0x47d656, 0x47e700, 0x47e70f, 0x4bf284, 0x4bf2db, 0x4c2837,
    0x4d9972, 0x4d99b8, 0x4e7a16, 0x4fc0e9, 0x51ba63, 0x52a5ab, 0x52bc5e, 0x52c011,
    0x52cb84, 0x52cd15, 0x52cd38, 0x52cdbc, 0x52cf14, 0x52cf32, 0x52cf50, 0x52ea78,
    0x85f988, 0x85f9db, 0x86912d, 0x86913c,
};

// Patches every listed site (image offsets) that still holds a handled BMI1 form. `image_bytes` bounds the offsets.
size_t jsi_fast_patch(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap,
                      const uint32_t *sites, size_t nsites) {
    size_t used = 0, patched = 0, rejected = 0;
    for (size_t i = 0; i < nsites; ++i) {
        if ((size_t)sites[i] + 15 > image_bytes) { ++rejected; continue; }
        uint8_t *site = image + sites[i];
        used = (used + 15) & ~(size_t)15;
        if (used >= jit_cap) { rt_logf("BMI1 fast path: code area full"); break; }
        size_t len = 0;
        size_t n = jsi_fast_build(jit + used, jit_cap - used, (uint64_t)(uintptr_t)(jit + used), site, 15,
                                  (uint64_t)(uintptr_t)site, &len);
        int64_t rel = (int64_t)(uintptr_t)(jit + used) - (int64_t)(uintptr_t)(site + 5);
        if (!n || len < 5 || rel > INT32_MAX || rel < INT32_MIN) {
            // One-time diagnostics: raw bytes of the first rejected sites, so the next
            // iteration can extend the builder to the forms the game actually executes.
            static int nrej_logged = 0;
            if (nrej_logged < 10) {
                char hex[46]; size_t hl = 0;
                for (size_t b = 0; b < 15 && hl + 3 < sizeof hex; ++b)
                    hl += (size_t)snprintf(hex + hl, sizeof hex - hl, "%s%02x", b ? " " : "", site[b]);
                rt_logf("BMI1 fast path: site %#x not handled (form %s)", sites[i], hex);
                ++nrej_logged;
            }
            ++rejected; continue;
        }
        site[0] = 0xE9;
        int32_t r32 = (int32_t)rel;
        memcpy(site + 1, &r32, 4);
        memset(site + 5, 0xCC, len - 5);
        used += n;
        ++patched;
    }
    rt_logf("BMI1 fast path: %u of %u sites rewritten to inline code (%u left to the fault handler), %u bytes of code",
            (unsigned)patched, (unsigned)nsites, (unsigned)rejected, (unsigned)used);
    return patched;
}

size_t jsi_fast_patch_hot(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap) {
    if (getenv("JSTARS_NO_BMI_FASTPATH")) return 0;         // A/B switch for diagnosis
    JsiCpuWords w = jsi_cpu_words();
    if (w.leaf7_ebx & (1u << 3)) return 0;                   // the CPU has BMI1: nothing to do
    return jsi_fast_patch(image, image_bytes, jit, jit_cap, k_hot_sites, sizeof k_hot_sites / sizeof *k_hot_sites);
}

// ---- LZCNT/TZCNT fast path: no fault ----------------------------------------------------------
// game-25 measured ~68k faults/s on Ivy Bridge, ~84% of them LZCNT (11.7M at 0x47b120 and
// 7.1M at 0x47da1b alone over one 336 s session). Each fault is a kernel transition plus the
// VEH/handler work, so inlining the hottest counters pays for itself immediately.
// Unlike BMI1 (VEX: always >= 5 bytes) LZCNT/TZCNT are F3 0F BC/BD, so only forms of 5+ bytes
// total (counting legacy prefixes before F3: the scanner walks back over them to the true start)
// can take the rel32 jump; shorter ones (plain register form = 4 bytes) and exotic prefixes
// keep going through the UD2 + fault path, which stays correct.
// Flag semantics (Intel SDM): CF = (src == 0); ZF = (result == 0); OF/SF/AF/PF undefined.
// Nonzero path ends in xor (LZCNT: 63/31/15-bsr, 15 for the 16-bit form) or test (TZCNT: bsf),
// both of which set ZF/CF exactly as specified; the zero path (mov W + or 0 + stc) sets ZF = 0, CF = 1.
// The 0x66 prefix selects the 16-bit form: every data op runs 16-bit so the upper half of the
// destination is preserved exactly like the CPU and the emulator's width-16 write_dst do.
// Memory forms are loaded into the destination first with the original addressing bytes (REX/segment/0x67
// prefixes are copied verbatim except F3; F0/F2 and RIP-relative are rejected).
// The block runs on the game's stack (reached by jmp, no call), so after the load
// it steps 128 bytes below rsp before touching the stack: the game's PS4 (SysV)
// leaf functions may keep live locals in the red zone, and the old block's bare
// pushfq wrote its 8 bytes at [rsp-8] in place (this file's BMI builder already
// steps over it with lea rsp,[rsp-136]; here 128 keeps the alignment).
// The load runs first on the original rsp, so rsp-relative addressing keeps
// working; rsp as a register source is untouched by the move, and rsp as a
// destination is rejected outright (it would move the stack pointer).
// "op r/m, r32/64" with a 0F escape: BSR (BD) / BSF (BC).
static void a_op_0frr(JsiAsm *a, int w, unsigned opc2, int dst, int src) {
    a_rex(a, w, dst >> 3, 0, src >> 3); a8(a, 0x0F); a8(a, opc2); a8(a, 0xC0 | ((dst & 7) << 3) | (src & 7));
}

typedef struct {
    int is_lz;                 // 1 = LZCNT (F3 0F BD), 0 = TZCNT (F3 0F BC)
    int w;                     // 1 = 64-bit, 0 = 32-bit (REX.W; wins over 0x66)
    int has66;                 // 0x66 prefix seen (16-bit form when w == 0)
    int dst;                   // destination register
    int rm;                    // source register, or -1 for a memory operand
    uint8_t addrpfx[6];        // copied address prefixes (REX/segment/0x67, never F3/0x66/F0/F2)
    size_t npfx;
    uint8_t mem[6];            // ModRM, SIB, displacement of the memory operand (verbatim)
    size_t memlen, len;
} JsiLz;

static int jsi_lzcnt_parse(const uint8_t *p, size_t avail, JsiLz *o) {
    memset(o, 0, sizeof *o);
    size_t i = 0;
    int W = 0, R = 0, B = 0;
    for (;;) { // legacy prefixes: segment overrides and 0x67 are kept (copied
        // into the mem-load mov); 0x66 selects the 16-bit form (recorded, the
        // builder re-emits it). F0/F2/extra-F3 reject (the fault path refuses
        // them too: jsi_emulate returns -1 for lock/seg).
        if (i >= avail) return 0;
        uint8_t c = p[i];
        if (c == 0x66) { o->has66 = 1; ++i; }
        else if (c == 0x2E || c == 0x36 || c == 0x3E || c == 0x26 || c == 0x64 || c == 0x65 || c == 0x67) {
            if (o->npfx + 1 >= sizeof o->addrpfx) return 0;
            o->addrpfx[o->npfx++] = c; ++i;
        } else break;
    }
    if (i >= avail) return 0;
    if (p[i] != 0xF3) return 0;
    ++i; // F3 consumed (never copied: the replacement mov must not carry it)
    if (i < avail && (p[i] & 0xF0) == 0x40) {
        uint8_t rex = p[i];
        W = (rex >> 3) & 1; R = (rex >> 2) & 1; B = rex & 1;
        if (o->npfx + 1 >= sizeof o->addrpfx) return 0;
        o->addrpfx[o->npfx++] = rex; ++i;
    }
    if (i + 2 >= avail || p[i] != 0x0F) return 0;
    if (p[i + 1] == 0xBD) o->is_lz = 1;
    else if (p[i + 1] == 0xBC) o->is_lz = 0;
    else return 0;
    i += 2;
    if (i >= avail) return 0;
    uint8_t modrm = p[i];
    int mod = modrm >> 6, reg = (modrm >> 3) & 7, rm = modrm & 7;
    o->w = W; o->dst = reg | (R << 3);
    if (mod == 3) { o->rm = rm | (B << 3); o->len = i + 1; }
    else {
        if (mod == 0 && rm == 5) return 0;                 // RIP-relative: disp needs rebasing, reject
        size_t extra = 0;
        if (rm == 4) {
            if (i + 1 >= avail) return 0;
            extra += 1;
            if (mod == 0 && (p[i + 1] & 7) == 5) extra += 4; // SIB without base: disp32
        }
        if (mod == 1) extra += 1; else if (mod == 2) extra += 4;
        if (i + 1 + extra > avail || 1 + extra > sizeof o->mem) return 0;
        o->rm = -1;
        memcpy(o->mem, p + i, 1 + extra);
        o->memlen = 1 + extra;
        o->len = i + 1 + extra;
    }
    return 1;
}

// Builds the replacement block for the LZCNT/TZCNT instruction at `insn` (game address
// site_addr) into out/cap, to run at out_addr. Returns the block length, 0 when the form is
// not handled. *len_out = length of the original instruction.
size_t jsi_fast_build_lzcnt(uint8_t *out, size_t cap, uint64_t out_addr, const uint8_t *insn, size_t avail,
                             uint64_t site_addr, size_t *len_out) {
    JsiLz d;
    if (!jsi_lzcnt_parse(insn, avail, &d)) return 0;
    // Cross-check against the reference decoder: the parse must cover exactly the instruction.
    char mn[16] = {0}; size_t declen = 0;
    if (!jsi_decode(insn, avail, mn, sizeof mn, &declen) || declen != d.len) return 0;
    if (!((d.is_lz && !strcmp(mn, "LZCNT")) || (!d.is_lz && !strcmp(mn, "TZCNT")))) return 0;
    if (d.len < 5) return 0; // shorter than the rel32 jump that replaces it (e.g. plain 32-bit register form)
    if (d.dst == 4) return 0; // rsp destination would move the stack pointer (mirrors the BMI builder)
    JsiAsm A = {out, out + cap, 0}, *a = &A;
    int w = d.w, D = d.dst;
    // 16-bit form (0x66 without REX.W; W wins on real hardware too): every data
    // op runs 16-bit so the upper half of D is preserved exactly like the CPU
    // and jsi_emulate's width-16 write_dst do. CF/ZF per SDM: CF = (src == 0);
    // ZF = (result == 0); the xor/test at each path end sets both exactly.
    int is16 = !d.w && d.has66;
    int S = d.rm >= 0 ? d.rm : D;
    if (d.rm < 0) { // mov D,[mem] with the original addressing (same pattern as the BMI builder)
        // addrpfx already holds the exact prefix bytes the mov needs (legacy prefixes + the
        // original REX: same W, same R for the same destination, same X/B for the addressing).
        if (is16) a8(a, 0x66);
        for (size_t k = 0; k < d.npfx; ++k) a8(a, d.addrpfx[k]);
        a8(a, 0x8B);
        a8(a, (d.mem[0] & 0xC7) | ((D & 7) << 3));
        for (size_t k = 1; k < d.memlen; ++k) a8(a, d.mem[k]);
    }
    // Step below the red zone BEFORE any stack use (see the section header).
    // Every path below (compute, canonicalization, optional spin) runs with
    // rsp-128 and restores it before the final jump; neither lea touches flags.
    a_rsp_adj(a, -128);                                  // lea rsp,[rsp-128]
    // Optional calibrated delay (JSTARS_LZCNT_SPIN=N iterations of dec/jnz on a
    // scratch register that is neither source nor destination): the same block
    // plus ~2-3 cycles per iteration, for the timing-vs-bug experiment. The
    // scratch is pushed/popped, so no live register is disturbed; the compute
    // below resets the flags the loop clobbers.
    long spin = 0;
    { const char *se = getenv("JSTARS_LZCNT_SPIN"); if (se && *se) { spin = strtol(se, NULL, 0); if (spin < 0) spin = 0; if (spin > 100000000L) spin = 100000000L; } }
    if (spin > 0) {
        static const int order[] = {1, 2, 0, 3, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
        int R = -1;
        for (size_t k = 0; k < sizeof order / sizeof *order; ++k)
            if (order[k] != S && order[k] != D) { R = order[k]; break; }
        if (R < 0) return 0;
        a_push(a, R);
        a_mov_imm32(a, R, (uint32_t)spin);
        uint8_t *ltop = a->p;
        a_grp(a, 0, 0xFF, 1, R);                          // dec R32
        uint8_t *jback = a_j8(a, 0x75);                   // jnz loop
        if (!jback) a->err = 1;
        else { long bd = (long)(ltop - (jback + 1)); if (bd < -128 || bd > 127) a->err = 1; else *jback = (uint8_t)bd; }
        a_pop(a, R);
    }
    if (is16) a8(a, 0x66);
    a_op_rr(a, w, 0x85, S, S);                                // test S,S
    uint8_t *jzero = a_j8(a, 0x74);                           // jz zero
    if (d.is_lz) {
        if (is16) a8(a, 0x66);
        a_op_0frr(a, w, 0xBD, D, S);                          // bsr D,S
        if (is16) a8(a, 0x66);
        a_grp_i8(a, w, 0x83, 6, D, is16 ? 15 : (w ? 63 : 31)); // xor D,15/63/31 (ZF/CF exact)
    } else {
        if (is16) a8(a, 0x66);
        a_op_0frr(a, w, 0xBC, D, S);                          // bsf D,S
        if (is16) a8(a, 0x66);
        a_op_rr(a, w, 0x85, D, D);                            // test D,D (ZF/CF exact)
    }
    uint8_t *jdone = a_j8(a, 0xEB);                           // jmp done
    a_bind(a, jzero);
    if (is16) a_mov_imm16(a, D, 16);                          // mov D,16 (upper half preserved)
    else a_mov_imm32(a, D, (uint32_t)(w ? 64 : 32));          // mov D,64/32
    if (is16) a8(a, 0x66);
    a_grp_i8(a, w, 0x83, 1, D, 0);                            // or D,0 (ZF = 0)
    a8(a, 0xF9);                                              // stc (CF = 1)
    a_bind(a, jdone);
    // Canonicalize the architecturally-undefined flags (SF/PF/AF/OF) to 0 so the
    // inline block and the fault-path emulator are indistinguishable: CF/ZF stay
    // exact, the rest is forced to a fixed value instead of leaking residue
    // (xor/test/or preserve the incoming AF; bsr/bsf leave most flags undefined).
    a8(a, 0x9C);                                                       // pushfq
    a8(a, 0x80); a8(a, 0x24); a8(a, 0x24); a8(a, 0x6B);                 // and byte [rsp],0x6B (clear PF/AF/SF)
    a8(a, 0x80); a8(a, 0x64); a8(a, 0x24); a8(a, 0x01); a8(a, 0xF7);     // and byte [rsp+1],0xF7 (clear OF)
    a8(a, 0x9D);                                                       // popfq
    a_rsp_adj(a, 128);                                   // lea rsp,[rsp+128]: restore the game rsp
    // jmp site+len
    a8(a, 0xE9);
    int64_t rel = (int64_t)(site_addr + d.len) - (int64_t)(out_addr + (uint64_t)(a->p - out) + 4);
    if (rel > INT32_MAX || rel < INT32_MIN) return 0;
    a32(a, (uint32_t)(int32_t)rel);
    if (a->err) return 0;
    if (len_out) *len_out = d.len;
    return (size_t)(a->p - out);
}

// ---- JSTARS_LZCNT_SKIP (diagnosis/bisect): image-relative offsets (as printed by
// JSTARS_LZCNT_TRACE) that keep the UD2 + fault path. Comma-separated "addr" or "lo-hi",
// hex with optional 0x, e.g. JSTARS_LZCNT_SKIP=0x47d5c0-0x47e400,0x87278a. Parsed once per
// jsi_fast_patch_lzcnt() call; the synthetic selftest calls _ex directly and is unaffected.
// NOTE: sites 0x47da1b, 0x47d819 and 0x47d81e are always skipped (defaults,
// appended after the env ranges): game-26 boot race + combat-entry race,
// see jsi_lzcnt_skip_init.
#define LZCNT_SKIP_MAX 16
static uint64_t lzskip_lo[LZCNT_SKIP_MAX], lzskip_hi[LZCNT_SKIP_MAX];
static int lzskip_n;
static void jsi_lzcnt_skip_init(void) {
    lzskip_n = 0;
    const char *e = getenv("JSTARS_LZCNT_SKIP");
    if (e) {
        while (*e && lzskip_n < LZCNT_SKIP_MAX) {
            while (*e == ' ' || *e == ',') ++e;
            if (!*e) break;
            char *end = NULL;
            uint64_t lo = strtoull(e, &end, 0);
            if (end == e) break;
            e = end;
            uint64_t hi = lo;
            if (*e == '-') { ++e; hi = strtoull(e, &end, 0); if (end == e) break; e = end; }
            lzskip_lo[lzskip_n] = lo; lzskip_hi[lzskip_n] = hi; ++lzskip_n;
        }
    }
    // game-26 boot race (default skip): site 0x47da1b (LZCNT rax,[r15+rdx+0x3f8],
    // the hottest LZCNT site) is bit-exact inline (1803-check execution
    // differential green on Ivy Bridge), but running it inline wins an init race
    // with the video thread: NULL rdi dereferenced at eboot.bin+0x622f2 ~1 s
    // after start, 3/3 with the fast path, 0/4 with this site on the fault
    // path (bisected 0x47d5c0-0x47e400 -> ... -> single site). Plus the 16-bit
    // site 0x47b120 (prefix backwalk, see the fast-path scanner), the other 39
    // sites stay inline. Kept on the fault path unconditionally: the race is in
    // the game's threading, not in our codegen, so no env combination re-arms it
    // by accident (use a debugger + JSTARS_LZCNT_SKIP/SDL builds to experiment).
    if (lzskip_n < LZCNT_SKIP_MAX) {
        lzskip_lo[lzskip_n] = 0x47da1b; lzskip_hi[lzskip_n] = 0x47da1b; ++lzskip_n;
    }
    // combat-entry race (default skips, PROBABILITY-REDUCING ONLY, not proven):
    // bisected 0x47d5c0-0x47dc00 -> 0x47d5c0-0x47d900 (3 sites) -> singles
    // 0x47d819/0x47d81e/0x47d8bc all crash alone, pairs: 819+81e booted clean once,
    // 819+8bc and 81e+8bc crash. Against a flaky ~3/4 crash rate a single clean run
    // proves nothing, so treat the pair as "reduces probability", NOT as the proven
    // culprit (reviewer warning: game-27 clean on this config may have been luck).
    // Until proven otherwise, these two stay on the fault path with 0x47da1b.
    // 0x47d8bc stays inline (same evidence grade: unproven either way); when the
    // fast path is opted in, 0x47b120 (16-bit, prefix backwalk) goes inline too,
    // so 39 of 61 sites stay inline.
    if (lzskip_n + 2 <= LZCNT_SKIP_MAX) {
        lzskip_lo[lzskip_n] = 0x47d819; lzskip_hi[lzskip_n] = 0x47d819; ++lzskip_n;
        lzskip_lo[lzskip_n] = 0x47d81e; lzskip_hi[lzskip_n] = 0x47d81e; ++lzskip_n;
    }
    if (lzskip_n) rt_logf("LZCNT fast path: JSTARS_LZCNT_SKIP keeps %d range(s) on the fault path", lzskip_n);
}
static int jsi_lzcnt_skipped(uint64_t off) {
    for (int k = 0; k < lzskip_n; ++k)
        if (off >= lzskip_lo[k] && off <= lzskip_hi[k]) return 1;
    return 0;
}

// Rewrites every LZCNT/TZCNT instruction in [image, image+image_bytes) that the builder
// handles into a jump to inline code in `jit`. Must run BEFORE jsi_patch_code() (it needs the
// original bytes; afterwards the sites hold UD2). Same CPU/build gating as the BMI fast path.
// live=1 is the deferred path (game threads running): each site is patched with
// its own page(s) RWX'd (executable pages only), tail-first/E9-last, then the
// page(s) restored + flushed, so a racing fetch only ever sees raw LZCNT (safe:
// generic fault emulation) or a complete jmp.
static size_t jsi_fast_scan_patch(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap,
                                 size_t used_in, int need_lz, int need_tz, size_t *used_out, int live) {
    size_t used = used_in, patched = 0, rejected = 0, scanned = 0, skipped = 0;
    size_t last_end = 0; // end offset of the last successful patch (backwalk guard below)
    int trace = getenv("JSTARS_LZCNT_TRACE") != 0; // per-site log: address + raw bytes + verdict
    for (size_t i = 0; i + 4 <= image_bytes; ++i) {
        if (image[i] != 0xF3) continue;
        size_t n = image_bytes - i < 15 ? image_bytes - i : 15;
        char mn[16] = {0}; size_t len = 0;
        if (!jsi_decode(image + i, n, mn, sizeof mn, &len)) continue;
        if (strcmp(mn, "LZCNT") && strcmp(mn, "TZCNT")) continue;
        if (!((!strcmp(mn, "LZCNT") && need_lz) || (!strcmp(mn, "TZCNT") && need_tz))) continue;
        ++scanned;
        if (jsi_lzcnt_skipped(i)) {
            ++skipped;
            if (trace) rt_logf("LZCNT site %#zx: skipped (JSTARS_LZCNT_SKIP)", i);
            continue;
        }
        // The true instruction may start a few bytes BEFORE this F3: a legacy
        // prefix (e.g. 0x66 = 16-bit form, as in game site 0x47b120) makes the
        // forward decode look like a short register form that the builder then
        // rejects for length. Walk back over prefix bytes (cap 4), but never
        // into a region already rewritten: its tail bytes are jmp rel32/CC
        // padding and would decode spuriously (in the honest case the true
        // start is always at/after last_end, so the guard only costs coverage
        // in adversarial adjacency, never correctness).
        size_t start = i;
        while (start > last_end && start > 0 && (i - start) < 4 && jsi_is_prefix_byte(image[start - 1]))
            --start;
        uint8_t *site = image + start;
        size_t navail = image_bytes - start < 15 ? image_bytes - start : 15;
        used = (used + 15) & ~(size_t)15;
        if (used >= jit_cap) { rt_logf("LZCNT fast path: code area full"); break; }
        size_t olen = 0;
        size_t nb = jsi_fast_build_lzcnt(jit + used, jit_cap - used, (uint64_t)(uintptr_t)(jit + used),
                                         site, navail, (uint64_t)(uintptr_t)site, &olen);
        int64_t rel = (int64_t)(uintptr_t)(jit + used) - (int64_t)(uintptr_t)(site + 5);
        int ok = nb && olen >= 5 && rel >= INT32_MIN && rel <= INT32_MAX;
        if (trace) {
            // Log BEFORE rewriting: site still holds the original bytes (build does not touch it).
            size_t hb = olen ? olen : (navail < 9 ? navail : 9);
            char hex[46]; size_t hl = 0;
            for (size_t b = 0; b < hb && hl + 3 < sizeof hex; ++b)
                hl += (size_t)snprintf(hex + hl, sizeof hex - hl, "%s%02x", b ? " " : "", site[b]);
            if (start == i)
                rt_logf("LZCNT site %#zx: %s (len %u) -> %s", i, hex,
                        (unsigned)(olen ? olen : n), ok ? "inline" : "fault handler");
            else
                rt_logf("LZCNT site %#zx (start %#zx): %s (len %u) -> %s", i, start, hex,
                        (unsigned)(olen ? olen : navail), ok ? "inline" : "fault handler");
        }
        if (!ok) { ++rejected; continue; }
#if !defined(_WIN32)
        (void)live; // deferred live-patching is Windows-only; plain write below
#else
        // Deferred live patch (game running): RWX only this site's own page(s),
        // and only if they are executable — a data-segment F3 match must never
        // be "restored" to RX. The JIT block for this site was already emitted
        // above; it is flushed visible before the final E9 byte lands.
        DWORD saved[2] = {0, 0};
        uintptr_t live_pages[2] = {0, 0};
        int live_np = 0, live_ok = 1;
        if (live) {
            SIZE_T pg = (SIZE_T)os_page_size();
            uintptr_t pa = (uintptr_t)site & ~(uintptr_t)(pg - 1);
            uintptr_t pb = (uintptr_t)(site + olen - 1) & ~(uintptr_t)(pg - 1);
            for (uintptr_t p = pa; ; p += pg) {
                MEMORY_BASIC_INFORMATION mi;
                if (!VirtualQuery((LPCVOID)p, &mi, sizeof mi) ||
                    !(mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
                                     PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) {
                    live_ok = 0;
                    break;
                }
                if (p == pa) { live_pages[0] = p; saved[0] = mi.Protect; live_np = 1; }
                else if (live_np == 1) { live_pages[1] = p; saved[1] = mi.Protect; live_np = 2; }
                else { live_ok = 0; break; } // >2 pages for <=15 B: refuse, don't guess
                if (p == pb) break;
            }
            for (int k = 0; k < live_np && live_ok; ++k) {
                DWORD op = 0;
                if (!VirtualProtect((LPVOID)live_pages[k], pg, PAGE_EXECUTE_READWRITE, &op))
                    live_ok = 0;
            }
            if (!live_ok) {
                for (int k = 0; k < live_np; ++k) {
                    DWORD op = 0;
                    VirtualProtect((LPVOID)live_pages[k], pg, saved[k], &op);
                }
                ++rejected;
                if (trace) rt_logf("LZCNT site %#zx: skipped (live page not executable)", i);
                continue;
            }
            // JIT block for this site was already emitted above (jsi_fast_build_lzcnt
            // into jit+used); flush it visible BEFORE any thread can jump to it.
            FlushInstructionCache(GetCurrentProcess(), NULL, 0);
        }
#endif
        // Tail-first, E9 last (was E9-first; single-threaded boot can't tell,
        // live racing fetches can: before the E9 byte lands they still see raw
        // LZCNT/UD2 and fault safely into the emulator).
        int32_t r32 = (int32_t)rel;
        memcpy(site + 1, &r32, 4);
        memset(site + 5, 0xCC, olen - 5);
        site[0] = 0xE9;
#ifdef _WIN32
        if (live) {
            SIZE_T pg = (SIZE_T)os_page_size();
            for (int k = 0; k < live_np; ++k) {
                DWORD op = 0;
                VirtualProtect((LPVOID)live_pages[k], pg, saved[k], &op);
            }
            FlushInstructionCache(GetCurrentProcess(), NULL, 0); // jmp now visible; block already was
        }
#endif
        used += nb;
        ++patched;
        i = start + olen - 1;
        last_end = start + olen;
    }
    rt_logf("LZCNT fast path: %u of %u sites rewritten to inline code (%u left to the fault handler, %u skipped), %u bytes of code",
            (unsigned)patched, (unsigned)scanned, (unsigned)rejected, (unsigned)skipped, (unsigned)(used - used_in));
    if (used_out) *used_out = used;
    return patched;
}

// Same scan as _ex, but appends to an already-used JIT area (the deferred
// arming path writes into the upper half of the JIT buffer, so boot-time
// blocks are never clobbered). Returns sites patched; *used_out = new mark.
size_t jsi_fast_patch_lzcnt_append(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap,
                                   size_t used_in, int need_lz, int need_tz, size_t *used_out, int live) {
    return jsi_fast_scan_patch(image, image_bytes, jit, jit_cap, used_in, need_lz, need_tz, used_out, live);
}

size_t jsi_fast_patch_lzcnt_ex(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap,
                               int need_lz, int need_tz) {
    size_t used = 0;
    size_t n = jsi_fast_scan_patch(image, image_bytes, jit, jit_cap, 0, need_lz, need_tz, &used, 0);
    (void)used;
    return n;
}

size_t jsi_fast_patch_lzcnt(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap) {
    if (getenv("JSTARS_NO_LZCNT_PATCH")) return 0;            // same A/B switch as the UD2 rewrite
    jsi_lzcnt_skip_init();
    if (getenv("JSTARS_NO_LZCNT_FASTPATH")) {                 // legacy A/B switch (game-26 boot crash):
        rt_logf("LZCNT fast path: disabled by JSTARS_NO_LZCNT_FASTPATH (UD2 + fault path, as in rev 28h)");
        return 0;                                             // UD2 rewrite still runs: exact rev-28h behavior
    }
    JsiCpuWords w = jsi_cpu_words();
    int need_lz = !(w.ext1_ecx & (1u << 5));
    int need_tz = !(w.leaf7_ebx & (1u << 3));
    if (jsi_fast_defer_armed()) {
        // Deferred activation, automatic since v15.3 (A/B 291: +19% fps in
        // the CPU-bound 3D map, 42% fewer faults, 0 crashes): RECORD the
        // normal fast selection now (bytes still raw) without patching
        // anything. The UD2 rewrite below still runs for every site, so boot
        // stays parked; the trigger later rebuilds each recorded site into
        // JIT+0x8000 and live-patches it. Opt out with JSTARS_FAST_DEFER=0
        // (falls through to parked/immediate below). See jsi_fast_defer_init().
        size_t nrec = 0;
        if (need_lz || need_tz)
            nrec = jsi_fast_record_sites(image, image_bytes, jit, jit_cap, need_lz, need_tz);
        rt_logf("LZCNT fast path: deferred activation armed (%u site(s) recorded; automatic since v15.3, JSTARS_FAST_DEFER=0 disables; trigger patches the recorded list)",
                (unsigned)nrec);
        return 0;
    }
    // Parked when the automatic deferred arming is explicitly disabled and no
    // immediate experiment is requested (JSTARS_LZCNT_FASTPATH=1 together with
    // JSTARS_FAST_DEFER=0 restores the old boot-time fast path for experiments;
    // UD2 + fault path otherwise, as in rev 28h).
    if (!getenv("JSTARS_LZCNT_FASTPATH")) {
        rt_logf("LZCNT fast path: parked (automatic deferred arming disabled by JSTARS_FAST_DEFER=0; UD2 + fault path as in rev 28h)");
        return 0;
    }
    if (!need_lz && !need_tz) return 0;                        // CPU has both: nothing to do
    return jsi_fast_patch_lzcnt_ex(image, image_bytes, jit, jit_cap, need_lz, need_tz);
}

// ---- Deferred activation (reviewer v15.2: record at boot, patch at trigger;
// automatic by default since v15.3: A/B 291 proved +19% fps / 0 crashes) ----
// Boot is bit-identical to parked: jsi_fast_patch_lzcnt RECORDS the normal
// fast selection while the bytes are still raw (it runs before the UD2
// rewrite), then the UD2 rewrite covers every site. After
// JSTARS_FAST_DEFER_MS ms or the first compute dispatch
// (JSTARS_FAST_AFTER_COMPUTE=1), whichever fires first, the deferred thread
// rebuilds each RECORDED site into the UPPER half of the JIT buffer (boot-time
// blocks are never touched) and live-patches it. No re-scan: the recorded
// bytes are authoritative (v15.0 re-scanned UD2'd bytes and found 0 sites;
// v15.1 left the boot raw and hung it 3/3, so raw boot stays guilty until the
// v15.2 boot proves the thread innocent).
// Write order per site is tail-first, E9-byte last: any racing fetch sees
// either UD2 (safe: emulator) or a complete jmp rel32 (safe: JIT).
// A thread that already faulted just emulates (correct, only slower).
#ifdef _WIN32
void rt_gpu_stats(uint64_t out[5]); // jstars_rt.h (local prototype: avoid include churn here)
static uint8_t *g_defer_image; static size_t g_defer_bytes;
static uint8_t *g_defer_jit; static size_t g_defer_jitcap;
static DWORD g_defer_ms; static int g_defer_compute;
#define DEFER_JIT_BASE 32768u // boot-time blocks live below this (observed < 11 KiB); deferred above
static int jsi_fast_defer_armed(void) {
    // Automatic since v15.3 (A/B 291 proved +19% fps / 0 crashes): armed
    // unless explicitly disabled. JSTARS_FAST_DEFER_MS /
    // JSTARS_FAST_AFTER_COMPUTE still tune the trigger (defaults 150000 ms /
    // on); JSTARS_FAST_DEFER=0 restores parked (with JSTARS_LZCNT_FASTPATH=1
    // selecting the old immediate boot-time fast path for experiments).
    const char *off = getenv("JSTARS_FAST_DEFER");
    if (off && (!strcmp(off, "0") || !strcmp(off, "off") || !strcmp(off, "no")))
        return 0;
    return 1;
}
static DWORD WINAPI fast_defer_main(LPVOID p) {
    (void)p;
    DWORD t0 = GetTickCount();
    for (;;) {
        Sleep(250);
        char why[48] = {0};
        if (g_defer_ms && GetTickCount() - t0 >= g_defer_ms) snprintf(why, sizeof why, "timer %lu ms", (unsigned long)g_defer_ms);
        if (!why[0] && g_defer_compute) {
            uint64_t st[5] = {0, 0, 0, 0, 0}; rt_gpu_stats(st);
            if (st[1] > 0) snprintf(why, sizeof why, "first compute dispatch");
        }
        if (!why[0]) continue;
        rt_logf("fast-defer: trigger (%s); arming deferred LZCNT sites into JIT+0x%x...", why, DEFER_JIT_BASE);
        jsi_lzcnt_skip_init(); // defaults + JSTARS_LZCNT_SKIP (deferred runs must not carry C4-style SKIP)
        JsiCpuWords w = jsi_cpu_words();
        int need_lz = !(w.ext1_ecx & (1u << 5));
        int need_tz = !(w.leaf7_ebx & (1u << 3));
        size_t cap2 = (g_defer_jitcap > DEFER_JIT_BASE) ? g_defer_jitcap - DEFER_JIT_BASE : 0;
        size_t used_out = 0, patched = 0;
        if (g_defer_image && cap2 > 4096 && (need_lz || need_tz)) {
            size_t page = os_page_size();
            // JIT window only. The image pages are handled per-site inside the
            // append (RWX only executable site pages, restored afterwards):
            // v15.0 RWX'd the WHOLE image and restored it to RX, stripping W
            // from data segments — the game itself crashed on its next data
            // write (game-ab-deferred.log: CRI thread MOV [R15+0xE4] fault).
            uintptr_t j0 = (uintptr_t)(g_defer_jit + DEFER_JIT_BASE) & ~(page - 1);
            uintptr_t j1 = ((uintptr_t)(g_defer_jit + DEFER_JIT_BASE) + cap2 + page - 1) & ~(page - 1);
            // X stays on while widening to RWX: racing fetches keep executing.
            if (os_protect((void*)j0, j1 - j0, OS_PROT_R | OS_PROT_W | OS_PROT_X) == 0) {
                patched = jsi_fast_patch_recorded(g_defer_image, g_defer_bytes,
                                                  g_defer_jit + DEFER_JIT_BASE, cap2,
                                                  0, need_lz, need_tz, &used_out, 1);
                os_protect((void*)j0, j1 - j0, OS_PROT_R | OS_PROT_X);
                FlushInstructionCache(GetCurrentProcess(), NULL, 0);
            } else rt_logf("fast-defer: protection change failed, sites stay on the fault path");
        }
        rt_logf("fast-defer: done (%u site(s) armed, %u bytes at JIT+0x%x)", (unsigned)patched, (unsigned)used_out, DEFER_JIT_BASE);
        return 0;
    }
}
void jsi_fast_defer_init(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap) {
    if (!jsi_fast_defer_armed()) return;
    const char* ms = getenv("JSTARS_FAST_DEFER_MS");
    g_defer_ms = (ms && *ms) ? (DWORD)strtoul(ms, NULL, 0) : 150000; // default: backstop only
    const char* cp = getenv("JSTARS_FAST_AFTER_COMPUTE");
    g_defer_compute = (cp && *cp) ? (strcmp(cp, "0") != 0) : 1;      // default: on
    g_defer_image = image; g_defer_bytes = image_bytes; g_defer_jit = jit; g_defer_jitcap = jit_cap;
    rt_logf("fast-defer: armed (timer %lu ms%s, after-compute %s%s; boot stays parked)",
            (unsigned long)g_defer_ms, (ms && *ms) ? "" : " [default]",
            g_defer_compute ? "on" : "off", (cp && *cp) ? "" : " [default]");
    HANDLE h = CreateThread(NULL, 1 << 20, fast_defer_main, NULL, 0, NULL);
    if (h) CloseHandle(h);
}
#else
static int jsi_fast_defer_armed(void) { return 0; }
void jsi_fast_defer_init(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap) {
    (void)image; (void)image_bytes; (void)jit; (void)jit_cap;
    if (getenv("JSTARS_FAST_DEFER_MS") || getenv("JSTARS_FAST_AFTER_COMPUTE"))
        rt_logf("fast-defer: Windows-only, ignored on Linux");
}
#endif

#ifndef DEFER_JIT_BASE
#define DEFER_JIT_BASE 32768u // keep in sync with the Windows defer section above
#endif
// ---- Deferred activation v15.2: record at boot, patch at trigger ----
// The recorded selection: image offset + original length + original bytes
// (copied while raw). The trigger rebuilds each site from these bytes, so it
// never depends on what the UD2 rewrite left behind.
typedef struct { uint32_t start; uint8_t olen; uint8_t navail; uint8_t orig[15]; } JsiDeferSite;
static JsiDeferSite g_defer_sites[JSI_MAX_SITES];
static size_t g_defer_ns;
// Commits one fast site: writes E9 rel32 (+CC pad) over [site, site+olen).
// live=1 (Windows-only, game running): RWX only the site's own page(s) and
// only if every touched page is already executable (a data-segment match must
// never be "restored" to RX), tail-first/E9-last so a racing fetch only ever
// sees the previous bytes (UD2: faults safely into the emulator) or a complete
// jmp, then restore + flush. Returns 1 on success, 0 when the site must stay
// on the fault path. Same rules as the boot scan's live branch; the boot scan
// itself is intentionally untouched (parked must keep working).
static int jsi_commit_site(uint8_t *site, size_t olen, int32_t r32, int live) {
#if !defined(_WIN32)
    (void)live; // deferred live-patching is Windows-only; plain write below
#else
    DWORD saved[2] = {0, 0};
    uintptr_t live_pages[2] = {0, 0};
    int live_np = 0, live_ok = 1;
    if (live) {
        SIZE_T pg = (SIZE_T)os_page_size();
        uintptr_t pa = (uintptr_t)site & ~(uintptr_t)(pg - 1);
        uintptr_t pb = (uintptr_t)(site + olen - 1) & ~(uintptr_t)(pg - 1);
        for (uintptr_t p = pa; ; p += pg) {
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery((LPCVOID)p, &mi, sizeof mi) ||
                !(mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
                                 PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) {
                live_ok = 0;
                break;
            }
            if (p == pa) { live_pages[0] = p; saved[0] = mi.Protect; live_np = 1; }
            else if (live_np == 1) { live_pages[1] = p; saved[1] = mi.Protect; live_np = 2; }
            else { live_ok = 0; break; } // >2 pages for <=15 B: refuse, don't guess
            if (p == pb) break;
        }
        for (int k = 0; k < live_np && live_ok; ++k) {
            DWORD op = 0;
            if (!VirtualProtect((LPVOID)live_pages[k], pg, PAGE_EXECUTE_READWRITE, &op))
                live_ok = 0;
        }
        if (!live_ok) {
            for (int k = 0; k < live_np; ++k) {
                DWORD op = 0;
                VirtualProtect((LPVOID)live_pages[k], pg, saved[k], &op);
            }
            return 0;
        }
        // The JIT block for this site was already emitted by the caller;
        // flush it visible BEFORE the E9 byte lands.
        FlushInstructionCache(GetCurrentProcess(), NULL, 0);
    }
#endif
    memcpy(site + 1, &r32, 4);
    memset(site + 5, 0xCC, olen - 5);
    site[0] = 0xE9;
#ifdef _WIN32
    if (live) {
        SIZE_T pg = (SIZE_T)os_page_size();
        for (int k = 0; k < live_np; ++k) {
            DWORD op = 0;
            VirtualProtect((LPVOID)live_pages[k], pg, saved[k], &op);
        }
        FlushInstructionCache(GetCurrentProcess(), NULL, 0); // jmp now visible; block already was
    }
#endif
    return 1;
}
// Boot-time scan in record-only mode: same decode/class/skip/backwalk/build
// gates as jsi_fast_scan_patch (last_end is simulated so the selection matches
// the boot scan exactly), but writes NOTHING: it saves {start, olen, bytes}
// for the trigger. `jit`/`jit_cap` are the FULL buffer; future block addresses
// are computed against JIT+DEFER_JIT_BASE exactly as the trigger will use them.
static size_t jsi_fast_record_sites(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap,
                                    int need_lz, int need_tz) {
    g_defer_ns = 0;
    size_t cap2 = (jit_cap > DEFER_JIT_BASE) ? jit_cap - DEFER_JIT_BASE : 0;
    uint8_t *jit2 = jit + DEFER_JIT_BASE;
    size_t used2 = 0, recorded = 0, rejected = 0, scanned = 0, skipped = 0;
    size_t last_end = 0;
    int trace = getenv("JSTARS_LZCNT_TRACE") != 0;
    uint8_t scratch[2048];
    if (cap2 <= 4096) {
        rt_logf("LZCNT fast path: deferred record: no JIT room, nothing recorded");
        return 0;
    }
    for (size_t i = 0; i + 4 <= image_bytes; ++i) {
        if (image[i] != 0xF3) continue;
        size_t n = image_bytes - i < 15 ? image_bytes - i : 15;
        char mn[16] = {0}; size_t len = 0;
        if (!jsi_decode(image + i, n, mn, sizeof mn, &len)) continue;
        if (strcmp(mn, "LZCNT") && strcmp(mn, "TZCNT")) continue;
        if (!((!strcmp(mn, "LZCNT") && need_lz) || (!strcmp(mn, "TZCNT") && need_tz))) continue;
        ++scanned;
        if (jsi_lzcnt_skipped(i)) {
            ++skipped;
            if (trace) rt_logf("LZCNT site %#zx: skipped (JSTARS_LZCNT_SKIP)", i);
            continue;
        }
        size_t start = i;
        while (start > last_end && start > 0 && (i - start) < 4 && jsi_is_prefix_byte(image[start - 1]))
            --start;
        uint8_t *site = image + start;
        size_t navail = image_bytes - start < 15 ? image_bytes - start : 15;
        size_t a = (used2 + 15) & ~(size_t)15;
        if (a >= cap2) { rt_logf("LZCNT fast path: deferred record: code area full"); break; }
        size_t olen = 0;
        size_t nb = jsi_fast_build_lzcnt(scratch, sizeof scratch, (uint64_t)(uintptr_t)(jit2 + a),
                                         site, navail, (uint64_t)(uintptr_t)site, &olen);
        int64_t rel = (int64_t)(uintptr_t)(jit2 + a) - (int64_t)(uintptr_t)(site + 5);
        int ok = nb && olen >= 5 && rel >= INT32_MIN && rel <= INT32_MAX;
        if (trace) {
            size_t hb = olen ? olen : (navail < 9 ? navail : 9);
            char hex[46]; size_t hl = 0;
            for (size_t b = 0; b < hb && hl + 3 < sizeof hex; ++b)
                hl += (size_t)snprintf(hex + hl, sizeof hex - hl, "%s%02x", b ? " " : "", site[b]);
            if (start == i)
                rt_logf("LZCNT site %#zx: %s (len %u) -> %s (deferred record)", i, hex,
                        (unsigned)(olen ? olen : n), ok ? "recorded" : "fault handler");
            else
                rt_logf("LZCNT site %#zx (start %#zx): %s (len %u) -> %s (deferred record)", i, start, hex,
                        (unsigned)(olen ? olen : navail), ok ? "recorded" : "fault handler");
        }
        if (!ok) { ++rejected; continue; }
        if (g_defer_ns >= JSI_MAX_SITES || olen > 15 || navail > 15) { ++rejected; continue; }
        JsiDeferSite *d = &g_defer_sites[g_defer_ns++];
        d->start = (uint32_t)start; d->olen = (uint8_t)olen; d->navail = (uint8_t)navail;
        memcpy(d->orig, site, navail);
        if (navail < 15) memset(d->orig + navail, 0, 15 - navail);
        ++recorded;
        used2 = a + nb;
        last_end = start + olen;
    }
    rt_logf("LZCNT fast path: recorded %u of %u site(s) for deferred arming (%u stay on the fault handler, %u skipped); boot stays parked",
            (unsigned)recorded, (unsigned)scanned, (unsigned)rejected, (unsigned)skipped);
    return recorded;
}
// Trigger path: rebuilds each RECORDED site into jit (the JIT+0x8000 window,
// used_in-relative exactly like the append variant) and live-patches it.
// need_lz/need_tz are rechecked by the caller; the saved selection was already
// filtered at boot. Any site that no longer rebuilds identically is refused
// (stays on UD2/fault) rather than patched half-right.
static size_t jsi_fast_patch_recorded(uint8_t *image, size_t image_bytes, uint8_t *jit, size_t jit_cap,
                                      size_t used_in, int need_lz, int need_tz, size_t *used_out, int live) {
    (void)need_lz; (void)need_tz;
    size_t used = used_in, patched = 0, refused = 0;
    int trace = getenv("JSTARS_LZCNT_TRACE") != 0;
    for (size_t k = 0; k < g_defer_ns; ++k) {
        size_t start = g_defer_sites[k].start, olen = g_defer_sites[k].olen;
        if (start + olen > image_bytes || olen < 5 || olen > 15) { ++refused; continue; }
        uint8_t *site = image + start;
        size_t a = (used + 15) & ~(size_t)15;
        if (a >= jit_cap) { rt_logf("LZCNT fast path: deferred code area full"); break; }
        size_t ob = 0;
        size_t nb = jsi_fast_build_lzcnt(jit + a, jit_cap - a, (uint64_t)(uintptr_t)(jit + a),
                                         g_defer_sites[k].orig, g_defer_sites[k].navail,
                                         (uint64_t)(uintptr_t)site, &ob);
        int64_t rel = (int64_t)(uintptr_t)(jit + a) - (int64_t)(uintptr_t)(site + 5);
        int ok = nb && ob == olen && rel >= INT32_MIN && rel <= INT32_MAX;
        if (!ok) {
            ++refused;
            if (trace) rt_logf("LZCNT site %#zx (deferred): rebuild mismatch, stays on the fault handler", start);
            continue;
        }
        if (!jsi_commit_site(site, olen, (int32_t)rel, live)) {
            ++refused;
            if (trace) rt_logf("LZCNT site %#zx: skipped (live page not executable)", start);
            continue;
        }
        used = a + nb;
        ++patched;
    }
    if (used_out) *used_out = used;
    (void)refused;
    return patched;
}

// Thread-local fault RIP for RIP-relative resolution inside jsi_emulate.
uintptr_t jsi_fault_rip_tls = 0;

int jsi_handle_fault(const struct OsFault *f) {
    if (!f || !f->native) return 0;
#ifdef _WIN32
    if (f->signal != 0xC000001D /* EXCEPTION_ILLEGAL_INSTRUCTION */) return 0;
#else
    if (f->signal != 4 /* SIGILL */) return 0;
#endif
    uint8_t bytes[15];
    size_t got;
    const JsiSite *site = jsi_find_site(f->rip);
    uint8_t pre[3] = {0, 0, 0};
    size_t npre = 0;
    if (!site) {
        // The instruction may start with legacy prefix bytes (66, 67, segment, ...) that precede the patched F3:
        // the CPU then reports the fault at the first prefix byte. Only prefix bytes may lie in between.
        uint8_t look[4];
        size_t g = os_safe_read(look, (const void *)f->rip, sizeof look);
        for (size_t k = 1; k <= 3 && k < g; ++k) {
            if (!jsi_is_prefix_byte(look[k - 1])) break;
            const JsiSite *s = jsi_find_site(f->rip + k);
            if (s) { site = s; npre = k; memcpy(pre, look, k); break; }
        }
    }
    if (site) {
        // The code now holds UD2; emulate what was there before (prefix bytes + saved original bytes).
        memcpy(bytes, pre, npre);
        memcpy(bytes + npre, site->orig, sizeof bytes - npre);
        got = sizeof bytes;
    } else {
        got = os_safe_read(bytes, (const void *)f->rip, sizeof bytes);
        if (got < 4) return 0;
    }
    JsiRegs r;
    r.rflags = f->rflags;
    for (int i = 0; i < 16; ++i) r.gpr[i] = f->gpr[i];
    jsi_fault_rip_tls = f->rip;
    size_t len = 0;
    char mn[16] = {0};
    int rc = jsi_emulate(bytes, got, &r, &len, mn, sizeof mn);
    jsi_fault_rip_tls = 0;
    if (rc != 1 || len == 0 || len > 15) return 0;
    static unsigned long hits = 0;
    // Throttled log: first 8 sites, then every 1024th, so a hot strlen loop does not spam.
    if (hits < 8 || (hits & 1023) == 0) {
        rt_logf("ISA emulate: %s at %p (+%u) (%lu emulated so far)",
                mn[0] ? mn : "?", (void *)f->rip, (unsigned)len, hits + 1);
    }
    ++hits;
#ifdef _WIN32
    {
        EXCEPTION_POINTERS *e = (EXCEPTION_POINTERS *)f->native;
        CONTEXT *x = e->ContextRecord;
        x->Rax = r.gpr[0]; x->Rcx = r.gpr[1]; x->Rdx = r.gpr[2]; x->Rbx = r.gpr[3];
        x->Rsp = r.gpr[4]; x->Rbp = r.gpr[5]; x->Rsi = r.gpr[6]; x->Rdi = r.gpr[7];
        x->R8 = r.gpr[8]; x->R9 = r.gpr[9]; x->R10 = r.gpr[10]; x->R11 = r.gpr[11];
        x->R12 = r.gpr[12]; x->R13 = r.gpr[13]; x->R14 = r.gpr[14]; x->R15 = r.gpr[15];
        x->EFlags = (DWORD)((x->EFlags & 0xFFFFF000u) | (r.rflags & 0xFFFu) | 2u);
        x->Rip = (DWORD64)(f->rip + len);
    }
#else
    {
        ucontext_t *uc = (ucontext_t *)f->native;
        static const int idx[16] = {REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP,
                                    REG_RSI, REG_RDI, REG_R8, REG_R9, REG_R10, REG_R11,
                                    REG_R12, REG_R13, REG_R14, REG_R15};
        for (int i = 0; i < 16; ++i) uc->uc_mcontext.gregs[idx[i]] = (long long)r.gpr[i];
        long long efl = uc->uc_mcontext.gregs[REG_EFL];
        efl = (efl & ~0xFFFll) | (long long)(r.rflags & 0xFFFu) | 2ll;
        uc->uc_mcontext.gregs[REG_EFL] = efl;
        uc->uc_mcontext.gregs[REG_RIP] = (long long)(f->rip + len);
    }
#endif
    return 1;
}
