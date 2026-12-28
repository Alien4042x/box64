# Choosing an x64 translator in Hedera

Hedera's Wine reads the optional `WINE_X64_PROCESS_TRANSLATOR` key from the Box64 profile
when each x64 Windows process starts. Put shared rules in
`~/Library/Application Support/Box64/box64rc`. For rules specific to one Wine
prefix, use `%USERPROFILE%\.box64rc` inside that prefix.

For example, add this section to run Steam WebHelper with Box64EC.

```ini
[steamwebhelper.exe]
WINE_X64_PROCESS_TRANSLATOR=box64
```

Use `box64` for Box64EC and `apple` for Apple CrossArchitecture. If no rule
matches, Wine uses the launch default or the prefix registry. Existing
`WINE_X64_APPLE=yes/no` rules still work. In a section with both keys, a valid
`WINE_X64_PROCESS_TRANSLATOR` value wins. Restart the
affected executable after editing the file. A game launched by Steam makes
its own choice based on the game's executable. Graphics settings and
32-bit translation are independent.

The Darwin Box64 providers skip both Wine selector keys and still apply any
`BOX64_*` tuning in the same section. A selector-only section preserves
existing Box64 tuning.
