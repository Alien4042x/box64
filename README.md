# Box64 for Wine on macOS

![Box64 logo](docs/img/Box64Logo.png)

[![macOS Apple Silicon](docs/badges/platform.svg)](#build)
[![Language C](docs/badges/language.svg)](https://github.com/Alien4042x/box64)
[![Box64 core 0.4.5](docs/badges/version.svg)](src/box64version.h)
[![License MIT](docs/badges/license.svg)](LICENSE)

This Darwin port provides two CPU providers for native ARM64 Wine on Apple
Silicon. Box64EC (`box64ec.dll`) runs x86-64 Windows code through ARM64EC.
WowBox64 (`wowbox64.dll`) runs 32-bit x86 Windows code through WoW64.

## Build

Install the Xcode command line tools, CMake, Ninja, Python 3 and LLVM-MinGW.
Put LLVM-MinGW's `bin` directory on `PATH` and build from the repository root.

```sh
cmake -S . -B build-darwin -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DARM64=ON -DARM_DYNAREC=ON -DNOBOX64=ON \
  -DARM64EC=ON -DBOX64EC_DARWIN_WINE=ON \
  -DWOW64=ON -DWOWBOX64_DARWIN_WINE=ON
cmake --build build-darwin --target box64ec wowbox64
```

| Output in `build-darwin` | Destination in the native ARM64 Wine runtime |
| --- | --- |
| `box64ec-prefix/src/box64ec-build/box64ec.dll` | `lib/wine/aarch64-windows/box64ec.dll` |
| `wowbox64-prefix/src/wowbox64-build/wowbox64.dll` | `lib/wine/aarch64-windows/wowbox64.dll` |
| `libwowbox64.so` | `lib/wine/aarch64-unix/libwowbox64.so` |

## Use with Wine

Use a native ARM64 Wine build with ARM64EC and WoW64 support. Wine selects
Box64EC through `HKLM\Software\Microsoft\Wow64\amd64` and WowBox64 through
`HKLM\Software\Microsoft\Wow64\x86`. Their default registry values are the
corresponding DLL names. Wine must expose its Unix library dispatch interface
so WowBox64 can query the host page size through `libwowbox64.so`.

### Game profiles

Both providers read the shared configuration when a game starts. To create
or edit it, run these commands in Terminal.

```sh
mkdir -p "$HOME/Library/Application Support/Box64"
nano "$HOME/Library/Application Support/Box64/box64rc"
```

Use the executable name as the section name, such as `[game.exe]`. The `[*]`
section supplies defaults. Restart the game after saving.

For one prefix, put `.box64rc` in that prefix's `drive_c/users/<name>/`
directory, which Wine exposes as `%USERPROFILE%`. A matching executable
section there replaces the shared section. The [usage guide](docs/USAGE.md)
lists the available options.

## Platform Compatibility Notes

The Darwin port is experimental. Both providers use Wine's instruction cache
API to publish generated ARM64 code. WowBox64 uses the detected 4 KiB or 16 KiB
host page size alongside the 4 KiB Windows guest page size. Darwin-specific
build options default to `OFF` and the upstream Linux build remains available.
See the [upstream build guide](docs/COMPILE.md) for standalone Box64 and Box32.

The Wine providers keep translated code in memory. The disk-backed DynaCache
options in the usage guide apply to standalone Box64.

## Validation

See [macOS profile tests and measurements](docs/MACOS_TESTS.md).

Focused tests on native ARM64 Wine 11.23 covered x86 and x86-64 JIT execution
and self-modifying code. WoW64 checks also covered suspend and resume, XMM and
YMM state, precise access faults and remapping on 4 KiB and 16 KiB hosts.
Rockstar Games Launcher and Epic Games Launcher reached visible sign-in forms
with Box64EC and DXMT. The Rockstar configuration also used WFDXCompat.

## Upstream and license

This port is based on [Box64 for Linux](https://github.com/ptitSeb/box64) by
ptitSeb and the Box64 contributors. See the [upstream acknowledgments](https://github.com/ptitSeb/box64/blob/fb3842afef3ea9c7ddf575cd371dde7c21bda798/README.md#final-word),
[build guide](docs/COMPILE.md), [Wine guide](docs/WINE.md) and
[changelog](docs/CHANGELOG.md). The Box64 logo and icon are by @grayduck.

Copyright (c) 2020 ptitSeb. Released under the [MIT License](LICENSE).
