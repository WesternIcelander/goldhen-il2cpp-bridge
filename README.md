# Shared code for the PS4 Beat Saber GoldHEN plugins

Code used by more than one plugin for Beat Saber on PS4 (CUSA12878, patch 2.04): FPFCMode and
CustomMaps. Plain C, built with the OpenOrbis toolchain and the GoldHEN Plugins SDK in the
`ps4-goldhen-build` Docker image (`FPFCMode/docker/`).

## What's here

| File | What it does |
|---|---|
| `bridge/il2cpp_bridge.{c,h}` | Finds the game's IL2CPP module (`Il2CppUserAssemblies.prx`), resolves the `il2cpp_*` API by name, hooks `il2cpp_init` and runs a ready callback on the main thread before any managed code. Lookups: classes, methods by name or by dump RVA, icall replacement, GC handles, type objects. |
| `bridge/hook.{c,h}` | Relocating x86-64 inline detour (`hook_install`). Fixes RIP-relative operands and rel32 branches in the copied prologue, and widens rel8 branches. Uses GoldHEN's `HDE64`. |
| `tests/host/` | Host test for `hook.c`: hooks real prologues from the game's PRX in memory and checks every relocated operand. `tests/host/run.sh`, inside the build image. |

## Using it from a plugin

The plugin repos sit next to this one (`PS4/FPFCMode`, `PS4/CustomMaps`, `PS4/Shared`), and their
`docker/build.sh` mounts the whole `PS4` folder at `/work`, so `../Shared` resolves in the container.

- Compile `bridge/*.c` into the plugin and add `-I../Shared`; include as `"bridge/il2cpp_bridge.h"`.
- **The plugin provides `log.h`** on its include path, defining `LOG(fmt, ...)` (printf-style, one
  line, no trailing newline). The bridge logs through it, so its messages land in the plugin's log.
- Link `-lGoldHEN_Hook` (HDE64) and `-lkernel`.

## Rules

- Nothing plugin-specific here: no FPFC or custom-map code, names or log prefixes.
- Game addresses (dump RVAs) belong in the plugins, except the host test's list of real prologues.
- A change here affects every plugin: rebuild and run the host test, and rebuild each plugin.
