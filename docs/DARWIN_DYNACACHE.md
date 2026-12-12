# Disk cache for Windows code on Apple Silicon

Box64EC (Windows x64) and WowBox64 (Windows x86 under WoW64) can reuse
translated CPU code in another process. Enable it **per executable**.
The default is off. Games keep their normal Wine command line and renderer.
DXMT shader storage and application caches are separate.

## Enable it for one application

Install all three files from the same [Darwin build](../README.md#build).
Both providers use the native macOS companion `libwowbox64.so` for storage.
Use a prefix with the corresponding providers in `system32`.

Add a section to `~/Library/Application Support/Box64/box64rc`. For one
prefix, use `%USERPROFILE%\.box64rc` instead. A matching prefix section
takes precedence over the shared one.

```ini
[openttd.exe]
BOX64_DYNACACHE=1
```

Restart the application normally. No extra launcher or Python installation
is needed. Each process looks up its own EXE name. For a game started by a
launcher, configure the game's EXE. An x86 and an x64 executable with the
same name match the same section but have separate cache files.

| Value | Behavior |
| --- | --- |
| `0` | Use the in-process JIT only. This is the default. |
| `1` | Restore a compatible generation, or record eligible blocks on a miss. |
| `2` | Read only. Missing or incompatible blocks take the ordinary JIT path. |

Use `BOX64_LOG=1` to see the provider's `Darwin DynaCache` lines.

* The first process should report `state=record`, positive `stored` and
  `published=1` at shutdown. A very small executable may have no eligible blocks.
* The next process should have a different PID, `state=restore`, positive
  `hits` and `invalid=0`. Each hit counts a restored block requested by the JIT.
* `changed` counts blocks that failed guest-byte or protection checks.
  Relocating an x86 image often changes absolute addresses in instructions.
* `unavailable` means the provider continued with normal translation. Check
  that the native companion matches the providers and the cache directory
  is writable by its owner. A read-only miss is normal on a fresh install.

## Storage and limits

The private directory is `~/Library/Caches/Box64-PE`. With the application
closed, removing this directory clears all native generations and the
local authentication key. Disabling a profile leaves existing files intact.

Files are separated by Wine prefix, executable path, guest architecture and
page size. The native companion uses HMAC-SHA256 with a local random key,
binding each file to the EXE and provider file digests. The provider also
checks CPU features, effective translation settings and the PE layout.
Use trusted programs. Other code running under your account may have
access to the store and its key. Never import someone else's cache.

Only eligible blocks from the main EXE's read-only executable `.text`
section participate in direct launches. The provider skips anonymous code,
blocks requiring continuous checks and unsupported relocations. During
restore it checks guest bytes, reconstructs the JIT metadata, applies
supported relocations and flushes the instruction cache. The input file
is mapped read-only. Reconstructed code runs from the JIT allocator.

A generation holds up to 32 MiB and 65,536 blocks. A compatible hit does
not append more blocks. Recording uses an unlinked scratch file. Wine's
process termination notification triggers a write to a temporary file
and an atomic rename. Forced termination before this notification leaves
the previous file intact. The notification reports the status of the
shutdown request. Check program output independently. There is no
automatic retry, launch timeout or global pruning in the native path.

Standalone Linux Box64 tracks file mappings on load and serializes them on
unmap or exit. The Darwin providers use Wine's process and image callbacks
instead. The two formats and their directory and compression options differ.

## Verification and optional test launcher

Tests require Python 3.11+, LLVM-MinGW on PATH and a disposable copy of
Wine at `$root/runtime` containing the two providers and native helper
listed in the build guide. Use a fresh prefix and no existing host profile.

```sh
root="$HOME/wine-test"
WINEPREFIX="$root/prefix" "$root/runtime/bin/wine" wineboot -i
WINEPREFIX="$root/prefix" "$root/runtime/bin/wineserver" -w
python3 -B wine/darwin-cache/direct_test.py "$root"
python3 -B wine/darwin-cache/test_cache.py
python3 -B wine/darwin-cache/integration.py "$root"
```

The direct test launches Wine with a temporary home. It verifies both guest
architectures, profile precedence, a child launched by a parent of the
other architecture, changed options and damaged input. The CPU probe
checks 768 arithmetic flag cases per run. Use a 4 KiB test runtime for these
small probes. At 16 KiB a tiny x86 image can share a page with writable data.

The optional [test launcher](../wine/darwin-cache/pe_run.py) still supports
a separate private store, an explicit `--timeout` and up to four selected
DLLs via `--module`. It requires short ASCII paths and the default `Z:`
mapping. Its timeout handling and success checks apply only to that tool.
Its generations are independent of normal Wine launches.

## Direct Wine measurements on an Apple M4 Pro

The [30 individual observations](darwin-dynacache-direct.csv) used macOS
27.0, native ARM64 Wine 11.23 and a Release build from this fork. Only the
shared EXE profile selected the cache mode. Wine started the application
directly. The Wine loader log confirmed the provider in each process.

Each row starts with a fresh store and one recording in mode 1. Four new
processes then used modes 0, 1, 2 and 0 in that order. Pairs below show
**off → restore** medians, two samples per side. The Wine server was either
restarted before every launch or kept running after a small CPU probe. The
macOS file cache was left intact. Results are specific to these programs.

| Wine server | Workload | Record (s) | Start or compile (s) | CPU (s) | Peak footprint (MiB) | Peak RSS (MiB) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Restarted | Shader x64 | 0.870 | 0.805 → 0.725 | 0.220 → 0.140 | 65.56 → 65.52 | 70.80 → 78.65 |
| Restarted | OpenTTD x86 | 2.416 | 2.417 → 2.411 | 2.740 → 2.680 | 200.24 → 200.83 | 246.04 → 257.05 |
| Restarted | OpenTTD x64 | 2.080 | 2.069 → 1.958 | 2.415 → 2.200 | 189.16 → 186.17 | 236.59 → 242.95 |
| Running | Shader x64 | 0.270 | 0.240 → 0.160 | 0.220 → 0.145 | 65.56 → 65.53 | 70.88 → 78.74 |
| Running | OpenTTD x86 | 2.223 | 1.115 → 1.091 | 2.645 → 2.620 | 197.51 → 199.75 | 243.08 → 255.79 |
| Running | OpenTTD x64 | 1.519 | 0.790 → 0.679 | 2.115 → 2.025 | 188.25 → 186.92 | 235.48 → 243.57 |

Game start ends at the scene-ready marker. Compile time runs to process
exit. CPU time is user plus system for the entire Wine client including
native cache I/O. It excludes the separate Wine server and the observer.
The memory columns come from `/usr/bin/time -lp`. The higher resident set
includes file-backed pages. The macOS peak footprint changed much less.

* **OpenTTD 15.3** used the same saved game (seed 424242), dates 1950-01-26
  through 1950-02-01, the Win32 video driver and 800 × 600 output. With the
  Wine server running, the x64 scene started about 111 ms sooner. The x86
  difference was about 25 ms and shrank after restarting the server. Video
  output stayed close to 60 fps. The 512-sample video stage durations in
  the CSV measure work in that stage only. These runs give no evidence
  of higher frame rates, better frame pacing or DXMT performance.
* **glslangValidator x64** produced byte-identical SPIR-V for the same HLSL
  blur shader. The two running-server restores reused 4,952 blocks each.
  Compile time fell from 240 to 160 ms. This measures a CPU compiler,
  independently of graphics driver shader caches.
* Each provider also passed 40 code rewrites and 200,000 thread handoffs
  with 4 KiB pages. Cross-architecture parent/child tests exercised a fresh
  profile lookup for the child. Steam and CEF were outside this test set.
* With 16 KiB host pages, OpenTTD x86 recorded 15,290 blocks and another
  process restored 9,768. An interrupted replacement on each architecture
  left the prior generation usable. With an older geometry-only companion,
  both providers continued under the regular JIT and passed the flags probe.

The [earlier measurements with the Python test launcher](darwin-dynacache.csv)
included host runner costs. An earlier x86 prototype exceeded 50 seconds
before reaching the scene. The cause remains unresolved. Keep the default
off and check the target application's output and timings before adopting
a profile.
