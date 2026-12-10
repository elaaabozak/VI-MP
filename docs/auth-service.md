# VI-MP central auth service (Discord sign-in)

## How it works
1. A player joins a server that has `discord_required = 1`.
2. The server answers `NEEDAUTH` with the Discord client id, the redirect address, `auth_service`
   and a random nonce.
3. VI-MP opens Discord's authorize page. Discord sends the player back to
   `127.0.0.1:53134/callback` with a code.
4. VI-MP sends the code and the nonce to `<auth_service>/ticket`. The auth service, the only
   place that holds the secret, asks Discord who the player is. It answers with a ticket:
   random, single use, valid 2 minutes, and bound to that nonce.
5. VI-MP gives the ticket to the server. The server checks it with `<auth_service>/verify` and
   gets back the Discord id and name.

Community servers never hold the secret. They only need `auth_service = <url>` in `server.cfg`.

## Running it today (Theveny's PC)
Any `Launch Server.exe` that has `discord.secret` beside it is also the auth service, on
`auth_port` (default 30121). The secret file must never be committed, never ship in a setup
or in VI-Update, and never be shared. It is in `.gitignore`, and `make-update.bat` does not copy
it.

## Hosting it 24/7 later (VPS)
- **A small Windows VPS is enough** (1 vCPU, 1–2 GB RAM). Run `Launch Server.exe --no-setup`
  as a service (for example with NSSM or a scheduled task at boot), with `discord.secret` beside
  it.
- **A domain name with HTTPS in front**, for example `auth.example.org`, reverse-proxied to port
  30121 by Caddy or IIS. Set `auth_service = https://auth.example.org` in the default
  `server.cfg.example`, so every server and player uses it.
- **Firewall:** open only 443 (HTTPS). Port 30121 stays local behind the proxy.
- **Keep the secret only on the VPS.** If it ever leaks, reset it in the Discord developer
  portal and replace the file.
- **Tickets are kept in memory only.** A restart just makes players sign in again.
