# Wine patches for Box64 on macOS

[Wine 11.23](wine-11.23/series) adds the native ARM64 Wine support used by
Box64EC and WowBox64 on Apple Silicon. Box64EC runs x86-64 Windows code
through ARM64EC. WowBox64 runs 32-bit Windows code through WoW64.

## Apply and build Wine 11.23

Use a clean Wine 11.23 source tree and set `WINE_SRC` to its absolute path.
Run this from the root of the Box64 repository. The build uses the macOS 27 SDK,
Apple Clang and LLVM-MinGW. Put LLVM-MinGW's `bin` directory on `PATH`.

```sh
patch_dir="$PWD/patches/wine-11.23"
(
  set -e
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

The Wine series also includes an ARM64EC fallback for packed critical sections.
It avoids native unaligned atomic instructions when a Windows application embeds
`RTL_CRITICAL_SECTION` in a packed object. The focused x86-64 probe passed with
4 KiB and 16 KiB host pages, including fault cleanup and re-entry. The change is
limited to ARM64EC and does not alter the x86 WoW64 or Linux Box64 paths.

The patches are distributed under the licenses of the affected Wine source files.
