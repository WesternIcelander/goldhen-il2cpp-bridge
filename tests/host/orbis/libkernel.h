// Host stand-ins for the few libkernel calls hook.c uses (tests only).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>
int32_t sceKernelMmap(void *, size_t, int32_t, int32_t, int32_t, off_t, void **);
int32_t sceKernelMprotect(const void *, size_t, int);
int32_t sceKernelMunmap(void *, size_t);
int32_t sceKernelUsleep(uint32_t us);
