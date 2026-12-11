

<img width="1205" height="600" alt="Screenshot 2026-12-11 012623" src="https://github.com/user-attachments/assets/1508dc4f-4a6b-4a58-be1a-66da587e5951" />


# VI-MP

**Unofficial fan project. Not affiliated with, endorsed by or connected to Rockstar Games or Take-Two Interactive.** No game files here.

Multiplayer for [VI-SP](https://github.com/elaaabozak/VI-SP) (*in development*). Source code only: downloads and releases are on the VI-SP repository. Discord: https://discord.gg/RwxdJ8BHn7

[English](#english) · [Français](#français)

<img width="2559" height="1439" alt="Screenshot 2026-12-11 061158" src="https://github.com/user-attachments/assets/5a021a98-cdd6-40b4-8e19-b565019efdc2" />
<img width="2558" height="1439" alt="Screenshot 2026-12-11 061223" src="https://github.com/user-attachments/assets/257b83f8-f333-49cb-a29c-b456e81c3b2c" />
<img width="2559" height="1439" alt="Screenshot 2026-12-11 061154" src="https://github.com/user-attachments/assets/6757aaea-945a-4240-bab2-47571d44c772" />
<img width="2559" height="1439" alt="Screenshot 2026-12-11 061149" src="https://github.com/user-attachments/assets/a68b9ff6-c4a7-4842-8a74-825c3927d11b" />
<img width="1906" height="1075" alt="Screenshot 2026-12-11 013950" src="https://github.com/user-attachments/assets/8e5ffae3-8b5c-416f-b1d6-91642d90b9f0" />


## English

- `server/` — the dedicated server, `Launch Server.exe`: TCP port 30120, player list, chat, password, listed or hidden. On first run it asks a few questions (name, players, password, port...) and writes `server.cfg` next to it (see `server/server.cfg.example`). Resources go in `resources\` with `ensure <name>` lines. Players are identified by Discord (no secret, no bot: each server asks Discord itself); `bans.txt` and the console's `ban` keep banned players out. Public servers show in the master server list (`docs/discord-and-server-list.md`).
- `client/` — the VI-MP client (server browser, lobby with players and chat, join `password@ip:port`, host, Discord login). It is part of the VI Launcher program and is built by the VI-SP repository, which includes this repository as `vi-mp/`.

Build the server alone: Visual Studio 2022, then `cmake -S . -B build` and `cmake --build build --config Release`.

## Français

- `server/` — le serveur dédié, `Launch Server.exe` : port TCP 30120, liste des joueurs, chat, mot de passe, serveur listé ou caché. Au premier lancement il pose quelques questions (nom, joueurs, mot de passe, port...) et écrit `server.cfg` à côté (voir `server/server.cfg.example`). Les ressources vont dans `resources\` avec des lignes `ensure <nom>`. Les joueurs sont identifiés par Discord (pas de secret, pas de bot : chaque serveur demande lui-même à Discord) ; `bans.txt` et la commande `ban` de la console bloquent les joueurs bannis. Les serveurs publics apparaissent dans la liste maître (`docs/discord-and-server-list.md`).
- `client/` — le client VI-MP (liste des serveurs, salon avec joueurs et chat, rejoindre `motdepasse@ip:port`, héberger, connexion Discord). Il fait partie du programme VI Launcher et se compile depuis le dépôt VI-SP, qui inclut ce dépôt dans `vi-mp/`.

Compiler le serveur seul : Visual Studio 2022, puis `cmake -S . -B build` et `cmake --build build --config Release`.

## License

GNU GPL v3 or later (`LICENSE`).


