# VI-MP: Discord sign-in and the server list

## Discord: knowing who plays (bans)
No secret and no bot anywhere.

1. VI-MP starts with its "Initialisation" screen. It opens Discord's authorize page for VI-MP's
   Discord app (`response_type=token`, scope `identify`: Discord's implicit grant, made for programs
   on a PC that cannot keep a secret). Discord sends the browser back to
   `http://127.0.0.1:53134/callback` with an access token, which VI-MP catches. VI-MP reads the
   player's id, name and picture (`/api/users/@me`) and keeps the token (about 7 days), then
   asks again. Without Discord, VI-MP goes no further.
2. Joining a server: the server sends `NEEDDISCORD`, VI-MP answers `DISCORD <token>`. The server
   asks Discord whose token it is (`GET /api/oauth2/@me`), only accepts tokens made for VI-MP's app,
   then knows the player's Discord id.
3. Bans: `bans.txt` beside `Launch Server.exe`, one line per ban:
   `<discord id> <tab> <name> <tab> <reason> <tab> <ip> <tab> <pc 1> <tab> <pc 2>`.
   Console: `ban <player id | discord id> [reason]` (a connected player: their Discord id, IP and
   PC together), `unban <discord id | ip>`, `bans`. A player is refused when any one of them matches
   (a new Discord account on the same PC, or the same IP, is still refused).
   - The PC: before `DISCORD`, VI-MP sends `HWID <pc 1> <pc 2>`: SHA-256 of the motherboard's id
     (SMBIOS system UUID, the same after Windows is installed again) and of Windows' install id
     (MachineGuid), each mixed with the server's salt (`server.id`, sent with `NEEDDISCORD`). The
     same PC gives other hashes on another server: servers cannot follow a player across servers.
   - A MAC address never crosses the Internet: no server can see it.
   - Home IPs change sometimes: `unban` lifts the whole line.

Limit: the token only reads the player's public Discord profile, but a server could reuse a
player's token on another VI-MP server for a few days (impersonating them there). It cannot touch
the Discord account itself.

The Discord app (developer portal) needs the redirect `http://127.0.0.1:53134/callback`.

## The server list (like FiveM)
- The master list is any `Launch Server.exe` with `master = 1` in `server.cfg` (TCP `master_port`,
  default 30110). No secret: it only lists servers.
- A public server (`public = 1`) sends `POST <master_list>/heartbeat` (`port=<port>`) every
  minute. The master connects back to the sender's address on that port and asks `INFO`. Only a
  server that answers is listed; one silent for 3 minutes is dropped. The server's console says
  whether it is in the list (or why not: port closed...).
- VI-MP downloads `GET <master_list>/list`: one line per server,
  `S <address> <name> <mode> <players> <max> <open|password>`, then asks each server `INFO` itself
  (live players and ping).
- For now the master list is the VI team's PC for tests (`master_list` default
  `http://127.0.0.1:30110`). To open it to everyone: a fixed address (public IP with port 30110 open,
  or a small always-on machine), then that address as the default in `server.cfg.example` and VI-MP.

## Friends
Kept on the player's PC (`friends.json` beside VI-MP.exe), by Discord id. A friend is added from a
server's lobby. `INFO` lists the Discord ids of a server's players, so VI-MP shows a friend online,
and where, when that server is in its list.
