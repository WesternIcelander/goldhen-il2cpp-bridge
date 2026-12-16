#include "bridge/hook.h"

#include <string.h>

#include <HDE64.h>
#include <orbis/libkernel.h>

#include "log.h"

#define PROT_RWX 0x07
#define MAP_PRIVATE_ 0x0002
#define MAP_ANON_ 0x1000

// jmp qword ptr [rip+0]; .quad dest
#define ABS_JMP_SIZE 14
#define MAX_PROLOGUE 32
#define POOL_SIZE 0x10000
#define SLOT_SIZE 64

static uint8_t *g_pool;     // trampoline pool near the IL2CPP module
static uint32_t g_pool_used;

static void write_abs_jmp(uint8_t *at, uintptr_t dest)
{
    static const uint8_t jmp[6] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
    memcpy(at, jmp, sizeof(jmp));
    memcpy(at + 6, &dest, sizeof(dest));
}

static bool within_rel32(uintptr_t a, uintptr_t b)
{
    int64_t d = (int64_t)(a - b);
    return d > -0x7fff0000LL && d < 0x7fff0000LL;
}

// Find executable memory within +-2 GB of `near` by trying address hints below it.
static uint8_t *alloc_pool_near(uintptr_t near)
{
    for (uintptr_t step = 1; step <= 32; step++) {
        uintptr_t hint = (near - step * 0x2000000ULL) & ~0xFFFFULL; // 32 MB steps down
        void *p = NULL;
        if (sceKernelMmap((void *)hint, POOL_SIZE, PROT_RWX, MAP_PRIVATE_ | MAP_ANON_, -1, 0, &p) == 0 && p) {
            if (within_rel32((uintptr_t)p, near) && within_rel32((uintptr_t)p + POOL_SIZE, near))
                return p;
            sceKernelMunmap(p, POOL_SIZE);
        }
    }
    return NULL;
}

static uint8_t *alloc_slot(uintptr_t target)
{
    if (!g_pool) {
        g_pool = alloc_pool_near(target);
        if (!g_pool)
            return NULL;
        LOG("hook: trampoline pool at %p", (void *)g_pool);
    }
    if (!within_rel32((uintptr_t)g_pool, target) || g_pool_used + SLOT_SIZE > POOL_SIZE)
        return NULL;
    uint8_t *slot = g_pool + g_pool_used;
    g_pool_used += SLOT_SIZE;
    return slot;
}

static int imm_size(uint32_t flags)
{
    if (flags & F_IMM64) return 8;
    if (flags & F_IMM32) return 4;
    if (flags & F_IMM16) return 2;
    if (flags & F_IMM8) return 1;
    return 0;
}

// Copy whole instructions from `src` covering at least ABS_JMP_SIZE bytes into `dst`
// (which will execute at address `dst`), fixing RIP-relative displacements and rel32 branches,
// and widening short (rel8) jcc/jmp to rel32. Returns the number of source bytes copied (0 if the
// prologue can't be relocated) and stores the number of trampoline bytes written in *dst_len.
static size_t relocate_prologue(const char *name, uintptr_t src, uint8_t *dst, size_t *dst_len)
{
    size_t off = 0, out = 0;
    uintptr_t short_targets[8];
    int n_short = 0;
    while (off < ABS_JMP_SIZE) {
        hde64s hs;
        const uint8_t *ip = (const uint8_t *)(src + off);
        unsigned len = hde64_disasm(ip, &hs);
        if ((hs.flags & F_ERROR) || len == 0 || off + len > MAX_PROLOGUE) {
            LOG("hook %s: can't decode instruction at +%zu", name, off);
            return 0;
        }
        uintptr_t next = src + off + len; // where the original instruction's RIP points
        uint8_t *d = dst + out;

        if ((hs.flags & F_RELATIVE) && (hs.flags & F_IMM8)) {
            // Short branch: jcc rel8 (70..7F) -> 0F 80+cc rel32; jmp rel8 (EB) -> E9 rel32.
            uintptr_t target = next + (int8_t)ip[len - 1];
            if (n_short == 8)
                return 0;
            short_targets[n_short++] = target;
            size_t n;
            if (hs.opcode >= 0x70 && hs.opcode <= 0x7F && len == 2) {
                d[0] = 0x0F;
                d[1] = (uint8_t)(0x80 + (hs.opcode - 0x70));
                n = 6;
            } else if (hs.opcode == 0xEB && len == 2) {
                d[0] = 0xE9;
                n = 5;
            } else {
                LOG("hook %s: unsupported short branch (opcode %02x) at +%zu", name, hs.opcode, off);
                return 0;
            }
            int64_t rel = (int64_t)target - (int64_t)((uintptr_t)d + n);
            if (rel != (int32_t)rel) {
                LOG("hook %s: widened branch out of range", name);
                return 0;
            }
            int32_t rel32 = (int32_t)rel;
            memcpy(d + n - 4, &rel32, 4);
            off += len;
            out += n;
            continue;
        }

        memcpy(d, ip, len);
        int64_t delta = (int64_t)(src + off) - (int64_t)(uintptr_t)d;
        if ((hs.flags & F_MODRM) && hs.modrm_mod == 0 && hs.modrm_rm == 5) {
            // RIP-relative memory operand: disp32 sits just before any immediate.
            size_t disp_at = len - imm_size(hs.flags) - 4;
            int32_t disp;
            memcpy(&disp, d + disp_at, 4);
            int64_t nd = (int64_t)disp + delta;
            if (nd != (int32_t)nd) {
                LOG("hook %s: rip-relative operand out of range", name);
                return 0;
            }
            int32_t nd32 = (int32_t)nd;
            memcpy(d + disp_at, &nd32, 4);
        } else if (hs.flags & F_RELATIVE) {
            if (!(hs.flags & F_IMM32)) {
                LOG("hook %s: unsupported relative operand at +%zu", name, off);
                return 0;
            }
            int32_t rel;
            memcpy(&rel, d + len - 4, 4);
            int64_t nr = (int64_t)rel + delta;
            if (nr != (int32_t)nr) {
                LOG("hook %s: branch out of range", name);
                return 0;
            }
            int32_t nr32 = (int32_t)nr;
            memcpy(d + len - 4, &nr32, 4);
        }
        off += len;
        out += len;
    }
    // A branch back into the bytes we overwrite would land in the middle of the jump.
    for (int i = 0; i < n_short; i++)
        if (short_targets[i] > src && short_targets[i] < src + off) {
            LOG("hook %s: short branch jumps into the patched prologue", name);
            return 0;
        }
    *dst_len = out;
    return off;
}

