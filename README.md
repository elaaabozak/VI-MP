<img width="1205" height="600" alt="Screenshot 2026-12-11 012623" src="https://github.com/user-attachments/assets/1508dc4f-4a6b-4a58-be1a-66da587e5951" />

# VI-MP

**Unofficial fan project. Not affiliated with, endorsed by or connected to Rockstar Games or Take-Two Interactive.** No game files here.

Multiplayer for [VI-AIO](https://github.com/elaaabozak/VI-AIO) (*in testing*). Source code only: downloads and releases are on the VI-AIO repository.

[![Discord](https://img.shields.io/badge/Discord-Join-5865F2?logo=discord&logoColor=white)](https://discord.gg/RwxdJ8BHn7)

[English](#english) · [Français](#français)

<img width="2559" height="1439" alt="Screenshot 2026-12-11 110216" src="https://github.com/user-attachments/assets/be06b6b0-3471-40e5-82da-cad8a6c7bb10" />
<img width="2559" height="1439" alt="Screenshot 2026-12-11 110043" src="https://github.com/user-attachments/assets/c10b69a5-b010-49fc-a8bf-9883a37fbc7c" />
<img width="2559" height="1439" alt="Screenshot 2026-12-11 110039" src="https://github.com/user-attachments/assets/0287cde6-972f-4177-a93f-2deffb0629a3" />
<img width="2559" height="1439" alt="Screenshot 2026-12-11 110028" src="https://github.com/user-attachments/assets/eaf8c722-83f6-4605-a543-7ed46bc097b0" />
<img width="1203" height="710" alt="Screenshot 2026-12-11 122331" src="https://github.com/user-attachments/assets/734444f6-38b3-4304-9e2c-303d135c5f2a" />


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
- **Joining**: version and sync revision check, server loading screen (picture, music, text, download progress), arrival point and character from `server.cfg` (the player becomes that character too).
- **Save**: VI-MP plays on its own generic save (shipped with the setup, recreated if deleted) and its own settings file; the story save is never read or written.
- **Sync**: each game sends its player's state (position, heading, speed, vehicle, health); the server relays it (full rate within 400 m, reduced beyond); the other games draw a copy that follows it smoothly.
- **Vehicles** (testing): a player's vehicle is made once in the other games and found there, their copy at the wheel; passengers are seated in the vehicle they ride in; left vehicles stay parked (`/clear` removes them around you).
- **Fights**: a hit on a copy goes to the server (`HIT`), which hands it to that player's game (`HURT`): their own game decides; deaths and respawns are seen by everyone.
- **World rules**: `ambient_peds` (passers-by, traffic) and `story` (missions, police) off by default: the game's own population, parked cars included, is removed around players so everyone sees the same world; map icons hidden (experimental); no money in multiplayer.
- **Connection lost**: a box with a 15 s countdown; the game goes on if the server comes back, else closes.
- **Safety**: servers never send native code; mods (`.asi`, `.dll`) are solo only.

### Run a server
Unzip the dedicated server, run `Start Server.bat`, edit `server.cfg` (made at the first start), restart. Open TCP 30120. Console: `help`, `status`, `kick`, `ban`, `unban`, `bans`, `start` / `stop` / `restart <resource>`.

### Build
The client and the plugin are built by the VI-AIO repository, which includes this one as `vi-mp/`. The server alone: Visual Studio 2022, then `cmake -S . -B build` and `cmake --build build --config Release`.

### Next
Shared NPCs spawned by the server, vehicle damage, weapon sync, admin menu drawn in the game (submenus: vehicles, teleport, bans), global chat.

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
- **Rejoindre** : vérification de la version et de la révision de synchro, écran de chargement du serveur (image, musique, texte, progression), point d'arrivée et personnage depuis `server.cfg` (le joueur devient aussi ce personnage).
- **Sauvegarde** : VI-MP joue sur sa propre sauvegarde générique (fournie par le setup, recréée si elle est supprimée) et son propre fichier de réglages ; la sauvegarde de l'histoire n'est jamais lue ni écrite.
- **Synchro** : chaque jeu envoie l'état de son joueur (position, direction, vitesse, véhicule, santé) ; le serveur le relaie (pleine vitesse à moins de 400 m, réduite au-delà) ; les autres jeux affichent une copie qui le suit en douceur.
- **Véhicules** (en test) : le véhicule d'un joueur est créé une fois dans les autres jeux et retrouvé, sa copie au volant ; les passagers sont assis dans le véhicule où ils montent ; les véhicules laissés restent garés (`/clear` les enlève autour de vous).
- **Combats** : un tir sur une copie part au serveur (`HIT`), qui le transmet au jeu de ce joueur (`HURT`) : c'est son propre jeu qui décide ; morts et respawns sont vus par tous.
- **Règles du monde** : `ambient_peds` (passants, trafic) et `story` (missions, police) coupés par défaut : la population du jeu, voitures garées comprises, est supprimée autour des joueurs pour que tout le monde voie le même monde ; icônes de la carte masquées (expérimental) ; pas d'argent en multijoueur.
- **Connexion perdue** : un message avec un compte à rebours de 15 s ; le jeu continue si le serveur revient, sinon il se ferme.
- **Sécurité** : les serveurs n'envoient jamais de code natif ; les mods (`.asi`, `.dll`) sont réservés au solo.

### Lancer un serveur
Décompressez le serveur dédié, lancez `Start Server.bat`, modifiez `server.cfg` (créé au premier démarrage), relancez. Ouvrez le port TCP 30120. Console : `help`, `status`, `kick`, `ban`, `unban`, `bans`, `start` / `stop` / `restart <ressource>`.

### Compiler
Le client et le plugin se compilent depuis le dépôt VI-AIO, qui inclut celui-ci dans `vi-mp/`. Le serveur seul : Visual Studio 2022, puis `cmake -S . -B build` et `cmake --build build --config Release`.

### À venir
PNJ partagés créés par le serveur, dégâts des véhicules, synchro des armes, menu admin dessiné dans le jeu (sous-menus : véhicules, téléportation, bans), chat global.

## Credits / Crédits
ScriptHookVI (nanoeray, MIT), Lua 5.4 (MIT); native ids from ScriptHookVI, [VINet](https://github.com/Kassiter/VINet) and [VISE](https://github.com/letilav0/VISE) (MIT).

## License

GNU GPL v3 or later (`LICENSE`).


