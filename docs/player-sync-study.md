# Seeing other players in game: feasibility (2026-12-10)

A read-only study. Nothing here is built yet.

## Reference project: Geckomacabre/vimp

- **License:** GPL-3.0-or-later. This is declared in its `Cargo.toml` (workspace) and its README.
  GitHub detects no LICENSE file. VI-MP is also GPL-3.0-or-later, so code can be reused if the
  credit is kept and our sources stay public.
- **Shape:** a Rust workspace:
  - `vimp-proto`: messages and codec
  - `vimp-net`: UDP with reliable and sequenced channels, fragmentation, and NAT punch
  - `vimp-server`
  - `vimp-script`: Lua 5.4 resources in the FiveM style
  - `vimp-asi`: the in-game client, a Script Hook VI plugin
  - `vimp-launcher`
- **How players are synced:**
  - Each game sends its ped's state 20 times a second.
  - Other players are drawn 100 ms in the past from an interpolation buffer.
  - The copies are moved with the game's own walk, run, sprint and jump tasks, and with the
    game's enter and leave car tasks. A copy is teleported only when it is far behind.
  - Cars: the owner sends position, rotation, velocity, steering and pedals. Copies follow with
    a blender like GTA V's.
  - Clothes and weapons are read and applied with game natives.
  - Their own status table marks walking, driving, cars, clothes and weapons as "seen working".
- **What it depends on:** all of this runs through game natives called from a Script Hook VI
  layer (`shvi_api` ABI 1.8: `native_init`, `native_push64`, `native_call`, `script_register`,
  `tick_register` …). That layer lives in a larp build shipped in the vimp pack
  (`larp-hle/src/shvi`, enabled with `LARP_SHVI=1`), plus a separate `shvi-base` component.

## Where VI-SP stands

- VI-SP (from larpcity) has **no Script Hook VI layer**. It has no `shvi` module and no way to
  call game natives from a plugin.
- The public `larpcity/larp` main branch has none either (checked on 2026-12-10).
- VI-SP can already load `.asi` and `.dll` files from `mods\`. Without the native API, a plugin
  can do nothing in the game world.

## Options

1. **Add a Script Hook VI–compatible layer to VI-SP (recommended).**
   - Use the same ABI that vimp's `ffi.rs` describes, so `vimp.asi`, VI Menu and other
     plugins run unchanged.
   - Then VI-MP gets player sync by loading vimp's plugin, or by a GPL fork of it inside VI-MP.
   - This is the biggest piece of work: finding the game's native table and script threads in
     the HLE layer. Start from larp's own `shvi` source if its authors publish it (the GPL
     requires the source for the larp binaries they ship; ask them).
2. **Write our own native bridge just for VI-MP.** Same hard part, and no plugin compatibility.
   Not worth it.
3. **Players outside the game only** (what VI-MP does today: list, lobby, chat). No game
   changes needed.

## Next steps if we go with option 1

1. Ask the vimp and larp authors whether the larp `shvi` source is public, and under which
   license. Credit them in THIRD-PARTY.txt.
2. In VI-SP, start with a test: call one harmless native (for example, read the player's
   position) and log it.
3. Expose the `shvi_api` table and load `vimp.asi` from `mods\`.
4. Map VI-MP's sign-in and server list to vimp's UDP server, or run both: VI-MP for the lobby
   and Discord, and vimp for in-game sync.

## Update: more references (2026-12-10)

Read-only reading of the GitHub sources. No release binary was downloaded or run.

| | vimp (Geckomacabre) | Kerosene Multi (Satanas1275) | 4PlayersCoop (vyksav) | ScriptHookVI (nanoeray) |
|---|---|---|---|---|
| What it is | Online multiplayer, FiveM style | Online co-op (lobbies) | **Local** co-op on one PC: 2–4 pads, shared camera; online only by streaming the screen with Parsec | A script hook (native calls, script fibers, `.asi` mods): no multiplayer by itself |
| License | GPL-3.0-or-later | **CC BY-NC-SA 4.0**: non-commercial, share-alike, **not GPL-compatible**; read the design, do not copy the code | **No license**: all rights reserved, read only | **MIT**: can be used and modified with credit |
| Runs on | larp with its built-in Script Hook VI (`LARP_SHVI=1`, a larp build shipped in their pack) | ViceHook (`ViceHook.dll`) under the VIctory emulator | larp 1.2.4 + Script Hook VI (`shvi_core.dll`, binary only) + their own `larp-coop.exe` | larp (through `winmm.dll` beside the runner) or darner |
| Network | Own UDP server, NAT punch, Lua resources | Third-party ROCKNITE relay nodes (no own server) | None | — |
| Players | Walk, drive, clothes, weapons "seen working" | Position at 20 Hz with interpolation, walk tasks, cars recreated and placed; host's clock, weather and police; host's nearby peds and traffic | Clones in the same game | — |
| Game build | 1.0.2.1 (b99f876b, ours) | "America" on VIctory | 1.0.2.1 (ours) | Xbox title build 930.048.020; natives found at run time, a few fixed addresses only for that build |

### What this changes

- All of them call the game's own natives from a script thread. None of them does anything VI-SP
  could do without a script hook.
- **nanoeray/ScriptHookVI is the missing piece, in source and under MIT.** It loads through a
  `winmm.dll` proxy, and VI-SP already loads a `winmm.dll` beside VI-SP.exe. It finds the native table
  in the title's code at run time. Two things to adapt:
  1. It waits for a module named `larp-image-*.dll`. VI-SP names it `vi-sp-image-*.dll`.
  2. Its fixed addresses target build 930.048.020, so we need to check whether that build is our
     1.0.2.1. Vehicle spawn and giving weapons depend on them; native calls do not.
- Antivirus: it detours one native and uses one-shot breakpoints to find natives. It must stay an
  opt-in part of VI-MP only (never in solo VI-SP), signed and documented.

### Recommended path (fastest)

1. Build nanoeray/ScriptHookVI from source (MIT, credited in THIRD-PARTY.txt). Make it accept
   `vi-sp-image-*.dll` and load it only in `VI-MP Game.exe`.
2. First test: log the player's position from a tiny `.asi`.
3. Write VI-MP's own sync plugin (GPL, ours):
   - It talks to our Launch Server, which already handles Discord, the server list and chat.
   - It follows vimp's proven design: 20 Hz state, a 100 ms interpolation buffer, game walk tasks,
     cars that follow the owner. vimp's code is GPL, so it can be adapted where its SHVI API matches.
   - Kerosene is only a design reference: its license forbids copying the code into a GPL project.
4. Start with walking and position, then cars, then clock and weather from the host. Add clothes,
   weapons and NPCs later.

4PlayersCoop is a different product (one PC, several pads). It is not a base for online play.
