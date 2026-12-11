<img width="1205" height="600" alt="Screenshot 2026-12-11 012623" src="https://github.com/user-attachments/assets/1508dc4f-4a6b-4a58-be1a-66da587e5951" />

# VI-MP

**Unofficial fan project. Not affiliated with, endorsed by or connected to Rockstar Games or Take-Two Interactive.** No game files here.

Multiplayer for [VI-AIO](https://github.com/elaaabozak/VI-AIO) (*in testing*). Source code only: downloads and releases are on the VI-AIO repository.

[![Discord](https://img.shields.io/badge/Discord-Join-5865F2?logo=discord&logoColor=white)](https://discord.gg/RwxdJ8BHn7)

[English](#english) · [Français](#français)

<img width="2559" height="1439" alt="Screenshot 2026-12-11 061158" src="https://github.com/user-attachments/assets/5a021a98-cdd6-40b4-8e19-b565019efdc2" />
<img width="2558" height="1439" alt="Screenshot 2026-12-11 061223" src="https://github.com/user-attachments/assets/257b83f8-f333-49cb-a29c-b456e81c3b2c" />
<img width="2559" height="1439" alt="Screenshot 2026-12-11 061154" src="https://github.com/user-attachments/assets/6757aaea-945a-4240-bab2-47571d44c772" />
<img width="2559" height="1439" alt="Screenshot 2026-12-11 061149" src="https://github.com/user-attachments/assets/a68b9ff6-c4a7-4842-8a74-825c3927d11b" />
<img width="1906" height="1075" alt="Screenshot 2026-12-11 013950" src="https://github.com/user-attachments/assets/8e5ffae3-8b5c-416f-b1d6-91642d90b9f0" />

## English

### What's in here
| Folder | What it is |
|---|---|
| `server/` | The server, `Launch Server.exe`: TCP port 30120, players, chat, password, public or hidden, Lua resources, bans (Discord account, IP, PC), the public server list (`master = 1`). |
| `server/dedicated/` | What a dedicated machine needs (`Start Server.bat`, README): runs on any 64-bit Windows PC or Windows Server, no game needed. |
| `client/` | VI-MP's menus (Home, Profile, Servers, Friends, Settings), server browser, Discord sign-in, friends and join, server loading screens. Built into the VI-AIO launcher. |
| `plugin/` | `VI-MP.asi`, VI-MP in the game: players, vehicles, fights, world rules, admin tools (F1 / F2). |
| `shvi/` | The ScriptHookVI build VI-MP loads in the game. |

### How it works
- **Identity**: Discord sign-in in VI-MP; each server asks Discord itself who is playing (no bot, no secret).
- **Joining**: version check, server loading screen (picture, music, text, download progress), arrival point and character from `server.cfg`.
- **Sync**: each game sends its player's state (position, heading, speed, vehicle, health); the server relays it (full rate within 400 m, reduced beyond); the other games draw a copy that follows it smoothly.
- **Vehicles**: a player's vehicle is made in the other games, their copy at the wheel; left vehicles stay parked (`/clear` removes them around you).
- **Fights**: a hit on a copy goes to the server (`HIT`), which hands it to that player's game (`HURT`): their own game decides; deaths and respawns are seen by everyone.
- **World rules**: `ambient_peds` (passers-by, traffic) and `story` (missions, police) off by default, so everyone sees the same world; no money in multiplayer.
- **Safety**: servers never send native code; mods (`.asi`, `.dll`) are solo only.

### Run a server
Unzip the dedicated server, run `Start Server.bat`, edit `server.cfg` (made at the first start), restart. Open TCP 30120. Console: `help`, `status`, `kick`, `ban`, `unban`, `bans`, `start` / `stop` / `restart <resource>`.

### Build
The client and the plugin are built by the VI-AIO repository, which includes this one as `vi-mp/`. The server alone: Visual Studio 2022, then `cmake -S . -B build` and `cmake --build build --config Release`.

### Next
Shared NPCs spawned by the server, vehicle damage and passengers, weapon sync, admin menu drawn in the game, global chat.

## Français

### Contenu
| Dossier | Rôle |
|---|---|
| `server/` | Le serveur, `Launch Server.exe` : port TCP 30120, joueurs, chat, mot de passe, public ou caché, ressources Lua, bans (compte Discord, IP, PC), la liste publique des serveurs (`master = 1`). |
| `server/dedicated/` | Ce qu'il faut pour une machine dédiée (`Start Server.bat`, README) : tourne sur n'importe quel PC Windows 64 bits ou Windows Server, sans le jeu. |
| `client/` | Les menus VI-MP (Accueil, Profil, Serveurs, Amis, Paramètres), navigateur de serveurs, connexion Discord, amis et rejoindre, écrans de chargement des serveurs. Intégré au launcher VI-AIO. |
| `plugin/` | `VI-MP.asi`, VI-MP dans le jeu : joueurs, véhicules, combats, règles du monde, outils admin (F1 / F2). |
| `shvi/` | La version de ScriptHookVI que VI-MP charge dans le jeu. |

### Fonctionnement
- **Identité** : connexion Discord dans VI-MP ; chaque serveur demande lui-même à Discord qui joue (pas de bot, pas de secret).
- **Rejoindre** : vérification de version, écran de chargement du serveur (image, musique, texte, progression), point d'arrivée et personnage depuis `server.cfg`.
- **Synchro** : chaque jeu envoie l'état de son joueur (position, direction, vitesse, véhicule, santé) ; le serveur le relaie (pleine vitesse à moins de 400 m, réduite au-delà) ; les autres jeux affichent une copie qui le suit en douceur.
- **Véhicules** : le véhicule d'un joueur est créé dans les autres jeux, sa copie au volant ; les véhicules laissés restent garés (`/clear` les enlève autour de vous).
- **Combats** : un tir sur une copie part au serveur (`HIT`), qui le transmet au jeu de ce joueur (`HURT`) : c'est son propre jeu qui décide ; morts et respawns sont vus par tous.
- **Règles du monde** : `ambient_peds` (passants, trafic) et `story` (missions, police) coupés par défaut, pour que tout le monde voie le même monde ; pas d'argent en multijoueur.
- **Sécurité** : les serveurs n'envoient jamais de code natif ; les mods (`.asi`, `.dll`) sont réservés au solo.

### Lancer un serveur
Décompressez le serveur dédié, lancez `Start Server.bat`, modifiez `server.cfg` (créé au premier démarrage), relancez. Ouvrez le port TCP 30120. Console : `help`, `status`, `kick`, `ban`, `unban`, `bans`, `start` / `stop` / `restart <ressource>`.

### Compiler
Le client et le plugin se compilent depuis le dépôt VI-AIO, qui inclut celui-ci dans `vi-mp/`. Le serveur seul : Visual Studio 2022, puis `cmake -S . -B build` et `cmake --build build --config Release`.

### À venir
PNJ partagés créés par le serveur, dégâts des véhicules et passagers, synchro des armes, menu admin dessiné dans le jeu, chat global.

## Credits / Crédits
ScriptHookVI (nanoeray, MIT), Lua 5.4 (MIT); native ids from ScriptHookVI, [VINet](https://github.com/Kassiter/VINet) and [VISE](https://github.com/letilav0/VISE) (MIT).

## License

GNU GPL v3 or later (`LICENSE`).