// Several plugins in one game process each carry their own copy of this file and may hook the same
// function (every plugin hooks il2cpp_init), possibly at the same moment from different threads.
//  - A target that already starts with our `jmp [rip+0]; .quad dest` is chained: the new trampoline
//    jumps to the old `dest`, and only the 8-byte `dest` is swapped (compare-and-swap).
//  - A fresh target is claimed by compare-and-swapping its first 8 bytes to start with `jmp $`
//    (EB FE). Whoever wins writes the rest of the patch, then replaces the EB FE last. A thread that
//    runs the function meanwhile spins for a moment. A loser waits for EB FE to go, then chains.
// Both rely on x86 locked/aligned-within-a-cache-line 8-byte accesses being atomic.

static const uint8_t k_abs_jmp_head[6] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};

static bool same_cache_line(uintptr_t a, size_t n) { return (a & ~63ULL) == ((a + n - 1) & ~63ULL); }

static bool is_abs_jmp(uintptr_t target)
{
    return memcmp((const void *)target, k_abs_jmp_head, sizeof(k_abs_jmp_head)) == 0;
}

static bool chain_hook(const char *name, uintptr_t target, void *replacement, void **original, uint8_t *tramp)
{
    volatile uint64_t *dest_slot = (volatile uint64_t *)(target + 6);
    if (!same_cache_line(target + 6, 8)) {
        LOG("hook %s: already hooked, and its jump address isn't atomically swappable", name);
        return false;
    }
    for (;;) {
        uint64_t old = *dest_slot;
        write_abs_jmp(tramp, (uintptr_t)old);
        if (original)
            *original = tramp;
        __sync_synchronize();
        if (__sync_bool_compare_and_swap(dest_slot, old, (uint64_t)(uintptr_t)replacement)) {
            LOG("hook %s: %p -> %p (chained in front of an existing hook to %p, trampoline %p)", name,
                (void *)target, replacement, (void *)(uintptr_t)old, (void *)tramp);
            return true;
        }
    }
}

bool hook_install(const char *name, uintptr_t target, void *replacement, void **original)
{
    if (!target || !replacement) {
        LOG("hook %s: null target/replacement", name);
        return false;
    }
    uint8_t *tramp = alloc_slot(target);
    if (!tramp) {
        LOG("hook %s: no trampoline memory near %p", name, (void *)target);
        return false;
    }
    if (sceKernelMprotect((void *)(target & ~0x3FFFULL), 0x8000, PROT_RWX) != 0) {
        LOG("hook %s: mprotect failed", name);
        return false;
    }
    volatile uint64_t *head = (volatile uint64_t *)target;
    bool can_claim = same_cache_line(target, 8);

    for (int spins = 0;; spins++) {
        uint64_t snap = *head;
        if (((const uint8_t *)&snap)[0] == 0xEB && ((const uint8_t *)&snap)[1] == 0xFE) {
            // Another plugin is patching this function right now.
            if (spins > 200000) {
                LOG("hook %s: gave up waiting for another hook to finish", name);
                return false;
            }
            sceKernelUsleep(10);
            continue;
        }
        if (is_abs_jmp(target))
            return chain_hook(name, target, replacement, original, tramp);

        size_t tramp_len = 0;
        size_t copied = relocate_prologue(name, target, tramp, &tramp_len);
        if (!copied)
            return false;
        if (tramp_len + ABS_JMP_SIZE > SLOT_SIZE) {
            LOG("hook %s: trampoline too long (%zu bytes)", name, tramp_len);
            return false;
        }
        write_abs_jmp(tramp + tramp_len, target + copied);

        // Pad the rest of the overwritten instructions with int3 so a stray jump traps loudly.
        uint8_t patch[MAX_PROLOGUE];
        write_abs_jmp(patch, (uintptr_t)replacement);
        memset(patch + ABS_JMP_SIZE, 0xCC, copied - ABS_JMP_SIZE);

        if (original)
            *original = tramp; // before the patch goes live
        __sync_synchronize();
        if (can_claim) {
            uint64_t claim = snap;
            ((uint8_t *)&claim)[0] = 0xEB;
            ((uint8_t *)&claim)[1] = 0xFE;
            if (!__sync_bool_compare_and_swap(head, snap, claim))
                continue; // someone else got there first: look again
            // Bytes 2.. first, then the 2-byte head that turns the spin into the jump.
            memcpy((void *)(target + 2), patch + 2, copied - 2);
            __sync_synchronize();
            uint64_t final = *head;
            memcpy(&final, patch, 2);
            *head = final;
        } else {
            memcpy((void *)target, patch, copied);
        }
        LOG("hook %s: %p -> %p (prologue %zu bytes, trampoline %p)", name, (void *)target, replacement, copied,
            (void *)tramp);
        return true;
    }
}
