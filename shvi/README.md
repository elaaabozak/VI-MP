# ScriptHookVI (vendored)

This is the script hook core from **[nanoeray/ScriptHookVI](https://github.com/nanoeray/ScriptHookVI)**
(commit 21fdb32, v0.8.1), MIT License: see [LICENSE](LICENSE). Copyright (c) 2026 nanoeray and
ScriptHookVI contributors.

Only `src/core.cpp`, `src/scan.h` and `sdk/main.h` are taken. The trainer, the proxies and the
tools are left out.

VI-MP's only change: the title module is also found under VI-SP's name (`vi-sp-image-*.dll`), so
the hook works with VI-SP.

In VI-MP the file is built as `ScriptHookVI.dll`, from the same source. Only `VI-MP Game.exe` loads
it, from `Content\bin\mp\`. Solo play (`VI-SP.exe`) never loads it. VI-MP's own mod is
`Content\bin\mp\mods\VI-MP\VI-MP.asi` (`../plugin`).
