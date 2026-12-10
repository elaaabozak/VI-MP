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
