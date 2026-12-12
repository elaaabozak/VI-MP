# VI-MP server resources

A resource is a folder here (beside `Launch Server.exe`, in `resources\`) with an `fxmanifest.lua`.
Start it with a line `ensure <folder>` in `server.cfg`, or type `start <folder>` in the server console.
Scripts are **Lua 5.4**, with the usual server functions of multiplayer mods (events, commands, players). Each resource runs on its own.

```lua
-- fxmanifest.lua
fx_version 'cerulean'
game 'gta6'
shared_script 'config.lua'
server_scripts { 'server/*.lua' }
client_scripts { 'client/*.lua' } -- sent to every player and run in their game
dependency 'VI-MPServer'      -- started first
```

`server/*.lua` takes every matching file of that folder, in name order. `__resource.lua` is also read.
`client_script` files (and the `shared_script` files, when the resource has client scripts) are sent to each player when they enter the game, and run there by VI-MP.asi. See *Client scripts* below.

## Functions

| | |
|---|---|
| Events | `AddEventHandler(name, fn)`, `RemoveEventHandler(data)`, `RegisterNetEvent(name[, fn])`, `TriggerEvent(name, ...)`, `CancelEvent()`, `WasEventCanceled()`, the global `source` |
| To players | `TriggerClientEvent(name, target, ...)` (target: a player id, or -1 for all). `chat:addMessage` with `{ args = { author, text } }` and `chatMessage` (author, color, text) show in the players' chat |
| Commands | `RegisterCommand(name, function(source, args, rawCommand) end, restricted)`: `/name` in the chat; `restricted = true`: from the server console only (source 0). `ExecuteCommand(line)` |
| Players | `GetPlayers()`, `GetPlayerName(id)`, `GetPlayerIdentifiers(id)` (`discord:...`, `ip:...`), `GetPlayerIdentifier(id, i)`, `GetPlayerIdentifierByType(id, 'discord')`, `GetNumPlayerIdentifiers(id)`, `GetPlayerEndpoint(id)`, `GetPlayerPing(id)` (0 for now), `GetNumPlayerIndices()`, `GetPlayerFromIndex(i)`, `DropPlayer(id, reason)` |
| VI-MP | `GetPlayerPosition(id)` → x, y, z while the player is in the game (nothing in the lobby) |
| Threads | `CreateThread(fn)`, `Wait(ms)` (in a thread or a handler), `SetTimeout(ms, fn)`, `GetGameTimer()`, `Citizen.CreateThread / Wait / SetTimeout / Trace` |
| Data | `json.encode(value)`, `json.decode(text)`, `LoadResourceImage(resource, file[, maxHeight])` → pixels, width, height (at most 1024 x 1024) (a .png / .jpg for the games' `SetOverlayImage`), `LoadResourceFile(resource, file)`, `SaveResourceFile(resource, file, data[, length])` (only inside that resource's folder) |
| Settings | `GetConvar(name, default)`, `GetConvarInt(name, default)`: `set <name> <value>` lines in `server.cfg`; also `sv_hostname`, `sv_maxclients`, `sv_projectDesc`, `gametype` |
| Resources | `GetCurrentResourceName()`, `GetResourcePath(name)`, `GetResourceState(name)`, `StartResource(name)`, `StopResource(name)` |
| Lua | the standard libraries; `print` writes to the server console and `server.log` with the resource's name; `require` finds modules in the resource's folder |

## Events the server raises

| Event | Arguments | |
|---|---|---|
| `playerConnecting` | `name, setKickReason, deferrals` | `source` is the new player's id. `setKickReason('...')` or `CancelEvent()` refuses them. `deferrals.done('reason')` refuses too; `defer` / `update` do nothing (players are not held) |
| `playerJoining` | | the player is in (`source`) |
| `playerDropped` | `reason` | |
| `chatMessage` | `source, name, message` | `CancelEvent()`: the message is not sent |
| `VI-MP:playerHit` | `victim, weaponSpec, damage` | `source` (the shooter) hurt `victim`; `weaponSpec`: the weapon spec's hash as `"%08X"` text (`"00000000"`: unarmed or unknown), `damage`: the game's. `SetHitDamage(n)` sets the damage (0..100 of VI-MP's health), `CancelEvent()` stops the hit |
| `onResourceStart` / `onServerResourceStart` | `resourceName` | to every resource, after one starts |
| `onResourceStop` / `onServerResourceStop` | `resourceName` | before one stops |

A client's `TriggerServerEvent(name, ...)` only reaches the handlers of events the server registered with `RegisterNetEvent(name)`; `source` is that player's id.

Not yet: `exports`, state bags, entities on the server.

## Client scripts

Client scripts run in each player's game (Lua 5.4, one Lua state per resource). They start when the player
enters the world, and again when the resource is restarted on the server. `print` writes to
`Content\bin\mp\mods\ScriptHookVI\ScriptHookVI.log`.

For safety they only get the `base`, `coroutine`, `table`, `string`, `math` and `utf8` libraries:
no `io`, `os`, `package`, `debug`, `dofile`, `loadfile`, and `load` takes text only.

| | |
|---|---|
| Events | `AddEventHandler`, `RemoveEventHandler`, `RegisterNetEvent(name[, fn])` (needed to receive the server's `TriggerClientEvent`), `TriggerEvent(name, ...)` (this player's resources), `TriggerServerEvent(name, ...)`, the global `source` (65535 in a server event) |
| Threads | `CreateThread(fn)`, `Wait(ms)` (`Wait(0)` = next frame), `SetTimeout(ms, fn)`, `GetGameTimer()`, `Citizen.*` |
| Natives | `Citizen.InvokeNative(hash, args..., Citizen.ResultAsInteger())` (also `ResultAsFloat`, `ResultAsVector`, `ResultAsEntity`, `ResultAsLong`, `ResultAsString`, `ResultAsBool`). Hashes: 64-bit native hashes (`0x...`). Arguments: numbers, booleans, strings, entities, vectors. A wrong hash or wrong arguments return nothing instead of crashing |
| Player | `PlayerPedId()`, `PlayerId()`, `GetPlayerPed(-1)`, `GetPlayerServerId(PlayerId())`, `GetActivePlayers()`, `GetPlayerName(PlayerId())` |
| Entities | `GetEntityCoords(e)` → `vector3`, `SetEntityCoords(e, x, y, z)`, `SetEntityCoordsNoOffset`, `Get/SetEntityHeading` (radians in this game), `Get/SetEntityHealth`, `GetEntityModel`, `DoesEntityExist`, `GetVehiclePedIsIn(ped)`, `KeepEntity(e)` (VI-MP's world cleanup leaves this entity alone: call it for peds or cars your script creates) |
| Data | `vector3(x, y, z)` / `vec3` (with `+ - * /`, `#v` = length, `.x .y .z`), `json.encode`, `json.decode`, `GetHashKey(name)`, `GetCurrentResourceName()` |
| Screen | `SetOverlayText(id, text, x, y[, { color = { r, g, b }, alpha, size, background, width }])`: text over the game until `RemoveOverlayText(id)` (or the resource stops). `x, y, width`: 0..1 of the game's window; `size`: pixels at 1080p (default 18); `background` 0..255: a dark box behind; `^0`..`^9` in the text change the colour. More options: `backgroundColor`, `backgroundColor2` (a left-to-right gradient), `radius` (rounded corners), `accent = { r, g, b }` (a bar on the left), `height`, `align = 'center' / 'right'`, `font = 'title'`, `layer` (higher draws on top). `SetOverlayRect(id, x, y, w, h[, options])`: a box alone. `GetActiveScreenResolution()` → width, height. The overlay never takes the focus: it follows the game window, also when the mouse is on another screen |
| Text input | `OpenTextInput({ prompt, maxLength, x, y, width, size }, function(text) end)`: a line typed by the player (the game's controls are off while it is open; Enter: `text`, Esc: `nil`; Ctrl+V pastes; Up / Down: the lines sent before). False if one is already open. `CloseTextInput()`, `IsTextInputOpen()` |
| Menus | `SetKeyboardCapture(true)`: the keys go to the event `onKeyDown(key)` (`UP`, `RETURN`, `ESCAPE`, `A`...) instead of the game, until `SetKeyboardCapture(false)`; held arrows repeat. `SetOverlayImage(id, pixels, width, height, x, y[, { height, alpha, align = 'right', layer }])`: a picture from the server's `LoadResourceImage`; `SetOverlayImageView(id, x, y, height, sx, sy, sw, sh)`: moves it and shows only that part of it (zoom, a map) |
| Game | `GetVehicleList()`, `GetWeaponList()` → `{ { spec, label }, ... }`, `IsVehicleSpawnSupported()`, `SpawnVehicle(spec or model name)` (in front of the player, seen by all), `GiveWeapon(spec[, ammo])` → true or false, why, `SetPlayerCharacter('female' / 'male' / 'default')`, `GetLastAttacker()` → server id, ms ago, `RemoveBlip(handle)`, `SetGamePauseMenu(on)` / `IsGamePauseMenuOn()` (false: the game's pause menu and map stay closed, Esc opens VI-MP's own: Resume, Map, Disconnect, Quit; its Map raises the event `VI-MPMaps:open`), `QuitGame()`, `Disconnect()` (back to VI-MP's server list), `GetPlayerMapPositions()` → `{ { id, name, x, y, z, heading, me }, ... }` (every player, also far ones), `AddBlipForCoord(x, y, z[, { sprite = 'BLIP_...', scale }])` → handle or nil (experimental), `DisplayRadar(on)` / `IsRadarDisplayed()` (the minimap), `GetEntityMaxHealth(e)`, `IsWorldReady()` (the world is loaded), `SetRespawnPoint(x, y, z, heading)` (where the player comes back after a death; `SetRespawnPoint(false)`: the game's own), `GetOwnHealth()` → 0..100 (VI-MP's health, `server_health=1` in `VI-MP.ini`: the game's damage is off, hits from players come through the server; nil when off), `SetOwnHealth(hp)` (0 kills), `SetServerHealth(on)`. Event `VI-MP:hurt` (attacker, damage, health left) |
| Commands | `RegisterCommand(name, function(source, args, raw) end)` (in this game), `ExecuteCommand(line)` → true if a client command ran, `RegisterKeyMapping(command, description, 'keyboard', key)`: the key (`T`, `F7`, `RETURN`, `GRAVE`, ...) runs the command |

| Event | Arguments | |
|---|---|---|
| `onClientResourceStart` | `resourceName` | after a resource's scripts ran |
| `onClientResourceStop` | `resourceName` | before it stops |

```lua
-- client/main.lua
RegisterNetEvent('hello:welcome', function(text)
    print('server says: ' .. text)
end)

AddEventHandler('onClientResourceStart', function(res)
    if res ~= GetCurrentResourceName() then return end
    local pos = GetEntityCoords(PlayerPedId())
    TriggerServerEvent('hello:here', pos.x, pos.y, pos.z)
end)
```

```lua
-- server/main.lua
RegisterNetEvent('hello:here', function(x, y, z)
    print(('%s is at %.1f %.1f %.1f'):format(GetPlayerName(source), x, y, z))
    TriggerClientEvent('hello:welcome', source, 'hi ' .. GetPlayerName(source))
end)
```

## The chat (`ensure VI-MPChat`)

The `VI-MPChat` resource is the text chat in the game: **T** opens the input line (`Config.OpenKey` in
`VI-MPChat\config.lua`), Enter sends, Esc cancels. The lines fade after 15 seconds. What players type in the game
goes through the server like the lobby's chat: `/name ...` runs a `RegisterCommand` (a client command of the
same name first), the rest raises `chatMessage` (`CancelEvent()` stops it) and goes to everyone, in the game
and in the lobby. Scripts show a line with `TriggerClientEvent('chat:addMessage', target, { args = { 'Author', 'text' } })`
(or `chatMessage`, `chat:clear`). Console: `clearchat`. `/clearchat` in the game empties your own chat.

## The other resources

| Resource | |
|---|---|
| `VI-MPServer` | welcome message, `/players`, `/me`, `/roll`, `/pos`, console `announce` |
| `VI-MPFreeroam` | at every spawn and respawn a menu: character (woman / man), a vehicle, a weapon, then PLAY (and the spawn point, with `VI-MPSpawn`). **F3** opens it again. Other players show on the map. Lists and keys in `config.lua` |
| `VI-MPSpawn` | where players appear: one or several points in `config.lua` (`Config.Spawns`). With several, the `VI-MPFreeroam` menu lets the player pick one (else a random one) |
| `VI-MPHealth` | a health bar (full health at each spawn), and "X killed Y (63% health left)" in the chat; `/stats [id]`: kills and deaths; console `heal <id> [hp]` |
| `VI-MPWeapons` | the damage of each weapon on players (`Config.Kinds` by kind, `Config.Weapons` by spec name, `Config.Multiplier`), like FiveM's weapon damage resources. Needs VI-MP's server health |
| `VI-MPBlips` | the server's own icons on the map (`Config.Blips`), and the minimap on or off (`Config.Minimap`). Experimental |
| `VI-MPMaps` | the server's own map (**M**) with the players and the `VI-MPBlips` icons, instead of the game's pause map. Needs a `map.jpg` of your own in its folder (see its README) |
| `VI-MPIcon` | the server's logo, small, top right. Put your own `logo.png` in its folder |

## Server console

`help`, `status`, `say <text>`, `kick <id> [reason]`, `start | stop | restart | ensure <resource>`,
`resources`, `quit`, and every command the resources register.
