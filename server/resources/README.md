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
dependency 'basic'            -- started first
```

`server/*.lua` takes every matching file of that folder, in name order. `__resource.lua` is also read.
Client scripts (`client_script`) are not run yet: VI-MP's game side has no Lua yet.

## Functions

| | |
|---|---|
| Events | `AddEventHandler(name, fn)`, `RemoveEventHandler(data)`, `RegisterNetEvent(name[, fn])`, `TriggerEvent(name, ...)`, `CancelEvent()`, `WasEventCanceled()`, the global `source` |
| To players | `TriggerClientEvent(name, target, ...)` (target: a player id, or -1 for all). `chat:addMessage` with `{ args = { author, text } }` and `chatMessage` (author, color, text) show in the players' chat |
| Commands | `RegisterCommand(name, function(source, args, rawCommand) end, restricted)`: `/name` in the chat; `restricted = true`: from the server console only (source 0). `ExecuteCommand(line)` |
| Players | `GetPlayers()`, `GetPlayerName(id)`, `GetPlayerIdentifiers(id)` (`discord:...`, `ip:...`), `GetPlayerIdentifier(id, i)`, `GetPlayerIdentifierByType(id, 'discord')`, `GetNumPlayerIdentifiers(id)`, `GetPlayerEndpoint(id)`, `GetPlayerPing(id)` (0 for now), `GetNumPlayerIndices()`, `GetPlayerFromIndex(i)`, `DropPlayer(id, reason)` |
| VI-MP | `GetPlayerPosition(id)` → x, y, z while the player is in the game (nothing in the lobby) |
| Threads | `CreateThread(fn)`, `Wait(ms)` (in a thread or a handler), `SetTimeout(ms, fn)`, `GetGameTimer()`, `Citizen.CreateThread / Wait / SetTimeout / Trace` |
| Data | `json.encode(value)`, `json.decode(text)`, `LoadResourceFile(resource, file)`, `SaveResourceFile(resource, file, data[, length])` (only inside that resource's folder) |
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
| `onResourceStart` / `onServerResourceStart` | `resourceName` | to every resource, after one starts |
| `onResourceStop` / `onServerResourceStop` | `resourceName` | before one stops |

Not yet: `exports`, client scripts, state bags, entities on the server.

## Server console

`help`, `status`, `say <text>`, `kick <id> [reason]`, `start | stop | restart | ensure <resource>`,
`resources`, `quit`, and every command the resources register.
