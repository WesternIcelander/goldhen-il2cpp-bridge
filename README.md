# Shared code for the PS4 Beat Saber GoldHEN plugins

Code used by more than one plugin for Beat Saber on PS4 (CUSA12878, patch 2.04): FPFCMode and
CustomMaps. Plain C, built with the OpenOrbis toolchain and the GoldHEN Plugins SDK in the
`ps4-goldhen-build` Docker image (`docker/Dockerfile`, here).

## What's here

| File | What it does |
|---|---|
| `bridge/il2cpp_bridge.{c,h}` | Finds the game's IL2CPP module (`Il2CppUserAssemblies.prx`), resolves the `il2cpp_*` API by name, hooks `il2cpp_init` and runs a ready callback on the main thread before any managed code. Lookups: classes, methods by name or by dump RVA, icall replacement, GC handles, type objects. |
| `bridge/hook.{c,h}` | Relocating x86-64 inline detour (`hook_install`). Fixes RIP-relative operands and rel32 branches in the copied prologue, and widens rel8 branches. Uses GoldHEN's `HDE64`. |
| `docker/Dockerfile` | The `ps4-goldhen-build` image both plugins build in: Ubuntu, clang, the OpenOrbis toolchain, the GoldHEN Plugins SDK (versions pinned inside). |
| `tests/host/` | Host test for `hook.c`: hooks real prologues from the game's PRX in memory and checks every relocated operand. `tests/host/run.sh`, inside the build image. |

## Using it from a plugin

Each plugin repo has this repo as a git submodule at `external/goldhen-il2cpp-bridge`, pinned to
the commit it was tested with. Clone with `git clone --recursive`, or run
`git submodule update --init` after cloning.

- Compile `bridge/*.c` into the plugin and add `-I<this repo>`; include as `"bridge/il2cpp_bridge.h"`.
- **The plugin provides `log.h`** on its include path, defining `LOG(fmt, ...)` (printf-style, one
  line, no trailing newline). The bridge logs through it, so its messages land in the plugin's log.
- Link `-lGoldHEN_Hook` (HDE64) and `-lkernel`.

## Changing it

On the development PC this repo is also checked out at `PS4/Shared`, next to the plugins. Work there
and build a plugin against it with `docker/build.sh SHARED=../Shared` (`build.sh` mounts the whole
`PS4` folder, so the sibling path resolves in the container). Then commit and push here, and in
each plugin move the submodule to the new commit (it fetches from GitHub):

    git submodule update --remote external/goldhen-il2cpp-bridge
    git add external/goldhen-il2cpp-bridge   # then commit, with a test on the console

## Rules

- Nothing plugin-specific here: no FPFC or custom-map code, names or log prefixes.
- Game addresses (dump RVAs) belong in the plugins, except the host test's list of real prologues.
- A change here affects every plugin: rebuild and run the host test, and rebuild each plugin.
