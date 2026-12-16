#pragma once
// Inline hooks for IL2CPP code that is safe for RIP-relative prologues.
//
// GoldHEN's Detour copies the overwritten prologue bytes verbatim into a far-away stub,
// which breaks the `mov reg, [rip+X]` loads most IL2CPP methods start with. This version
// puts the trampoline within +-2 GB of the target and re-targets every RIP-relative
// operand and rel32 branch it copies.

#include <stdbool.h>
#include <stdint.h>

// Hooks `target` so calls go to `replacement`. On success returns true and stores a
// callable pointer to the original function in *original (may be NULL if not needed).
bool hook_install(const char *name, uintptr_t target, void *replacement, void **original);
