// Host test for bridge/hook.c: hook real IL2CPP prologues copied from the PRX into
// memory, then check every RIP-relative operand / rel32 branch in the trampoline still
// resolves to the same absolute address, and that calling through works.
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <HDE64.h>
#include "orbis/libkernel.h"
#include "bridge/hook.h"

int32_t sceKernelMmap(void *a, size_t l, int32_t p, int32_t f, int32_t fd, off_t o, void **res) {
    void *r = mmap(a, l, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (r == MAP_FAILED) return -1; *res = r; return 0; }
int32_t sceKernelMprotect(const void *a, size_t l, int p) { return mprotect((void *)a, l, PROT_READ | PROT_WRITE | PROT_EXEC); }
int32_t sceKernelMunmap(void *a, size_t l) { return munmap(a, l); }
int32_t sceKernelUsleep(uint32_t us) { return usleep(us); }

static int64_t operand_target(const uint8_t *ip, int *kind) {
    hde64s hs; unsigned len = hde64_disasm(ip, &hs); *kind = 0;
    int imm = (hs.flags & F_IMM64) ? 8 : (hs.flags & F_IMM32) ? 4 : (hs.flags & F_IMM16) ? 2 : (hs.flags & F_IMM8) ? 1 : 0;
    if ((hs.flags & F_MODRM) && hs.modrm_mod == 0 && hs.modrm_rm == 5) {
        int32_t d; memcpy(&d, ip + len - imm - 4, 4); *kind = 1; return (int64_t)(uintptr_t)ip + len + d; }
    if ((hs.flags & F_RELATIVE) && (hs.flags & F_IMM32)) {
        int32_t d; memcpy(&d, ip + len - 4, 4); *kind = 2; return (int64_t)(uintptr_t)ip + len + d; }
    return 0;
}

static int check(const char *name, const uint8_t *bytes, size_t n) {
    // Place the "game code" at a fixed-ish address, like the PRX at 0x80xxxxxx.
    uint8_t *code = mmap((void *)0x80600000, 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(code, 0xCC, 0x10000);
    uint8_t *fn = code + 0x1000;
    memcpy(fn, bytes, n);
    uint8_t orig_copy[64]; memcpy(orig_copy, fn, n);

    static uint8_t replacement_stub[] = {0xC3};
    void *tramp = NULL;
    if (!hook_install(name, (uintptr_t)fn, replacement_stub, &tramp)) { printf("FAIL %s: install\n", name); return 1; }

    // Walk the original and the trampoline side by side: every branch / RIP-relative operand
    // must resolve to the same absolute address (short branches get widened, so offsets differ).
    int fails = 0; size_t off = 0, toff = 0;
    while (off < 14) {
        hde64s hs, ht;
        unsigned len = hde64_disasm(orig_copy + off, &hs);
        unsigned tlen = hde64_disasm((uint8_t *)tramp + toff, &ht);
        int k1, k2;
        int64_t t_orig = operand_target(orig_copy + off, &k1);
        if (!k1 && (hs.flags & F_RELATIVE) && (hs.flags & F_IMM8)) {
            k1 = 2; t_orig = (int64_t)(uintptr_t)(orig_copy + off) + len + (int8_t)orig_copy[off + len - 1];
        }
        if (k1) t_orig = t_orig - (int64_t)(uintptr_t)(orig_copy + off) + (int64_t)(uintptr_t)(fn + off);
        int64_t t_tramp = operand_target((uint8_t *)tramp + toff, &k2);
        if (k1 != k2 || t_orig != t_tramp) { printf("FAIL %s +%zu: kind %d/%d target %lx vs %lx\n", name, off, k1, k2, (long)t_orig, (long)t_tramp); fails++; }
        else if (k1) printf("  ok %s +%zu: %s -> %lx\n", name, off, k1 == 1 ? "rip-rel" : "branch", (long)t_tramp);
        off += len; toff += tlen;
    }
    // jump back
    { uint8_t *jb = (uint8_t *)tramp + toff; uint64_t dest; memcpy(&dest, jb + 6, 8);
      if (jb[0] != 0xFF || jb[1] != 0x25 || dest != (uint64_t)(uintptr_t)(fn + off)) { printf("FAIL %s: jump back\n", name); fails++; } }
    uint64_t dest;
    // patched target jumps to replacement
    memcpy(&dest, fn + 6, 8);
    if (fn[0] != 0xFF || fn[1] != 0x25 || dest != (uint64_t)(uintptr_t)replacement_stub) { printf("FAIL %s: target patch\n", name); fails++; }
    munmap(code, 0x10000);
    printf("%s %s (prologue %zu bytes)\n", fails ? "FAIL" : "PASS", name, off);
    return fails;
}

static int read_prx(const char *path, long addr, uint8_t *out, size_t n) {
    FILE *f = fopen(path, "rb"); if (!f) return -1;
    fseek(f, addr + 0x4000, SEEK_SET); size_t r = fread(out, 1, n, f); fclose(f); return r == n ? 0 : -1;
}


// Two plugins hooking the same function: chaining (second hook over the first) and racing
// (both at once from different threads). The function returns 7; hook A adds 10, hook B adds 100.
typedef int (*int_fn)(void);
static int_fn orig_a, orig_b;
static int hook_a(void) { return orig_a() + 10; }
static int hook_b(void) { return orig_b() + 100; }

static uint8_t *make_fn(void) {
    static uint8_t *code;
    if (!code) code = mmap((void *)0x80700000, 0x8000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(code, 0xCC, 0x1000);
    uint8_t *fn = code + 0x100;
    memset(fn, 0x90, 16);                                   // 16 x nop
    static const uint8_t tail[] = {0xB8, 0x07, 0, 0, 0, 0xC3}; // mov eax, 7; ret
    memcpy(fn + 16, tail, sizeof tail);
    return fn;
}

static int check_chain(void) {
    uint8_t *fn = make_fn();
    if (!hook_install("chain A", (uintptr_t)fn, (void *)hook_a, (void **)&orig_a)) { printf("FAIL chain: A\n"); return 1; }
    if (!hook_install("chain B", (uintptr_t)fn, (void *)hook_b, (void **)&orig_b)) { printf("FAIL chain: B\n"); return 1; }
    int r = ((int_fn)fn)();
    printf("%s chain: result %d (want 117)\n", r == 117 ? "PASS" : "FAIL", r);
    return r != 117;
}

static uint8_t *race_fn;
static volatile int race_go;
static void *race_a(void *p) { while (!race_go) {} return (void *)(intptr_t)hook_install("race A", (uintptr_t)race_fn, (void *)hook_a, (void **)&orig_a); }
static void *race_b(void *p) { while (!race_go) {} return (void *)(intptr_t)hook_install("race B", (uintptr_t)race_fn, (void *)hook_b, (void **)&orig_b); }

static int check_race(int rounds) {
    int fails = 0;
    for (int i = 0; i < rounds; i++) {
        race_fn = make_fn(); race_go = 0;
        pthread_t ta, tb; void *ra, *rb;
        pthread_create(&ta, NULL, race_a, NULL); pthread_create(&tb, NULL, race_b, NULL);
        race_go = 1;
        pthread_join(ta, &ra); pthread_join(tb, &rb);
        int r = ((int_fn)race_fn)();
        if (!ra || !rb || r != 117) { printf("FAIL race round %d: installs %d/%d, result %d\n", i, (int)(intptr_t)ra, (int)(intptr_t)rb, r); fails++; }
    }
    printf("%s race: %d rounds\n", fails ? "FAIL" : "PASS", rounds);
    return fails != 0;
}

int main(int argc, char **argv) {
    const char *prx = argv[1]; int fails = 0; uint8_t b[48];
    struct { const char *name; long addr; } t[] = {
        {"GetCommandLineArgs", 0x3D9870}, {"InstallDependencies", 0x1BA5C50}, {"FPFC.OnEnable", 0x1BA3E50},
        {"PSVRHelper.GetThumbstickValue", 0x1982420}, {"Input.GetKey", 0x2EC91C0}, {"Input.GetMouseButton", 0x2EC92B0},
        {"MouseLook.LookRotation", 0x1BA5220}, {"PSVRHelper.GetAnyJoystickMaxAxis", 0x1982360}, {"HmdSetupDialog.FireCompleted", 0x2F14160}, {"PSVRHelper.GetMenuButton", 0x1982470}, {"PSVRHelper.GetMenuButtonDown", 0x1982550}};
    for (int i = 0; i < 11; i++) { if (read_prx(prx, t[i].addr, b, sizeof b)) { printf("read fail\n"); return 2; } fails += check(t[i].name, b, sizeof b); }
    fails += check_chain();
    fails += check_race(200);
    return fails ? 1 : 0;
}
