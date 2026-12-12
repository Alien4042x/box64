# Wine profile tests on Apple Silicon

Start with the provider defaults. The clearest benefit in these tests was
**correctness**. With `BOX64_DYNAREC_STRONGMEM=1`, two threads exchanged six
million messages on each provider without a stale read. That extra ordering
cost CPU time. The speedups in small code loops did not carry over reliably
to the applications we tested.

These results come from one Apple M4 Pro running macOS 27.0 and native ARM64
Wine 11.23. WowBox64 ran the x86 executables and Box64EC ran the x64 ones.
The [build and measurement notes](#build-and-measurement-notes) describe
the local changes to the test builds.

## What to try

| Option | Default x86 / x64 | When it matters |
| --- | --- | --- |
| `BOX64_DYNAREC_STRONGMEM` | `0` / `0` | Try `1` for a reproducible failure involving communication between threads. Check the result and CPU cost together. |
| `BOX64_DYNAREC_SAFEFLAGS` | `1` / `1` | Keep `1`. At `0`, callers sometimes read the wrong arithmetic flags after a return. Both `1` and `2` passed the cases below. |
| `BOX64_DYNAREC_CALLRET` | `0` / `2` | On x86, `1` is worth testing for code that spends much of its time in short function calls. On x64, `1` and the default tied in the call loop. |
| `BOX64_DYNAREC_BIGBLOCK` | `2` / `2` | Keep `2` as a starting point. With `3`, OpenTTD loaded the first scene sooner but used more CPU on x64. |

Use a [per-executable profile](../README.md#game-profiles) in the test
prefix's `%USERPROFILE%\.box64rc`. For example, to test thread communication,
replace `game.exe` with the executable that shows the problem.

```ini
[game.exe]
BOX64_DYNAREC_STRONGMEM=1
```

Restart the executable after each change. A launcher and its game can use
different providers and profiles. In a separate diagnostic run, use
`WINEDEBUG=-all,+loaddll` to check the DLL loaded by the target process.
Use `BOX64_LOG=2` to look for unsupported options. Some builds also log
the applied settings. Disable tracing for timings.

## Applications and games

### OpenTTD and glslangValidator

Each pair shows **BIGBLOCK 2 → 3**. First means the first launch after
restarting the prefix's Wine server. Repeat means a new process with the
same server still running. The macOS file cache was left intact.

| Workload | Launch | Elapsed (s) | CPU (s) | Peak footprint (MiB) |
| --- | --- | ---: | ---: | ---: |
| OpenTTD x86 | First | 2.915 → 2.668 | 2.460 → 2.745 | 198.5 → 199.5 |
| OpenTTD x86 | Repeat | 1.306 → 1.266 | 2.735 → 2.395 | 199.9 → 199.5 |
| OpenTTD x64 | First | 2.424 → 2.300 | 2.675 → 3.045 | 195.3 → 194.4 |
| OpenTTD x64 | Repeat | 1.069 → 1.070 | 2.570 → 3.075 | 194.6 → 194.5 |
| Shader compile x64 | First | 0.822 → 0.819 | 0.210 → 0.225 | 65.6 → 65.9 |
| Shader compile x64 | Repeat | 0.287 → 0.284 | 0.210 → 0.215 | 65.6 → 65.9 |

**OpenTTD 15.3** used the same saved game (seed 424242), OpenGFX 8.0 and
the Win32 video driver (`-v win32 -b 32bpp-anim -r 800x600`). Elapsed time
ends when the game logged that the scene had loaded. CPU and memory cover
the whole run, including play from January 26 to February 1, 1950 in game
time. Each cell represents two runs per setting.

Video output stayed near 60 FPS. On x64 repeat launches the game's mean
time in the video output stage rose from 0.78 to 1.36 ms over 128 samples.
We did not record individual frame presentation times, so these runs cannot
establish whether either setting reduced stutter.

**glslangValidator 11.12.0** compiled the FidelityFX SDK box filter
(`blur_baseline_filters_cs.hlsl`, kernel size 21) to SPIR-V. Elapsed time
covers the whole command. All 16 outputs were byte-identical. With four
runs per setting and launch type, the 3 ms difference between medians was
smaller than the variation between runs.

### Steam

With the same Wine arguments (`-cef-disable-gpu`) and DXMT, Steam reached
its desktop log milestone in **15.3 s** with only `STRONGMEM=1` for
`steamwebhelper.exe` and **15.7 s** with a filtered set of upstream Steam
profiles. Both variants completed two launches. Several options changed
together. This comparison gives no reason to import the whole profile and
cannot isolate the cost of any one option.

## What the CPU probes verified

The table gives median **process CPU seconds** across six fresh processes
per setting, after a warm-up with the same Wine server. Each row changes
one option. Median peak memory footprint differed by less than 1 MiB
between settings in each probe on the same provider.

| Probe | Values | WowBox64 x86 | Box64EC x64 |
| --- | --- | ---: | ---: |
| Overlapping blocks, `BIGBLOCK` | 2 → 3 | 0.310 → 0.290 | 0.160 → 0.135 |
| Short calls, `CALLRET` | 0 → 1 | 0.340 → 0.230 | 0.315 → 0.195 |
| Short calls, `CALLRET` | 1 → 2 | [Unsupported](USAGE.md#box64_dynarec_callret) | 0.195 → 0.195 |
| Arithmetic flags, `SAFEFLAGS` | 1 → 2 | 0.160 → 0.160 | 0.130 → 0.130 |
| Thread messages, `STRONGMEM` | 0 → 1 | 0.250 → 0.350 | 0.225 → 0.310 |

- **Overlapping blocks.** After translating a second entry point inside a
  function, the JIT dump showed the outer block covering 5 guest bytes at
  `2` and 11 at `3` on both providers.
- **Short calls.** With `1`, the JIT saved a native return address for the
  test call. Both the call loop and the block overlap loop returned the
  expected checksums over 96 million iterations per run. Separate tests
  passed 40 code rewrites on each provider at defaults, with `BIGBLOCK=3`
  alone and with `CALLRET=1` alone.
- **Arithmetic flags.** A function added one to a byte and returned. At
  `0`, the caller read incorrect flags for 193 of 256 inputs on x86 and
  255 of 256 on x64. At `1` and `2`, all 92.16 million checks per setting
  and provider passed, including direct and indirect calls that preserved
  the flags.
- **Thread messages.** One thread wrote a payload then a sequence number.
  At `0`, the reader saw the new sequence with stale data 304 times on x86
  and 288 times on x64. At `1`, both counts fell to zero. Each count covers
  six million transfers. Other memory ordering patterns can behave differently.

## Disk cache and profile compatibility

[DynaCache](USAGE.md#box64_dynacache) is part of standalone Box64. Both
Wine providers reported `unsupported BOX64_DYNACACHE=1`. They reuse JIT
blocks in memory during the process lifetime. Faster repeat launches do
not demonstrate disk cache reuse.

A separate instrumented build measured cumulative time in `FillBlock64`.
The medians of two runs were 137 ms for the shader compile, 447 ms for
OpenTTD x86 and 220 ms for OpenTTD x64. Counters were sampled every 64
calls, omitting the final partial batch. These timings include translation
throughout each run. Estimating savings would require a cache write, a
verified load in a new process and a timed comparison including cache I/O.

### Selecting profiles by host architecture

Both Darwin providers now honor `BOX64_ARCH` in a profile. It selects the
**host** CPU, so `arm64` matches both x86 and x64 games on Apple Silicon.
The filter applies to named sections, wildcards and shared defaults (`[*]`).
Leave it out for a generic section. Pass launch arguments to Wine directly
as the providers ignore `BOX64_ARGS`.

The original application benchmarks used a build that ignored `BOX64_ARCH`.
On such builds, remove entire sections for other architectures before
importing a profile. Their remaining settings can otherwise take effect.

We checked the updated parser with eight cases per provider, each with LF
and CRLF line endings. All 32 cases selected the expected behavior in the
arithmetic flags probe. Setting `BOX64_ARCH` in the process environment
did not change selection.

## Build and measurement notes

- The Release builds used [the Darwin build options](../README.md#build)
  at [`ef1c03357`](https://github.com/Alien4042x/box64/commit/ef1c033576d0d1f6e49137e06895026d01bdc009)
  with a local built-in profile for Steam's web helper. The Steam runs used
  an earlier package with the same patched provider source tree.
- The timed CPU probes also used a local parser change for `BOX64_ARCH`.
  Their per-executable profiles contained no architecture filters. Neither
  local profile change is required to set the four options above.
- All times and peak footprints are medians. CPU time is user plus system
  time for the measured Wine process across its threads. It excludes other
  processes such as the Wine server. Peak footprint is the macOS physical
  footprint reported by `/usr/bin/time -lp`.
