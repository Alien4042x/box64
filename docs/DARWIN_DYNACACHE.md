# Disk cache for Windows code on Apple Silicon

Box64EC (x64) and WowBox64 (x86 under WoW64) can reuse translations from
a previous process. The default is **off**. Start with a single trusted
program and measure its usual workload. Compiling a shader with a CPU tool
and rendering a game exercise different paths. This cache only handles CPU
translations. It leaves DXMT shaders, application data and Wine arguments
alone.

## Try it

Use Python 3.11 or later, a dedicated Wine prefix with the default `Z:`
mapping to `/`, and short ASCII paths. Install both [Darwin providers](../README.md#build)
in a private copy of native ARM64 Wine before creating the prefix. The
provider in the prefix's `system32` must match that runtime.

From the repository root, set the paths and run the same command twice.
Pass the program's usual arguments after the EXE.

```sh
export WINEPREFIX="$HOME/wine-test/prefix"
wine_bin="$HOME/wine-test/runtime/bin/wine"
program="$HOME/wine-test/benchmark.exe"
store="$HOME/Library/Caches/Box64/pe-test"

BOX64_DYNACACHE=1 python3 wine/darwin-cache/pe_run.py \
    --wine "$wine_bin" --store "$store" "$program"
```

| Effective value | Behavior with the launcher |
| --- | --- |
| `0` | Run without using the disk cache. This is the provider default. |
| `1` | Read a compatible generation. On a miss, record eligible blocks and publish after successful exit. |
| `2` | Read only. Missing or incompatible blocks use the normal JIT. |

You can also put `BOX64_DYNACACHE=1` in the program's [profile](../README.md#game-profiles)
and omit the environment setting. The launcher is required for disk I/O.
Running Wine directly keeps the usual in-process JIT even with the option set.
Standalone Box64's cache format, compression and directory settings are separate.

* On the first run, look for `published: true` and a positive `stored` count.
* On the next run, look for `input: "verified"`, `hits > 0` and `invalid: 0`.
  Each hit counts a restored block requested by the JIT. It does not count
  every execution of that block. Verify the program's output as well.
* `changed` counts blocks that failed the guest-byte or protection checks.
  Relocating an x86 image often changes absolute addresses in its instructions.
* To include a DLL, pass `--module "/absolute/path/to/engine.dll"` before
  the EXE on both runs. Up to four matching-architecture DLLs have separate
  records. Wine checks backing-file identity, including when two DLLs share
  a name. An `unbound` result supplies no evidence of a restore.

## Scope and failure handling

Only the selected process image and explicitly selected DLLs participate.
The provider accepts eligible blocks from non-writable executable `.text`
sections. Anonymous JIT code, blocks requiring continuous checks and
unsupported relocations take the ordinary path. Unmapping an image retires
its slot for the rest of the process. A generation holds at most 32 MiB
and 65,536 blocks per image. A hit does not append new blocks to the file.

The launcher keys generations by prefix, Wine and image paths, image and
provider SHA-256 digests, and page-mode selection. Each provider also checks
the format, CPU features, page size, effective options and image layout.
The input is mapped read-only. Before publishing a block to the running
process, the provider checks the guest bytes, reconstructs the local JIT
metadata, applies supported relocations and flushes the instruction cache.

**Use only trusted programs and a private, owner-only store.** A generation
contains native machine code. A local HMAC-SHA256 key authenticates stored
files. A program running as your user may have access to that key and to
the temporary files. Never import someone else's cache. Keep one launch
per executable and store active at a time. To clear old generations, stop
the test programs and remove their private store.

There is no default time limit. For unattended tests only, `--timeout 50`
limits the child process group to 50 seconds. An unsuccessful exit discards
the current recording. With an explicit `BOX64_DYNACACHE=1`, a timeout
also moves verified inputs aside as `.timeout` files. The next launch
can record a fresh generation. The launcher never automatically retries
the application. Read-only mode leaves the generation intact.

## Reproduce the checks

The host tests use temporary files. The integration suite requires LLVM-MinGW
on PATH, the private runtime at `$root/runtime`, and a fresh prefix at
`$root/prefix`. It declines to override an existing profile.

```sh
python3 -B wine/darwin-cache/test_cache.py
root="$HOME/wine-test"
WINEPREFIX="$root/prefix" "$root/runtime/bin/wine" wineboot -i
WINEPREFIX="$root/prefix" "$root/runtime/bin/wineserver" -w
python3 -B wine/darwin-cache/integration.py "$root"
```

The suite compiles x86 and x64 probes, verifies the provider and main
image in the Wine loader log, and checks 768 arithmetic flag cases per
flags run. It exercises disabled and read-only modes, profile changes,
corrupt input, a replacement generation, DLL identity and DLL reload.
Results are saved under `probe-*/results.jsonl`. Use a 4 KiB test runtime
for these small probes. On 16 KiB hosts a tiny x86 image can share a page
with writable data and have no eligible blocks.

## Measurements on an Apple M4 Pro

These runs used macOS 27.0, native ARM64 Wine 11.23, a Release build from
the fork and the main EXE only. Each row used a fresh store, one recording,
then four new Wine client processes in the order off, read/write, read-only,
off. Each pair shows **off → restore** medians, two samples per side.
The recording column is a single run. The server was either restarted
before every launch or kept running after a small CPU probe. The macOS
file cache was left intact in both groups.

| Wine server | Workload | Record (s) | Start or compile (s) | CPU (s) | Peak footprint (MiB) | Peak RSS (MiB) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Restarted | OpenTTD x86 | 2.771 | 2.547 → 2.472 | 2.681 → 2.617 | 200.54 → 200.54 | 246.31 → 256.80 |
| Restarted | OpenTTD x64 | 2.199 | 2.192 → 2.070 | 2.367 → 2.327 | 188.52 → 190.38 | 235.93 → 247.27 |
| Restarted | Shader x64 | 0.945 | 0.953 → 0.855 | 0.237 → 0.190 | 65.54 → 65.46 | 71.01 → 78.84 |
| Running | OpenTTD x86 | 1.872 | 1.153 → 3.652 | 2.603 → 2.768 | 199.42 → 199.89 | 245.07 → 256.03 |
| Running | OpenTTD x64 | 1.586 | 0.780 → 0.718 | 2.296 → 2.186 | 187.12 → 188.88 | 234.44 → 245.63 |
| Running | Shader x64 | 0.316 | 0.260 → 0.208 | 0.217 → 0.165 | 65.54 → 65.49 | 71.14 → 78.97 |

[All 30 observations](darwin-dynacache.csv) include the first recording,
the cache counters and the two CPU contributions. Blank cells indicate an
inapplicable measurement. Game start ends at the scene-ready marker.
Compile time includes checking the output and publishing any new generation.
CPU covers the entire job, including the runner and measurement code, and
excludes the Wine server. The two memory columns cover the timed Wine
client only. The reader maps the file read-only and keeps a compact index
in private memory. A higher resident set can include these file-backed
pages. The peak footprint is a separate macOS measurement.

* OpenTTD 15.3 used the same saved game (seed 424242), dates 1950-01-26
  through 1950-02-01, the Win32 video driver and 800 × 600 output. This
  test used neither Steam nor DXMT. Video output stayed close to 60 fps.
  The reported 512-sample video output time measures work in that stage.
  It cannot establish the distribution of frame intervals.
* With a running server, x64 restored 10,151 and 10,171 blocks. The two
  scene starts were about 62 ms faster on average. x86 restored 19,051
  blocks on each run and rejected 12,827 changed blocks each time. The
  individual x86 restore starts took **6.145 s and 1.160 s**. A similar
  five-second delay also occurred without caching during development.
  There is no reliable x86 speedup here.
* The x64 glslangValidator workload compiled the same HLSL blur shader
  to a byte-identical SPIR-V file. Both running-server restores reused
  4,952 blocks. The median fell from 260 to 208 ms. This result measures
  that one compiler invocation.
* In a separate x86 test with 16 KiB host pages, OpenTTD recorded 15,291
  blocks and restored 9,770 in another process. Both providers also passed
  40 code rewrites and 200,000 thread handoffs with 4 KiB pages.

An earlier x86 prototype exceeded 50 seconds before the scene appeared.
The original cause is unresolved. A forced timeout of a sleeping x86 test
program verified cleanup, retention of the old file under a separate name,
a fresh recording and a successful restore. This tests recovery only. Keep
the feature opt-in and measure each workload before choosing a profile.
