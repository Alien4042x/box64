# Wine 12.0-rc2 patches for Box64 on macOS

The [14 patches](wine-12.0-rc2/series) set up native ARM64 Wine with
Box64EC for x86-64 and WowBox64 for 32-bit x86. They cover Darwin loader
and memory handling, ARM64EC and WoW64 compatibility, and the default
provider registry entries. The series also includes Wine build fixes for
macOS. Graphics and launcher policies are outside its scope.

The [packed critical section patch](wine-12.0-rc2/arm64ec/0003-arm64ec-packed-critical-section.patch)
avoids unaligned atomic operations on `RTL_CRITICAL_SECTION` inside packed
objects. It covers ARM64EC and the i386 ntdll used by WowBox64.

The [memory exit thunk patch](wine-12.0-rc2/arm64ec/0004-arm64ec-memory-exit-thunks.patch)
supplies the ARM64EC to x64 calls for `memcpy`, `memmove`, and `memset` in
Wine DLLs linked with `winecrt0`.

Keep the Windows and Unix ntdll modules and wineserver from the same
build together. This series uses Wine server protocol 993.

## Apply and build

Set `WINE_SRC` to a clean Wine 12.0-rc2 source directory.
Run the following commands from the root of the Box64 repository.
Install Apple Clang, the macOS 27 SDK, LLVM-MinGW, Bison 3 and Flex.
Put LLVM-MinGW and the newer Bison and Flex ahead of the system tools on `PATH`.

```sh
patch_dir="$PWD/patches/wine-12.0-rc2"
(
  set -e
  test "$(cat "$WINE_SRC/VERSION")" = "Wine version 12.0-rc2"
  while IFS= read -r patch; do
    case "$patch" in ''|'#'*) continue ;; esac
    git -C "$WINE_SRC" apply "$patch_dir/$patch"
  done < "$patch_dir/series"
)
```

Configure Wine from a separate build directory. Set `WINE_INSTALL` to the
install prefix and build the four Windows architectures used by the CPU
providers. On stock macOS, set `WINE_SIGN_IDENTITY` and `WINE_PROFILE` to a
signing identity and its matching provisioning profile for Wine's ARM64 loader.

```sh
export MACOSX_DEPLOYMENT_TARGET=27.0
"$WINE_SRC/configure" --prefix="$WINE_INSTALL" \
  --enable-arm-early-reserve \
  --enable-archs=aarch64,arm64ec,i386,x86_64 \
  --disable-tests --without-x --without-wayland \
  CC=/usr/bin/clang CXX=/usr/bin/clang++ \
  CODESIGN_IDENTITY="$WINE_SIGN_IDENTITY" PROVISIONING_PROFILE="$WINE_PROFILE" \
  CFLAGS='-arch arm64 -O2 -ffixed-x24 -D__WINE_DARWIN_CUSTOM_X18' \
  CXXFLAGS='-arch arm64 -O2 -ffixed-x24 -D__WINE_DARWIN_CUSTOM_X18'
make
make install
```

The installed runtime needs code signing appropriate for the macOS launch
policy on the target machine. Build the CPU providers with the
[Darwin build instructions](../README.md#build) and copy all three outputs
into the Wine install. New Wine prefixes select
`box64ec.dll` for x86-64 and `wowbox64.dll` for x86. Keep existing prefixes on
their current providers unless you change their settings explicitly.

The patches are distributed under the licenses of the affected Wine source files.
