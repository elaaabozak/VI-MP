<img width="2559" height="1439" alt="Screenshot 2026-12-10 193511" src="https://github.com/user-attachments/assets/f4cecb67-afe5-46e3-9786-7eba5c79ed90" />



# VI-MP

**Unofficial fan project. Not affiliated with, endorsed by or connected to Rockstar Games or Take-Two Interactive.** No game files here.

Multiplayer for [VI-SP](https://github.com/elaaabozak/VI-SP) (*in development*). Source code only: downloads and releases are on the VI-SP repository. Discord: https://discord.gg/RwxdJ8BHn7

[English](#english) · [Français](#français)

## English

- `server/` — the dedicated server, `Launch Server.exe`: TCP port 30120, player list, chat, password, listed or hidden. On first run it asks a few questions (name, players, password, port...) and writes `server.cfg` next to it (see `server/server.cfg.example`). Resources go in `resources\` with `ensure <name>` lines. `discord.secret` (one line, your Discord app's secret) stays on the server PC, never in a repository.
- `client/` — the VI-MP client (server browser, lobby with players and chat, join `password@ip:port`, host, Discord login). It is part of the VI Launcher program and is built by the VI-SP repository, which includes this repository as `vi-mp/`.

Build the server alone: Visual Studio 2022, then `cmake -S . -B build` and `cmake --build build --config Release`.

Not there yet: players seeing each other in the game.

## Français

- `server/` — le serveur dédié, `Launch Server.exe` : port TCP 30120, liste des joueurs, chat, mot de passe, serveur listé ou caché. Au premier lancement il pose quelques questions (nom, joueurs, mot de passe, port...) et écrit `server.cfg` à côté (voir `server/server.cfg.example`). Les ressources vont dans `resources\` avec des lignes `ensure <nom>`. `discord.secret` (une ligne, le secret de ton appli Discord) reste sur le PC du serveur, jamais dans un dépôt.
- `client/` — le client VI-MP (liste des serveurs, salon avec joueurs et chat, rejoindre `motdepasse@ip:port`, héberger, connexion Discord). Il fait partie du programme VI Launcher et se compile depuis le dépôt VI-SP, qui inclut ce dépôt dans `vi-mp/`.

Compiler le serveur seul : Visual Studio 2022, puis `cmake -S . -B build` et `cmake --build build --config Release`.

Pas encore là : les joueurs qui se voient dans le jeu.

## License

GNU GPL v3 or later (`LICENSE`).
