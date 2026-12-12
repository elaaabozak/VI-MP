// VI-MP dedicated server (Server\Launch Server.exe): players connect over TCP, sign in with Discord when
// the server asks for it, see each other in the player list and chat.
//
// Protocol: UTF-8 text lines ending with "\n", fields separated by a tab.
//   client -> server   HELLO <protocol> <name>      first line
//                      INFO                          a server-list query (answered, then closed)
//                      HWID <hash> <hash>            this PC (for bans): two hashes made with NEEDDISCORD's salt
//                      DISCORD <access token>        the player's Discord sign-in (after NEEDDISCORD)
//                      CHAT <text>                   PING                         BYE
//   server -> client   WELCOME <server name> <motd>  NEEDDISCORD <salt>
//                      AUTHOK <discord name>         AUTHFAIL <reason>
//                      PLAYERS <name> <name> ...     PROFILES <name>|<discord id>|<avatar> ...
//                      CHAT <from> <text>            KICK <reason>                PONG
//                      INFO <players> <max> <name> <mode> <open|password> <discord ids, comma separated> <description> <country>
//                           <resources, comma separated> <VI-MP version (VI_MP_VERSION_STR), since 0.1.1>
//                      SESSION <token> <id>          (after WELCOME: the token the game shows with GAME)
// In game (VI-MP.asi, its own connection, ~20 lines a second):
//   game -> server     GAME <token>                  first line, the lobby's session token
//                      POS <x> <y> <z> <heading> <speed> [<more fields>]
//   server -> game     GAMEOK <id>                   GAMEFAIL <reason>
//                      POS <id> <name> <x> <y> <z> <heading> <speed> [...]   another player's state
//                      GONE <id>                     that player has left the game
//                      VEH <owner> <model> <x> <y> <z> <heading>   a world vehicle (made, or parked where it was left)
//                      VEHCLEAR <x> <y> <z> <radius>  the parked vehicles there are gone (staff /clear)
// Config: server.cfg beside the exe (key = value, "ensure <resource>" lines, # comments). On the
// first start in a console it is made by a few setup questions (name, max players, port,
// password, server list, resources); after that it is read as it is.
//
// Discord (to know who plays, for bans): VI-MP signs the player in with Discord on its own (no
// secret anywhere: Discord's implicit grant) and gives this server the player's access token; this
// server asks Discord whose it is (GET /api/oauth2/@me, for VI-MP's Discord app only). No central
// service, nothing to set up: every server checks its players itself. bans.txt beside the exe
// keeps the banned players (console: ban, unban, bans): their Discord id, IP address and PC (two
// hashes VI-MP makes from the motherboard's id and Windows' install id, mixed with this server's
// own salt in server.id: the same PC gives other hashes on other servers). Any one matching: refused.
// Server list: a public server tells the master list it is there every minute
// (POST <master_list>/heartbeat); the list checks that it answers before showing it. The master
// list is any Launch Server with "master = 1" (no secret either; HTTP GET /list on master_port).
// Resources: Lua scripts in resources\<name>\ with an fxmanifest.lua, started by
// "ensure <name>" in server.cfg (scripting.hpp, resources\README.md). Chat lines starting with "/" are
// commands; the console takes commands too (help, status, start / stop / restart <resource>, ...).
// "set <name> <value>" lines in server.cfg are convars (GetConvar).
// Built as "Launch Server.exe". Part of VI-MP (GPL-3.0-or-later).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <winhttp.h>
#include <bcrypt.h>

#include "scripting.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <atomic>
#include <cstdio>
#include <deque>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

#if __has_include("../../src/common/version.h")
#include "../../src/common/version.h"   // VI-AIO's version: players must have the same one
#else
#define VI_VERSION_STR "0.0.0"
#endif
#ifndef VI_MP_VERSION_STR
#define VI_MP_VERSION_STR "0.1.0"
#endif
#ifndef VI_SYNC_REV
#define VI_SYNC_REV "s0"
#endif

namespace
{
    constexpr int kProtocol = 1;

    struct Config
    {
        std::string name = "VI-MP Server";
        std::string motd = "Welcome!";
        std::string mode = "Free roam";
        std::string description = "This is a VI-MP Custom Server";
        // Where players arrive (x y z heading in radians; empty: where the game puts them) and the
        // model every player is drawn with (a model's name or its key in hex; empty: the default).
        std::string spawn = "-2286.18 -675.50 10.08 3.96";   // the default arrival point (since 0.1.1)
        bool ambient = false;        // the game's own passers-by and traffic
        bool story = false;          // the story: missions, their map icons, random events, police
        std::string blockScripts;    // more game scripts every player stops (names, comma separated)
        int timeStart = 12 * 60;     // the game's time of day when the server starts (minutes after midnight)
        int timeMinuteMs = 2000;     // real milliseconds per game minute (the game's own pace); 0: the time stays still
        std::string playerModel = "0x6F4A92E77592F563";   // the line under the name in the server list
        std::string country;       // two letters (FR, BE, US...): its flag in the list (empty: a white flag, not set)
        int port = 30120;
        int maxPlayers = 32;
        std::string password;          // empty: anyone may join
        bool listed = true;            // answers server-list queries (INFO)
        std::vector<std::string> resources;   // "ensure <name>" lines: folders in resources\ beside the exe
        bool discordRequired = true;
        std::string discordClientId = "1580396550281240709";   // VI-MP's Discord app (tokens of other apps are refused)
        std::string masterUrl = "http://93.113.206.32:30110";      // the master server list public servers tell they are there
        bool master = false;         // this server is the master list too
        int masterPort = 30110;      // where it answers as the master list
        // What players see while their game loads (VI-MP's loading screen): a picture and a music of
        // this server's (files beside Launch Server.exe), a line and the server's Discord invite.
        std::string loadingImage = "loading/default.jpg", loadingMusic = "loading/default.mp3", loadingText, discordLink;
        // Staff by Discord id: admins get the whole admin menu in game (teleport, vehicles);
        // moderators teleport only (kick and ban: the console, for now).
        std::vector<std::string> admins, moderators;
    } g_cfg;

    std::vector<std::string> IdList(const std::string& v)
    {
        std::vector<std::string> out;
        std::string cur;
        for (const char ch : v + ",")
            if (ch >= '0' && ch <= '9')
                cur += ch;
            else if (!cur.empty())
            {
                out.push_back(cur);
                cur.clear();
            }
        return out;
    }

    // The loading screen's files, read once at start; sent to players who do not have them yet.
    struct Asset { std::string bytes, hash; };
    Asset g_loadingImage, g_loadingMusic;

    struct Client
    {
        SOCKET socket = INVALID_SOCKET;
        std::string name, discordId, discordName, discordAvatar, address;
        std::string hw1, hw2;          // this PC (HWID): the motherboard, the Windows install
        bool joined = false;
        // In game: the lobby connection gets a session token (SESSION); the game's own connection
        // (VI-MP.asi) shows it (GAME <token>) and then sends the player's state (POS).
        std::string session;
        int id = 0;
        bool game = false;
        ULONGLONG hitWindow = 0;       // HIT flood guard
        int hits = 0;
        ULONGLONG vehWindow = 0;       // VEH flood guard
        int vehs = 0;
        ULONGLONG eventWindow = 0;     // SEVENT flood guard
        int events = 0;
        std::string lastPos;           // a game connection's last POS fields (sent to games that join later)
        std::string outfit;            // its player's clothes (OUTFIT item list), for games that join later; under g_lock
        std::string look;              // its player's car look (LOOK preset<TAB>items), likewise
        std::string damage;            // its player's car damage (DMG, 12 hex digits), likewise
        std::string character;         // its player's chosen character model (CHAR, 16 hex digits; empty: the server's), likewise
        float px = 0, py = 0;          // its last position (x, y), for who hears its moves
        bool placed = false;
        int driveKey = 0;              // the world vehicle this game's player drives now (WorldVehicle::key), 0 none
        std::map<int, unsigned long long> farSent;   // per other player: when their far move was last sent (ms)
        std::string dropReason;        // why the server closed it (kicked by a resource or the console)
        std::mutex sendLock;
    };
    std::atomic<int> g_nextId{ 0 };

    std::mutex g_lock;
    std::vector<std::shared_ptr<Client>> g_clients;
    // The vehicles of the world (made by a player, or driven by one): where each one is now, so a game that
    // joins (or comes back) makes them where they were left, not where they were first made. A vehicle being
    // driven is not sent to joiners (its driver's copy brings it). The last 64, under g_lock.
    struct WorldVehicle
    {
        int key = 0;          // this server's own number for it
        int owner = 0;        // the player who made it (or first drove it)
        std::string model;    // decimal, as the games send it
        float x = 0, y = 0, z = 0, heading = 0;
        int driver = 0;       // the player driving it now, 0 parked
    };
    std::deque<WorldVehicle> g_worldVehicles;
    int g_nextVehicleKey = 0;
    std::map<std::string, std::string> g_convars;   // "set <name> <value>" lines of server.cfg
    std::atomic<bool> g_running{ true };

    fs::path ExeDir()
    {
        wchar_t p[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, p, MAX_PATH);
        return fs::path(p).parent_path();
    }

    std::string Trim(const std::string& s)
    {
        const auto b = s.find_first_not_of(" \t\r\n");
        const auto e = s.find_last_not_of(" \t\r\n");
        return b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
    }

    void Log(const std::string& text)
    {
        static std::mutex m;
        std::lock_guard<std::mutex> l(m);
        char stamp[32];
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
        localtime_s(&tm, &t);
        std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm);
        std::printf("%s %s\n", stamp, text.c_str());
        std::fflush(stdout);
        std::ofstream(ExeDir() / "server.log", std::ios::app) << stamp << ' ' << text << '\n';
    }

    std::string Clean(std::string s, std::size_t max);

    // The resource folders in resources\ beside the exe (one mod or script each).
    std::vector<std::string> ResourceFolders()
    {
        std::vector<std::string> found;
        std::error_code ec;
        const fs::path dir = ExeDir() / "resources";
        fs::create_directories(dir, ec);
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.is_directory(ec))
                { const auto u8 = e.path().filename().u8string(); found.emplace_back(u8.begin(), u8.end()); }
        std::sort(found.begin(), found.end());
        return found;
    }

    // Writes server.cfg from g_cfg, every line explained.
    void WriteConfig(const fs::path& cfg)
    {
        std::ofstream out(cfg);
        out << "# ==========================================================================\n"
               "#  VI-MP dedicated server - server.cfg\n"
               "#  Read at every start of \"Launch Server.exe\". Edit it with any text editor,\n"
               "#  then restart the server. Lines starting with # are comments.\n"
               "#  Delete this file to run the setup questions again.\n"
               "# ==========================================================================\n\n"
               "# The name shown in the server list and to players who join.\n"
               "name = " << g_cfg.name << "\n\n"
               "# The message shown to players when they join.\n"
               "motd = " << g_cfg.motd << "\n\n"
               "# The game mode shown in the server list.\n"
               "mode = " << g_cfg.mode << "\n\n"
               "# Where players arrive: x y z heading (radians). Empty: where the game puts them.\n"
               "spawn = " << g_cfg.spawn << "\n\n"
               "# The model every player is drawn with: a model's name or its key in hex. Keys known to work:\n"
               "#   0x6F4A92E77592F563  0x1DAA0FB76A94FC2C  0xCB497456903293DE  0x3B629271B16A085E  0xB50ECC15B661FDE5\n"
               "#   0xCDE2077F65E4A194  0x66EC502F0BDDFF4B  0x9A3A5AAAEE35D3E4  0x09BA59DF13C72376  0xDA38B803052ADE88\n"
               "#   0x0FFFDD3E009C810B  0x8C3E134C5C6799EE  0x630E88BC4361AEE4  0x1004A37EAECC10A3\n"
               "# Empty: each player gets one of these, picked from their id.\n"
               "player_model = " << g_cfg.playerModel << "\n\n"
               "# The game's time of day, the same for every player: where it starts (HH:MM) and how many real\n"
               "# milliseconds a game minute lasts (2000 is the game's own pace; 0 keeps the time still).\n"
               "time_start = " << (g_cfg.timeStart / 60 < 10 ? "0" : "") << g_cfg.timeStart / 60 << ":" << (g_cfg.timeStart % 60 < 10 ? "0" : "") << g_cfg.timeStart % 60 << "\n"
               "time_minute_ms = " << g_cfg.timeMinuteMs << "\n\n"
               "# The game's own passers-by and traffic (off: only the players and their vehicles,\n"
               "# everything the same for everyone).\n"
               "ambient_peds = " << (g_cfg.ambient ? "on" : "off") << "\n\n"
               "# The story: missions, their icons on the map, random events and the police (off for multiplayer).\n"
               "story = " << (g_cfg.story ? "on" : "off") << "\n\n"
               "# More game scripts to stop on every player's game, by name, comma separated (see vi-mp-game.log\n"
               "# for the names running).\n"
               "block_scripts = " << g_cfg.blockScripts << "\n\n"
               "# The line under the name in the server list (empty: the motd).\n"
               "description = " << g_cfg.description << "\n\n"
               "# The server's country, two letters (FR, BE, CH, CA, US...): its flag in the list\n"
               "# (empty: a white flag, the country is not set).\n"
               "country = " << g_cfg.country << "\n\n"
               "# The TCP port players connect to (default 30120). Open/forward it in your\n"
               "# router and firewall so friends can join over the Internet.\n"
               "port = " << g_cfg.port << "\n\n"
               "# How many players may be connected at once.\n"
               "max_players = " << g_cfg.maxPlayers << "\n\n"
               "# A password players must give to join (address written password@ip:port).\n"
               "# Leave empty for no password.\n"
               "password = " << g_cfg.password << "\n\n"
               "# 1: the server answers server-list queries (it shows in the list).\n"
               "# 0: hidden; players join only by typing its address.\n"
               "public = " << (g_cfg.listed ? 1 : 0) << "\n\n"
               "# Resources (mods, scripts) to load, one \"ensure <folder>\" per line.\n"
               "# Each is a folder in the resources folder beside Launch Server.exe.\n";
        for (const auto& r : g_cfg.resources)
            out << "ensure " << r << "\n";
        out << "\n"
               "# Discord: 1 = every player is signed in with Discord (VI-MP does it), so this\n"
               "# server knows their Discord id (bans: bans.txt, console \"ban <id>\"). Nothing\n"
               "# else to set up: no secret, no bot.\n"
               "discord_required = " << (g_cfg.discordRequired ? 1 : 0) << "\n\n"
               "# The server list: a public server tells this list it is there.\n"
               "master_list = " << g_cfg.masterUrl << "\n\n"
               "# 1: this server is the master list too (for everyone's servers), on this port.\n"
               "master = " << (g_cfg.master ? 1 : 0) << "\n"
               "master_port = " << g_cfg.masterPort << "\n\n"
               "# The loading screen players see while their game starts. A picture (.jpg or\n"
               "# .png, at most 8 MB) and a music (.mp3, at most 30 MB): files beside\n"
               "# Launch Server.exe (or full paths). VI-MP downloads them once. Empty: the defaults,\n"
               "# loading\\default.jpg and loading\\default.mp3 (VI-MP's own when they are missing).\n"
               "loading_image = " << g_cfg.loadingImage << "\n"
               "loading_music = " << g_cfg.loadingMusic << "\n"
               "# A line under the server's name, and the server's Discord invite.\n"
               "loading_text = " << g_cfg.loadingText << "\n"
               "discord_link = " << g_cfg.discordLink << "\n\n"
               "# Staff, by Discord id (comma between ids). Admins: the admin menu in game\n"
               "# (F5 teleport to a player, F6 a vehicle). Moderators: teleport only.\n"
               "admins = \n"
               "moderators = \n";
    }

    // Asks one question in the console; Enter keeps `fallback`.
    std::string Ask(const char* question, const std::string& fallback)
    {
        std::printf("%s [%s]: ", question, fallback.c_str());
        std::fflush(stdout);
        std::string answer;
        if (!std::getline(std::cin, answer))
            return fallback;
        answer = Trim(answer);
        return answer.empty() ? fallback : answer;
    }

    bool Yes(const std::string& s) { return !s.empty() && (s[0] == 'y' || s[0] == 'Y' || s[0] == 'o' || s[0] == 'O' || s[0] == '1'); }

    // First launch: the setup questions, then server.cfg is written.
    void Wizard()
    {
        std::printf("\n  ===== VI-MP server: first setup / premiere configuration =====\n"
                    "  Press Enter to keep the value in [brackets].\n"
                    "  Appuie sur Entree pour garder la valeur entre [crochets].\n\n");
        g_cfg.name = Clean(Ask("Server name / Nom du serveur", g_cfg.name), 64);
        g_cfg.maxPlayers = std::clamp(std::atoi(Ask("Max players / Joueurs max", std::to_string(g_cfg.maxPlayers)).c_str()), 1, 1024);
        const int port = std::atoi(Ask("Port (TCP)", std::to_string(g_cfg.port)).c_str());
        g_cfg.port = port > 0 && port < 65536 ? port : 30120;
        const std::string pass = Ask("Password, empty = none / Mot de passe, vide = aucun", "");
        g_cfg.password = Clean(pass, 64);
        g_cfg.listed = Yes(Ask("Show in the server list? / Visible dans la liste ? (y/n)", "y"));
        const auto folders = ResourceFolders();
        if (folders.empty())
            std::printf("  No resources yet (put mods in the \"resources\" folder, then add \"ensure <name>\" in server.cfg).\n"
                        "  Aucune ressource (mets les mods dans le dossier \"resources\", puis \"ensure <nom>\" dans server.cfg).\n");
        else
        {
            std::printf("  Resources found / Ressources trouvees:\n");
            for (std::size_t i = 0; i < folders.size(); ++i)
                std::printf("    %zu. %s\n", i + 1, folders[i].c_str());
            const std::string pick = Ask("Load which? all / none / numbers 1,3 / Lesquelles ?", "all");
            if (pick == "all" || pick == "tout")
                g_cfg.resources = folders;
            else if (pick != "none" && pick != "aucune")
            {
                std::string number;
                for (const char ch : pick + ",")
                    if (ch >= '0' && ch <= '9')
                        number += ch;
                    else if (!number.empty())
                    {
                        const std::size_t i = std::atoi(number.c_str());
                        if (i >= 1 && i <= folders.size())
                            g_cfg.resources.push_back(folders[i - 1]);
                        number.clear();
                    }
            }
        }
        std::printf("\n  server.cfg written / ecrit. Starting / Demarrage...\n\n");
    }

    void LoadConfig(bool wizard)
    {
        const fs::path cfg = ExeDir() / "server.cfg";
        if (!fs::exists(cfg))
        {
            if (wizard)
                Wizard();
            else
                g_cfg.resources = ResourceFolders();   // hosted by VI-MP: every resource there (the examples)
            WriteConfig(cfg);
        }
        g_cfg.resources.clear();
        std::ifstream in(cfg);
        for (std::string line; std::getline(in, line);)
        {
            line = Trim(line);
            if (line.empty() || line[0] == '#' || line[0] == ';')
                continue;
            if (line.rfind("set ", 0) == 0 || line.rfind("sets ", 0) == 0 || line.rfind("setr ", 0) == 0)
            {
                // set <name> <value> (convars; quotes around the value are taken off)
                std::string rest = Trim(line.substr(line.find(' ') + 1));
                const auto sp = rest.find_first_of(" \t");
                const std::string k = rest.substr(0, sp);
                std::string v = sp == std::string::npos ? std::string() : Trim(rest.substr(sp + 1));
                if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
                    v = v.substr(1, v.size() - 2);
                if (!k.empty())
                    g_convars[k] = v;
                continue;
            }
            if (line.rfind("ensure ", 0) == 0 || line.rfind("start ", 0) == 0)
            {
                const std::string r = Trim(line.substr(line.find(' ') + 1));
                if (!r.empty())
                    g_cfg.resources.push_back(r);
                continue;
            }
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string k = Trim(line.substr(0, eq)), v = Trim(line.substr(eq + 1));
            if (k == "name") g_cfg.name = v;
            else if (k == "motd") g_cfg.motd = v;
            else if (k == "description") g_cfg.description = v;
            else if (k == "spawn") g_cfg.spawn = v == "-6321.68 79.21 8.03 0" ? std::string("-2286.18 -675.50 10.08 3.96") : v;   // the old default: the new one
            else if (k == "player_model") g_cfg.playerModel = v;
            else if (k == "time_start")
            {
                int h = 12, m = 0;
                if (sscanf_s(v.c_str(), "%d:%d", &h, &m) >= 1 && h >= 0 && h < 24 && m >= 0 && m < 60)
                    g_cfg.timeStart = h * 60 + m;
            }
            else if (k == "time_minute_ms") g_cfg.timeMinuteMs = std::max(0, atoi(v.c_str()));
            else if (k == "ambient_peds") g_cfg.ambient = v == "on" || v == "1" || v == "true";
            else if (k == "story") g_cfg.story = v == "on" || v == "1" || v == "true";
            else if (k == "block_scripts") g_cfg.blockScripts = v;
            else if (k == "country") g_cfg.country = v.substr(0, 2);
            else if (k == "mode") g_cfg.mode = v;
            else if (k == "port") g_cfg.port = std::atoi(v.c_str());
            else if (k == "max_players") g_cfg.maxPlayers = std::max(1, std::atoi(v.c_str()));
            else if (k == "password") g_cfg.password = v;
            else if (k == "public") g_cfg.listed = v == "1" || v == "true" || v == "on" || v == "yes";
            else if (k == "discord_required") g_cfg.discordRequired = v == "1" || v == "true" || v == "on";
            else if (k == "discord_client_id") g_cfg.discordClientId = v;
            else if (k == "master_list") g_cfg.masterUrl = v == "http://127.0.0.1:30110" ? std::string("http://93.113.206.32:30110") : v;   // the old default: the public list
            else if (k == "master") g_cfg.master = v == "1" || v == "true" || v == "on" || v == "yes";
            else if (k == "loading_image") g_cfg.loadingImage = v;
            else if (k == "loading_music") g_cfg.loadingMusic = v;
            else if (k == "loading_text") g_cfg.loadingText = v;
            else if (k == "discord_link") g_cfg.discordLink = v;
            else if (k == "admins") g_cfg.admins = IdList(v);
            else if (k == "moderators") g_cfg.moderators = IdList(v);
            else if (k == "master_port") g_cfg.masterPort = std::atoi(v.c_str());
            // Older keys (the central auth service, gone): ignored.
        }
    }

    std::string Clean(std::string s, std::size_t max)
    {
        s.erase(std::remove_if(s.begin(), s.end(), [](unsigned char c) { return c < 32; }), s.end());
        if (s.size() > max)
            s.resize(max);
        return s;
    }

    // One line to a client. A send that fails or does not finish (the peer stopped reading; the
    // accepted sockets have a send timeout) shuts the connection, and the client's own thread then
    // ends it as usual. Before, the sending thread waited inside the send for as long as the peer
    // kept the connection open, and every other thread that relays to that peer waited on the lock.
    void Send(Client& c, const std::string& line)
    {
        std::lock_guard<std::mutex> l(c.sendLock);
        const std::string data = line + "\n";
        if (send(c.socket, data.data(), static_cast<int>(data.size()), 0) < static_cast<int>(data.size()))
            shutdown(c.socket, SD_BOTH);
    }

    // A connection that said HELLO or GAME gets no receive timeout: the Discord sign-in can take
    // minutes and an idle lobby hours.
    void NoReceiveTimeout(SOCKET s)
    {
        DWORD none = 0;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&none), sizeof(none));
    }

    void Broadcast(const std::string& line)
    {
        std::vector<std::shared_ptr<Client>> all;
        {
            std::lock_guard<std::mutex> l(g_lock);
            all = g_clients;
        }
        for (auto& c : all)
            if (c->joined)
                Send(*c, line);
    }

    void BroadcastGames(const std::string& line, int except);

    // This connection's Discord id is in the list (staff). Out of the connection loop: as a lambda there,
    // MSVC 14.38 hit an internal compiler error (C1001) once the loop grew.
    bool IsListed(const Client& c, const std::vector<std::string>& ids)
    {
        return !c.discordId.empty() && std::find(ids.begin(), ids.end(), c.discordId) != ids.end();
    }

    // CHAR: the character the player chose (a ped model key, 16 hex digits; 0: the server's own). Kept for
    // games that join later and passed on to the others, who draw the player with it.
    void SetCharacter(Client& c, const std::string& arg)
    {
        if (arg.size() != 16 || arg.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
            return;
        {
            std::lock_guard<std::mutex> l(g_lock);
            c.character = arg == "0000000000000000" ? std::string() : arg;
        }
        BroadcastGames("CHAR\t" + std::to_string(c.id) + "\t" + arg, c.id);
    }

    // A line to every game connection but the player's own.
    void BroadcastGames(const std::string& line, int except)
    {
        std::vector<std::shared_ptr<Client>> all;
        {
            std::lock_guard<std::mutex> l(g_lock);
            all = g_clients;
        }
        for (auto& c : all)
            if (c->game && c->id != except)
                Send(*c, line);
    }

    // The game's time of day, the same for everyone: from time_start at the server's start, at time_minute_ms
    // per game minute. "TIME <seconds after midnight> <time_minute_ms>", every 5 s to every game and to each one as it joins.
    ULONGLONG g_timeBase = 0;
    std::string TimeLine()
    {
        if (!g_timeBase)
            g_timeBase = GetTickCount64();
        double minutes = g_cfg.timeStart;
        if (g_cfg.timeMinuteMs > 0)
            minutes += static_cast<double>(GetTickCount64() - g_timeBase) / g_cfg.timeMinuteMs;
        const long long secs = static_cast<long long>(minutes * 60.0) % (24 * 3600);
        return "TIME\t" + std::to_string(secs) + "\t" + std::to_string(g_cfg.timeMinuteMs);
    }

    // Text as a JSON string (for the events sent to the games' client scripts).
    std::string JsonText(const std::string& s)
    {
        std::string out = "\"";
        for (const char ch : s)
        {
            const unsigned char u = static_cast<unsigned char>(ch);
            if (ch == '"') out += "\\\"";
            else if (ch == '\\') out += "\\\\";
            else if (u < 0x20)
            {
                char e[8];
                sprintf_s(e, "\\u%04x", u);
                out += e;
            }
            else
                out += ch;
        }
        return out + "\"";
    }

    // A chat line to the players' games (the chat resource's chat:addMessage), to one player (id) or
    // all (-1). Author "*": a notice (no author shown).
    void ChatToGames(int target, const std::string& author, const std::string& text)
    {
        const std::string args = author == "*" ? JsonText(text) : JsonText(author) + "," + JsonText(text);
        const std::string line = "CEVENT\tchat:addMessage\t[{\"args\":[" + args + "]}]";
        std::vector<std::shared_ptr<Client>> all;
        {
            std::lock_guard<std::mutex> l(g_lock);
            all = g_clients;
        }
        for (auto& c : all)
            if (c->game && (target < 0 || c->id == target))
                Send(*c, line);
    }

    // A chat line to the lobbies and the games of everyone.
    void BroadcastChat(const std::string& author, const std::string& text)
    {
        Broadcast("CHAT\t" + author + "\t" + text);
        ChatToGames(-1, author, text);
    }

    void SendPlayers()
    {
        std::string line = "PLAYERS", profiles = "PROFILES";
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (auto& c : g_clients)
                if (c->joined)
                {
                    line += "\t" + c->name;
                    profiles += "\t" + c->name + "|" + c->discordId + "|" + c->discordAvatar;
                }
        }
        Broadcast(line);
        Broadcast(profiles);   // for VI-MP's friends (add a player of the lobby) and their pictures
    }

    std::string RandomHex();

    // --- The loading screen's files -------------------------------------------------------------
    std::string Fnv64Hex(const std::string& data)
    {
        unsigned long long h = 1469598103934665603ull;
        for (const unsigned char ch : data)
            h = (h ^ ch) * 1099511628211ull;
        char out[17];
        sprintf_s(out, "%016llx", h);
        return out;
    }

    // A file beside the exe (or a full path), at most `limit` bytes.
    Asset ReadAsset(const std::string& name, std::size_t limit, const char* what)
    {
        Asset a;
        if (name.empty())
            return a;
        fs::path path = fs::path(std::u8string(name.begin(), name.end()));
        if (path.is_relative())
            path = ExeDir() / path;
        std::error_code ec;
        const auto size = fs::file_size(path, ec);
        if (ec || size == 0 || size > limit)
        {
            Log(std::string("loading ") + what + " \"" + name + "\" not used: " + (ec ? "not found" : "too big (at most " + std::to_string(limit / 1048576) + " MB)"));
            return a;
        }
        std::ifstream in(path, std::ios::binary);
        a.bytes.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        a.hash = Fnv64Hex(a.bytes);
        Log(std::string("loading ") + what + ": " + name + " (" + std::to_string(a.bytes.size() / 1024) + " KB)");
        return a;
    }

    void ReadLoadingAssets()
    {
        // Empty: the defaults beside Launch Server.exe (loading\default.jpg, loading\default.mp3), when there.
        std::error_code ec;
        const std::string image = !g_cfg.loadingImage.empty() ? g_cfg.loadingImage : fs::exists(ExeDir() / "loading" / "default.jpg", ec) ? "loading/default.jpg" : "";
        const std::string music = !g_cfg.loadingMusic.empty() ? g_cfg.loadingMusic : fs::exists(ExeDir() / "loading" / "default.mp3", ec) ? "loading/default.mp3" : "";
        g_loadingImage = ReadAsset(image, 8u << 20, "picture");
        g_loadingMusic = ReadAsset(music, 30u << 20, "music");
    }

    std::string Base64(const char* data, std::size_t size)
    {
        static const char* abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve((size + 2) / 3 * 4);
        for (std::size_t i = 0; i < size; i += 3)
        {
            const unsigned v = static_cast<unsigned char>(data[i]) << 16 | (i + 1 < size ? static_cast<unsigned char>(data[i + 1]) << 8 : 0) |
                               (i + 2 < size ? static_cast<unsigned char>(data[i + 2]) : 0);
            out += abc[v >> 18 & 63];
            out += abc[v >> 12 & 63];
            out += i + 1 < size ? abc[v >> 6 & 63] : '=';
            out += i + 2 < size ? abc[v & 63] : '=';
        }
        return out;
    }

    // ASSET image|music: the file in lines of base64 (ASSETDATA), then ASSETEND with its hash.
    void SendAsset(Client& c, const std::string& kind)
    {
        const Asset& a = kind == "image" ? g_loadingImage : g_loadingMusic;
        if (a.bytes.empty())
            return;
        constexpr std::size_t kChunk = 48 * 1024;
        for (std::size_t at = 0; at < a.bytes.size(); at += kChunk)
            Send(c, "ASSETDATA\t" + kind + "\t" + Base64(a.bytes.data() + at, std::min(kChunk, a.bytes.size() - at)));
        Send(c, "ASSETEND\t" + kind + "\t" + a.hash);
    }

    // A lobby connection that has joined: its id and session token for its game (SESSION).
    std::string PublicId();
    std::string WorldLine();
    // The resources server.cfg starts ("ensure"), comma separated, for the server list's details.
    std::string ResourceList()
    {
        std::string out;
        for (const std::string& r : g_cfg.resources)
        {
            std::string clean;
            for (const char ch : r)
                if (ch != '\t' && ch != ',' && ch != '\r' && ch != '\n')
                    clean += ch;
            if (!clean.empty() && out.size() + clean.size() < 600)
                out += (out.empty() ? "" : ",") + clean;
        }
        return out;
    }
    void Joined(Client& c)
    {
        c.joined = true;
        if (!c.id)
            c.id = ++g_nextId;
        c.session = RandomHex();
        Send(c, "WELCOME\t" + g_cfg.name + "\t" + g_cfg.motd + "\t" + PublicId());
        Send(c, "SESSION\t" + c.session + "\t" + std::to_string(c.id));
        // LOADING <picture hash> <music hash> <line> <Discord> <picture bytes> <music bytes>: VI-MP asks
        // for the files it lacks (ASSET), and shows how much of them has arrived.
        Send(c, "LOADING\t" + g_loadingImage.hash + "\t" + g_loadingMusic.hash + "\t" + g_cfg.loadingText + "\t" + g_cfg.discordLink + "\t" +
                    std::to_string(g_loadingImage.bytes.size()) + "\t" + std::to_string(g_loadingMusic.bytes.size()));
    }

    // The resources may refuse a player (playerConnecting); then KICK with their reason.
    bool Admit(Client& c)
    {
        if (!c.id)
            c.id = ++g_nextId;
        std::string kick;
        if (!vimp::script::PlayerConnecting(c.id, c.name, kick))
        {
            Send(c, "KICK\t" + (kick.empty() ? std::string("Refused by the server.") : kick));
            Log(c.name + " from " + c.address + ": refused by a resource (" + kick + ")");
            return false;
        }
        return true;
    }

    // GAME <token>: the game's own connection takes the identity of the lobby that owns the token.
    // The client scripts (VI-MP.asi's Lua): CSCRIPT <resource> <file> <base64>, then CSTART <resource>.
    std::string Base64(const std::string& in)
    {
        static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve((in.size() + 2) / 3 * 4);
        size_t i = 0;
        for (; i + 2 < in.size(); i += 3)
        {
            const unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8) | static_cast<unsigned char>(in[i + 2]);
            out += k[(v >> 18) & 63];
            out += k[(v >> 12) & 63];
            out += k[(v >> 6) & 63];
            out += k[v & 63];
        }
        if (i + 1 == in.size())
        {
            const unsigned v = static_cast<unsigned char>(in[i]) << 16;
            out += k[(v >> 18) & 63];
            out += k[(v >> 12) & 63];
            out += "==";
        }
        else if (i + 2 == in.size())
        {
            const unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8);
            out += k[(v >> 18) & 63];
            out += k[(v >> 12) & 63];
            out += k[(v >> 6) & 63];
            out += '=';
        }
        return out;
    }

    std::vector<std::string> ClientScriptLines(const std::string& resource)
    {
        std::vector<std::string> lines;
        std::string last;
        for (const auto& f : vimp::script::ClientFiles(resource))
        {
            if (!last.empty() && last != f.resource)
                lines.push_back("CSTART\t" + last);
            last = f.resource;
            lines.push_back("CSCRIPT\t" + f.resource + "\t" + f.file + "\t" + Base64(f.code));
        }
        if (!last.empty())
            lines.push_back("CSTART\t" + last);
        return lines;
    }

    // A number a game sent as a place in the world: finite and inside the map. Checked where the
    // value enters, so no list, print or relay ever sees one outside.
    bool WorldFloat(float v)
    {
        return std::isfinite(v) && std::fabs(v) < 100000.0f;
    }

    // VEH <owner> <model> <x> <y> <z> <heading>: a world vehicle, as the games read it.
    std::string VehicleLine(const WorldVehicle& v)
    {
        char pos[96];
        snprintf(pos, sizeof(pos), "%.3f\t%.3f\t%.3f\t%.3f", v.x, v.y, v.z, v.heading);
        return "VEH\t" + std::to_string(v.owner) + "\t" + v.model + "\t" + pos;
    }

    // Under g_lock: one more world vehicle; past 64, the oldest parked one goes.
    WorldVehicle& AddWorldVehicle(WorldVehicle v)
    {
        v.key = ++g_nextVehicleKey;
        g_worldVehicles.push_back(v);
        while (g_worldVehicles.size() > 64)
        {
            const auto old = std::find_if(g_worldVehicles.begin(), g_worldVehicles.end(), [](const WorldVehicle& w) { return !w.driver; });
            if (old == g_worldVehicles.end())
                break;
            g_worldVehicles.erase(old);
        }
        return g_worldVehicles.back();
    }

    WorldVehicle* FindWorldVehicle(int key)
    {
        if (!key)
            return nullptr;
        for (WorldVehicle& v : g_worldVehicles)
            if (v.key == key)
                return &v;
        return nullptr;
    }

    bool AttachGame(Client& c, const std::string& token)
    {
        std::vector<std::shared_ptr<Client>> others;
        {
            std::lock_guard<std::mutex> l(g_lock);
            const auto lobby = std::find_if(g_clients.begin(), g_clients.end(),
                                            [&](auto& o) { return o->joined && !o->session.empty() && o->session == token; });
            if (lobby == g_clients.end())
                return false;
            // One game per player: an older game connection of the same player is dropped.
            for (auto& o : g_clients)
                if (o->game && o->id == (*lobby)->id)
                    shutdown(o->socket, SD_BOTH);
            c.id = (*lobby)->id;
            c.name = (*lobby)->name;
            c.discordId = (*lobby)->discordId;
            c.game = true;
            for (auto& o : g_clients)
                if (o->game && o->id != c.id && !o->lastPos.empty())
                    others.push_back(o);
        }
        BOOL noDelay = TRUE;   // small lines 20 times a second: no Nagle delay
        setsockopt(c.socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
        Send(c, "GAMEOK\t" + std::to_string(c.id));
        // ROLE admin|moderator: the game's admin menu (F5 teleport, F6 vehicle) for this player.
        const auto in = [&](const std::vector<std::string>& ids) { return !c.discordId.empty() && std::find(ids.begin(), ids.end(), c.discordId) != ids.end(); };
        if (in(g_cfg.admins))
            Send(c, "ROLE\tadmin");
        else if (in(g_cfg.moderators))
            Send(c, "ROLE\tmoderator");
        for (auto& o : others)
            Send(c, "POS\t" + std::to_string(o->id) + "\t" + o->name + "\t" + o->lastPos);
        std::vector<std::string> outfits;
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (auto& o : others)
                if (!o->outfit.empty())
                    outfits.push_back("OUTFIT\t" + std::to_string(o->id) + "\t" + o->outfit);
            for (auto& o : others)
                if (!o->look.empty())
                    outfits.push_back("LOOK\t" + std::to_string(o->id) + "\t" + o->look);
            for (auto& o : others)
                if (!o->damage.empty())
                    outfits.push_back("DMG\t" + std::to_string(o->id) + "\t" + o->damage);
            for (auto& o : others)
                if (!o->character.empty())
                    outfits.push_back("CHAR\t" + std::to_string(o->id) + "\t" + o->character);
        }
        for (const std::string& line : outfits)
            Send(c, line);
        Send(c, TimeLine());
        std::vector<std::string> vehicles;
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (const WorldVehicle& v : g_worldVehicles)
                if (!v.driver)
                    vehicles.push_back(VehicleLine(v));
        }
        for (const std::string& line : vehicles)
            Send(c, line);
        // Every running resource's client scripts, for this game's Lua.
        for (const std::string& line : ClientScriptLines(std::string()))
            Send(c, line);
        return true;
    }

    // Vehicles players made (the admin menu's /car): VEH <model> <x> <y> <z> <heading> from that game,
    // relayed to the others as VEH <id> <model> <x> <y> <z> <heading> so the vehicle is there for everyone
    // at once (before, the others saw it only once its owner drove it). The last 64 are kept and sent to
    // games that join later.
    void RelayVehicle(Client& c, const std::string& arg)
    {
        if (arg.empty() || arg.size() > 120)
            return;
        int fields = 1;
        for (const char ch : arg)
        {
            if (ch == '\t')
                ++fields;
            else if (!(std::isdigit(static_cast<unsigned char>(ch)) || ch == '-' || ch == '.' || ch == 'e' || ch == 'E' || ch == '+'))
                return;
        }
        if (fields != 5)
            return;
        const ULONGLONG now = GetTickCount64();
        if (now - c.vehWindow > 10000)
            c.vehWindow = now, c.vehs = 0;
        if (++c.vehs > 10)
            return;   // ten a player every 10 s at most
        WorldVehicle v;
        v.owner = c.id;
        v.model = arg.substr(0, arg.find('\t'));
        // Not four places in the world: the vehicle is neither kept nor relayed.
        if (sscanf_s(arg.c_str() + v.model.size(), "%f\t%f\t%f\t%f", &v.x, &v.y, &v.z, &v.heading) != 4 ||
            !WorldFloat(v.x) || !WorldFloat(v.y) || !WorldFloat(v.z) || !WorldFloat(v.heading))
            return;
        const std::string line = "VEH\t" + std::to_string(c.id) + "\t" + arg;
        {
            std::lock_guard<std::mutex> l(g_lock);
            AddWorldVehicle(v);
        }
        BroadcastGames(line, c.id);
    }

    // Under g_lock: the world vehicle a player drives (POS: vehicle model, owner 0 = the driver), followed: taken
    // when they get in (the parked one of that model within 8 m, else a new one), moved with them, left where
    // they get out. What every other game shows already (their copies park where the driver left).
    void TrackDriving(Client& c, const std::string& arg)
    {
        std::vector<std::string> f;
        for (size_t from = 0;;)
        {
            const size_t t = arg.find('\t', from);
            f.push_back(arg.substr(from, t == std::string::npos ? std::string::npos : t - from));
            if (t == std::string::npos)
                break;
            from = t + 1;
        }
        const bool driving = f.size() >= 8 && !f[5].empty() && f[5] != "0" && atoi(f[7].c_str()) == 0;
        WorldVehicle* cur = FindWorldVehicle(c.driveKey);
        if (!driving)
        {
            if (cur && cur->driver == c.id)
                cur->driver = 0;
            c.driveKey = 0;
            return;
        }
        const float x = static_cast<float>(atof(f[0].c_str())), y = static_cast<float>(atof(f[1].c_str()));
        const float z = static_cast<float>(atof(f[2].c_str())), heading = static_cast<float>(atof(f[3].c_str()));
        if (cur && cur->model != f[5])
        {
            if (cur->driver == c.id)
                cur->driver = 0;
            cur = nullptr;
        }
        if (!cur)
        {
            float best = 8.0f * 8.0f;
            for (WorldVehicle& v : g_worldVehicles)
            {
                if (v.model != f[5] || (v.driver && v.driver != c.id) || fabsf(v.z - z) > 6.0f)
                    continue;
                const float d = (v.x - x) * (v.x - x) + (v.y - y) * (v.y - y);
                if (d < best)
                    best = d, cur = &v;
            }
            if (!cur)
            {
                WorldVehicle v;
                v.owner = c.id;
                v.model = f[5];
                cur = &AddWorldVehicle(v);
            }
        }
        cur->driver = c.id;
        cur->x = x, cur->y = y, cur->z = z, cur->heading = heading;
        c.driveKey = cur->key;
    }

    // Under g_lock: a game left: the vehicle its player drove stays where they left it.
    void ReleaseDriving(Client& c)
    {
        if (WorldVehicle* v = FindWorldVehicle(c.driveKey); v && v->driver == c.id)
            v->driver = 0;
        c.driveKey = 0;
    }

    // VEHCLEAR <x> <y> <z> <radius> from a staff member's game (the admin menu's /clear): the parked world
    // vehicles there go for everyone, also for games that join later.
    void ClearVehicles(Client& c, const std::string& arg)
    {
        float x = 0, y = 0, z = 0, r = 0;
        if (sscanf_s(arg.c_str(), "%f\t%f\t%f\t%f", &x, &y, &z, &r) != 4 || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
            !(r > 0.0f && r <= 500.0f))
            return;
        const auto staff = [&](const std::vector<std::string>& ids) { return !c.discordId.empty() && std::find(ids.begin(), ids.end(), c.discordId) != ids.end(); };
        if (!staff(g_cfg.admins) && !staff(g_cfg.moderators))
            return;
        int n = 0;
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (auto it = g_worldVehicles.begin(); it != g_worldVehicles.end();)
            {
                const bool near_ = !it->driver && (it->x - x) * (it->x - x) + (it->y - y) * (it->y - y) + (it->z - z) * (it->z - z) < r * r;
                n += near_ ? 1 : 0;
                it = near_ ? g_worldVehicles.erase(it) : it + 1;
            }
        }
        char line[160];
        sprintf_s(line, "VEHCLEAR\t%.2f\t%.2f\t%.2f\t%.1f", x, y, z, r);
        BroadcastGames(line, c.id);
        Log(c.name + ": cleared " + std::to_string(n) + " world vehicle(s)");
    }

    // POS from a game: checked (numbers only, a few fields), kept, relayed to the other games.
    void RelayPos(Client& c, const std::string& arg)
    {
        if (arg.size() > 360)
            return;
        int fields = 1;
        for (const char ch : arg)
        {
            if (ch == '\t')
                ++fields;
            else if (!(std::isdigit(static_cast<unsigned char>(ch)) || ch == '-' || ch == '.' || ch == 'e' || ch == 'E' || ch == '+'))
                return;
        }
        if (fields < 5 || fields > 24)
            return;
        float x = 0, y = 0, z = 0, heading = 0;
        // The first four fields are the player's place in the world. A line that does not start with
        // one is dropped: it would go to every other game as it is.
        if (sscanf_s(arg.c_str(), "%f\t%f\t%f\t%f", &x, &y, &z, &heading) != 4 ||
            !WorldFloat(x) || !WorldFloat(y) || !WorldFloat(z) || !WorldFloat(heading))
            return;
        // Interest areas (many players): a move goes at full rate (20 Hz) to the players within
        // kNear metres, once a second to the others (they still see where everyone is, coarsely).
        constexpr float kNear = 400.0f;
        const std::string line = "POS\t" + std::to_string(c.id) + "\t" + c.name + "\t" + arg;
        const unsigned long long now = GetTickCount64();
        std::vector<std::shared_ptr<Client>> to;
        {
            std::lock_guard<std::mutex> l(g_lock);
            c.lastPos = arg;
            TrackDriving(c, arg);
            c.px = x;
            c.py = y;
            c.placed = true;
            for (auto& o : g_clients)
            {
                if (!o->game || o->id == c.id)
                    continue;
                const float dx = o->px - x, dy = o->py - y;
                const bool closeBy = !o->placed || dx * dx + dy * dy <= kNear * kNear;
                unsigned long long& last = o->farSent[c.id];
                if (closeBy || now - last >= 1000)
                {
                    last = now;
                    to.push_back(o);
                }
            }
        }
        for (auto& o : to)
            Send(*o, line);
    }

    int JoinedCount()
    {
        std::lock_guard<std::mutex> l(g_lock);
        return static_cast<int>(std::count_if(g_clients.begin(), g_clients.end(), [](auto& c) { return c->joined; }));
    }

    // --- Discord: whose access token a player gave (no secret: Discord says it) ---------------
    std::wstring Wide(const std::string& s)
    {
        if (s.empty())
            return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }

    std::string UrlEncode(const std::string& s)
    {
        std::string out;
        for (unsigned char c : s)
        {
            if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
                out += static_cast<char>(c);
            else
            {
                char hex[4];
                sprintf_s(hex, "%%%02X", c);
                out += hex;
            }
        }
        return out;
    }

    // An HTTPS request to discord.com; returns the body ("" on failure).
    std::string Https(const wchar_t* method, const std::wstring& path, const std::string& body, const std::wstring& headers)
    {
        std::string result;
        HINTERNET session = WinHttpOpen(L"VI-MP-Server", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session)
            return result;
        WinHttpSetTimeouts(session, 8000, 8000, 8000, 8000);
        if (HINTERNET conn = WinHttpConnect(session, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0))
        {
            if (HINTERNET req = WinHttpOpenRequest(conn, method, path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE))
            {
                if (WinHttpSendRequest(req, headers.c_str(), static_cast<DWORD>(-1), const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                                       static_cast<DWORD>(body.size()), 0) &&
                    WinHttpReceiveResponse(req, nullptr))
                {
                    char buf[4096];
                    DWORD read = 0;
                    while (result.size() < 64 * 1024 && WinHttpReadData(req, buf, sizeof(buf), &read) && read)
                        result.append(buf, read);
                }
                WinHttpCloseHandle(req);
            }
            WinHttpCloseHandle(conn);
        }
        WinHttpCloseHandle(session);
        return result;
    }

    std::string JsonString(const std::string& json, const std::string& key)
    {
        const auto k = json.find("\"" + key + "\"");
        if (k == std::string::npos)
            return {};
        auto at = json.find(':', k);
        if (at == std::string::npos)
            return {};
        ++at;
        while (at < json.size() && (json[at] == ' ' || json[at] == '\t'))
            ++at;
        if (at >= json.size() || json[at] != '"')
            return {};   // null, a number: not a string
        const auto end = json.find('"', at + 1);
        return end == std::string::npos ? std::string() : json.substr(at + 1, end - at - 1);
    }

    struct DiscordUser { std::string id, name, avatar; };

    // The player's access token (VI-MP's Discord app, scope identify) -> who they are; an empty id
    // when Discord refuses it or it was made for another app.
    DiscordUser DiscordMe(const std::string& token)
    {
        DiscordUser u;
        if (token.empty() || token.size() > 200 || token.find_first_of("\r\n\t ") != std::string::npos)
            return u;
        const std::string me = Https(L"GET", L"/api/oauth2/@me", "", L"Authorization: Bearer " + Wide(token) + L"\r\n");
        const auto app = me.find("\"application\"");
        const auto user = me.find("\"user\"");
        if (app == std::string::npos || user == std::string::npos)
            return u;
        if (JsonString(me.substr(app), "id") != g_cfg.discordClientId)
            return u;
        const std::string part = me.substr(user);
        u.id = JsonString(part, "id");
        u.name = JsonString(part, "global_name").empty() ? JsonString(part, "username") : JsonString(part, "global_name");
        u.avatar = JsonString(part, "avatar");
        return u;
    }

    // 16 random bytes as hex (the system's generator).
    std::string RandomHex()
    {
        unsigned char b[16] = {};
        BCryptGenRandom(nullptr, b, sizeof(b), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        std::string h;
        char x[3];
        for (unsigned char c : b)
        {
            sprintf_s(x, "%02x", c);
            h += x;
        }
        return h;
    }

    std::string FormValue(const std::string& form, const std::string& key)
    {
        const std::string k = key + "=";
        for (std::size_t at = 0; at < form.size();)
        {
            std::size_t end = form.find('&', at);
            if (end == std::string::npos)
                end = form.size();
            if (form.compare(at, k.size(), k) == 0)
            {
                std::string v = form.substr(at + k.size(), end - at - k.size()), out;
                for (std::size_t i = 0; i < v.size(); ++i)
                    if (v[i] == '%' && i + 2 < v.size())
                    {
                        out += static_cast<char>(std::strtol(v.substr(i + 1, 2).c_str(), nullptr, 16));
                        i += 2;
                    }
                    else
                        out += v[i] == '+' ? ' ' : v[i];
                return out;
            }
            at = end + 1;
        }
        return {};
    }

    // An http(s) request; returns the body ("" on failure).
    std::string HttpRequest(const wchar_t* method, const std::string& url, const std::string& form)
    {
        std::string result;
        std::wstring wurl = Wide(url);
        URL_COMPONENTS u{ sizeof(u) };
        wchar_t host[256] = {}, path[1024] = {};
        u.lpszHostName = host;
        u.dwHostNameLength = 256;
        u.lpszUrlPath = path;
        u.dwUrlPathLength = 1024;
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &u))
            return result;
        HINTERNET session = WinHttpOpen(L"VI-MP-Server", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session)
            return result;
        WinHttpSetTimeouts(session, 8000, 8000, 8000, 8000);
        if (HINTERNET conn = WinHttpConnect(session, host, u.nPort, 0))
        {
            if (HINTERNET req = WinHttpOpenRequest(conn, method, path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                   u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0))
            {
                if (WinHttpSendRequest(req, L"Content-Type: application/x-www-form-urlencoded\r\n", static_cast<DWORD>(-1), const_cast<char*>(form.data()),
                                       static_cast<DWORD>(form.size()), static_cast<DWORD>(form.size()), 0) &&
                    WinHttpReceiveResponse(req, nullptr))
                {
                    char buf[4096];
                    DWORD read = 0;
                    while (result.size() < 256 * 1024 && WinHttpReadData(req, buf, sizeof(buf), &read) && read)
                        result.append(buf, read);
                }
                WinHttpCloseHandle(req);
            }
            WinHttpCloseHandle(conn);
        }
        WinHttpCloseHandle(session);
        return result;
    }

    // --- Bans: bans.txt beside the exe, "<discord id>\t<name>\t<reason>\t<ip>\t<pc 1>\t<pc 2>" per line
    std::mutex g_banLock;

    std::vector<std::vector<std::string>> ReadBans()
    {
        std::vector<std::vector<std::string>> out;
        std::ifstream in(ExeDir() / "bans.txt");
        for (std::string line; std::getline(in, line);)
        {
            line = Trim(line);
            if (line.empty() || line[0] == '#')
                continue;
            std::vector<std::string> f;
            for (std::size_t from = 0;;)
            {
                const auto t = line.find('\t', from);
                f.push_back(Trim(line.substr(from, t == std::string::npos ? std::string::npos : t - from)));
                if (t == std::string::npos)
                    break;
                from = t + 1;
            }
            while (f.size() < 6)
                f.push_back({});
            out.push_back(f);
        }
        return out;
    }

    // Banned when any one of the Discord id, the IP address or the PC's hashes is in bans.txt.
    std::string BanReason(const std::string& discordId, const std::string& ip, const std::string& hw1, const std::string& hw2)
    {
        std::lock_guard<std::mutex> l(g_banLock);
        for (const auto& b : ReadBans())
        {
            const bool hit = (!discordId.empty() && b[0] == discordId) || (!ip.empty() && b[3] == ip) || (!hw1.empty() && (b[4] == hw1 || b[5] == hw1)) ||
                             (!hw2.empty() && (b[4] == hw2 || b[5] == hw2));
            if (hit)
                return b[2].empty() ? std::string("Banned from this server.") : "Banned from this server: " + b[2];
        }
        return {};
    }

    // This server's salt for the PC hashes (server.id beside the exe, made once).
    std::string g_salt;
    // WORLD <x> <y> <z> <heading> <model key hex>: the arrival point and the players' model, for the game.
    unsigned long long ModelKeyOf(const std::string& name)
    {
        // A model's key: MurmurHash3 x64 128 (seed 0) of its lower-case name, low half, as the game keys them.
        if (name.rfind("0x", 0) == 0 || name.rfind("0X", 0) == 0)
            return std::strtoull(name.c_str() + 2, nullptr, 16);
        std::string d;
        for (const char ch : name)
            d += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        const auto rotl = [](unsigned long long x, int r) { return (x << r) | (x >> (64 - r)); };
        const auto fmix = [](unsigned long long k) {
            k ^= k >> 33;
            k *= 0xff51afd7ed558ccdull;
            k ^= k >> 33;
            k *= 0xc4ceb9fe1a85ec53ull;
            k ^= k >> 33;
            return k;
        };
        const unsigned long long c1 = 0x87c37b91114253d5ull, c2 = 0x4cf5ad432745937full;
        unsigned long long h1 = 0, h2 = 0;
        const std::size_t len = d.size(), blocks = len / 16;
        const auto* data = reinterpret_cast<const unsigned char*>(d.data());
        for (std::size_t i = 0; i < blocks; ++i)
        {
            unsigned long long k1, k2;
            memcpy(&k1, data + i * 16, 8);
            memcpy(&k2, data + i * 16 + 8, 8);
            k1 *= c1; k1 = rotl(k1, 31); k1 *= c2; h1 ^= k1;
            h1 = rotl(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52dce729;
            k2 *= c2; k2 = rotl(k2, 33); k2 *= c1; h2 ^= k2;
            h2 = rotl(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495ab5;
        }
        const unsigned char* tail = data + blocks * 16;
        unsigned long long k1 = 0, k2 = 0;
        switch (len & 15)
        {
        case 15: k2 ^= static_cast<unsigned long long>(tail[14]) << 48; [[fallthrough]];
        case 14: k2 ^= static_cast<unsigned long long>(tail[13]) << 40; [[fallthrough]];
        case 13: k2 ^= static_cast<unsigned long long>(tail[12]) << 32; [[fallthrough]];
        case 12: k2 ^= static_cast<unsigned long long>(tail[11]) << 24; [[fallthrough]];
        case 11: k2 ^= static_cast<unsigned long long>(tail[10]) << 16; [[fallthrough]];
        case 10: k2 ^= static_cast<unsigned long long>(tail[9]) << 8; [[fallthrough]];
        case 9: k2 ^= static_cast<unsigned long long>(tail[8]); k2 *= c2; k2 = rotl(k2, 33); k2 *= c1; h2 ^= k2; [[fallthrough]];
        case 8: k1 ^= static_cast<unsigned long long>(tail[7]) << 56; [[fallthrough]];
        case 7: k1 ^= static_cast<unsigned long long>(tail[6]) << 48; [[fallthrough]];
        case 6: k1 ^= static_cast<unsigned long long>(tail[5]) << 40; [[fallthrough]];
        case 5: k1 ^= static_cast<unsigned long long>(tail[4]) << 32; [[fallthrough]];
        case 4: k1 ^= static_cast<unsigned long long>(tail[3]) << 24; [[fallthrough]];
        case 3: k1 ^= static_cast<unsigned long long>(tail[2]) << 16; [[fallthrough]];
        case 2: k1 ^= static_cast<unsigned long long>(tail[1]) << 8; [[fallthrough]];
        case 1: k1 ^= static_cast<unsigned long long>(tail[0]); k1 *= c1; k1 = rotl(k1, 31); k1 *= c2; h1 ^= k1; break;
        default: break;
        }
        h1 ^= len; h2 ^= len;
        h1 += h2; h2 += h1;
        h1 = fmix(h1); h2 = fmix(h2);
        h1 += h2;
        return h1;
    }
    std::string WorldLine()
    {
        float x = 0, y = 0, z = 0, h = 0;
        std::istringstream(g_cfg.spawn) >> x >> y >> z >> h;
        char line[160];
        snprintf(line, sizeof(line), "WORLD\t%.2f\t%.2f\t%.2f\t%.3f\t%llx\t%d\t%d\t", x, y, z, h, g_cfg.playerModel.empty() ? 0ull : ModelKeyOf(Trim(g_cfg.playerModel)),
                 g_cfg.ambient ? 1 : 0, g_cfg.story ? 1 : 0);
        std::string scripts = g_cfg.blockScripts;
        for (char& ch : scripts)
            if (ch == '\t' || ch == '\r' || ch == '\n')
                ch = ' ';
        return line + scripts.substr(0, 1000);
    }

    // The server's public id (16 hex digits, from server.id but not revealing it): VI-MP's cache folder for it.
    std::string PublicId()
    {
        unsigned long long h = 1469598103934665603ull;
        for (const char ch : "vimp-public-id:" + g_salt)
            h = (h ^ static_cast<unsigned char>(ch)) * 1099511628211ull;
        char out[17];
        snprintf(out, sizeof(out), "%016llx", h);
        return out;
    }
    void LoadSalt()
    {
        std::ifstream in(ExeDir() / "server.id");
        std::getline(in, g_salt);
        g_salt = Trim(g_salt);
        if (g_salt.size() < 16)
        {
            g_salt = RandomHex();
            std::ofstream(ExeDir() / "server.id", std::ios::trunc) << g_salt << "\n";
        }
    }

    void WriteBans(const std::vector<std::vector<std::string>>& bans)
    {
        std::ofstream out(ExeDir() / "bans.txt", std::ios::trunc);
        out << "# Banned players: <discord id> <tab> <name> <tab> <reason> <tab> <ip> <tab> <pc 1> <tab> <pc 2>. Console: ban, unban, bans.\n";
        for (const auto& b : bans)
            out << b[0] << '\t' << b[1] << '\t' << b[2] << '\t' << b[3] << '\t' << b[4] << '\t' << b[5] << '\n';
    }

    // --- The master server list (with "master = 1") ----------------------------------------------
    struct Listed { std::string address, name, mode, players, maxPlayers, access; std::time_t seen = 0; std::string version; };
    std::mutex g_listLock;
    std::map<std::string, Listed> g_listed;

    // Asks ip:port for its INFO line (the master checks a server answers before listing it).
    std::string ProbeInfo(const std::string& ip, int port)
    {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(ip.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
            return {};
        std::string line;
        SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (s != INVALID_SOCKET)
        {
            DWORD timeout = 4000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            if (connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen)) == 0)
            {
                send(s, "INFO\n", 5, 0);
                char chunk[1024];
                for (int n; line.find('\n') == std::string::npos && line.size() < 8192 && (n = recv(s, chunk, sizeof(chunk), 0)) > 0;)
                    line.append(chunk, n);
            }
            closesocket(s);
        }
        freeaddrinfo(res);
        if (const auto nl = line.find('\n'); nl != std::string::npos)
            line.erase(nl);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        return line.rfind("INFO\t", 0) == 0 ? line : std::string();
    }

    // The master list's bans: banned_servers.txt beside Launch Server.exe, one "ip" or "ip:port" a line
    // (# comments). Read at each heartbeat, so an edit applies at once; a banned server is never listed.
    bool MasterBanned(const std::string& ip, int port)
    {
        std::ifstream in(ExeDir() / "banned_servers.txt");
        const std::string full = ip + ":" + std::to_string(port);
        for (std::string line; std::getline(in, line);)
        {
            line = Trim(line.substr(0, line.find('#')));
            if (!line.empty() && (line == ip || line == full))
                return true;
        }
        return false;
    }

    // One HTTP request: POST /heartbeat (port) -> "OK" when the server answers INFO;
    // GET /list -> one line per server seen in the last 3 minutes:
    // "S\t<address>\t<name>\t<mode>\t<players>\t<max>\t<open|password>\t<version>" (version: VI-MP's, empty before 0.1.1).
    void MasterRequest(SOCKET s, std::string peer)
    {
        DWORD timeout = 10000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        std::string req;
        char chunk[2048];
        std::size_t headEnd = std::string::npos, need = 0;
        for (;;)
        {
            const int n = recv(s, chunk, sizeof(chunk), 0);
            if (n <= 0)
                break;
            req.append(chunk, n);
            if (req.size() > 16 * 1024)
                break;
            if (headEnd == std::string::npos && (headEnd = req.find("\r\n\r\n")) != std::string::npos)
            {
                std::string lower = req.substr(0, headEnd);
                std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                const auto cl = lower.find("content-length:");
                need = headEnd + 4 + (cl == std::string::npos ? 0 : static_cast<std::size_t>(std::atoi(lower.c_str() + cl + 15)));
            }
            if (headEnd != std::string::npos && req.size() >= need)
                break;
        }
        std::string answer = "FAIL\tbad request";
        if (headEnd != std::string::npos)
        {
            const std::string first = req.substr(0, req.find("\r\n"));
            const std::string body = req.substr(headEnd + 4);
            const std::time_t now = std::time(nullptr);
            if (first.rfind("POST /heartbeat ", 0) == 0)
            {
                const int port = std::atoi(FormValue(body, "port").c_str());
                const std::string info = port > 0 && port < 65536 && !MasterBanned(peer, port) ? ProbeInfo(peer, port) : std::string();
                if (MasterBanned(peer, port))
                    answer = "FAIL\tthis server is banned from the VI-MP server list (it does not respect the terms)";
                else if (info.empty())
                    answer = "FAIL\tyour server does not answer on " + peer + ":" + std::to_string(port) + " (open the port in your router and firewall)";
                else
                {
                    std::vector<std::string> f;
                    for (std::size_t from = 0;;)
                    {
                        const auto t = info.find('\t', from);
                        f.push_back(info.substr(from, t == std::string::npos ? std::string::npos : t - from));
                        if (t == std::string::npos)
                            break;
                        from = t + 1;
                    }
                    while (f.size() < 11)
                        f.push_back({});
                    Listed e{ peer + ":" + std::to_string(port), Clean(f[3], 64), Clean(f[4], 32), f[1], f[2], f[5] == "password" ? "password" : "open", now, Clean(f[10], 32) };
                    std::lock_guard<std::mutex> l(g_listLock);
                    if (!g_listed.count(e.address))
                        Log("master list: " + e.name + " (" + e.address + ") is listed");
                    g_listed[e.address] = e;
                    answer = "OK";
                }
            }
            else if (first.rfind("GET /list", 0) == 0 || first.rfind("POST /list", 0) == 0)
            {
                answer = "OK\n";
                std::lock_guard<std::mutex> l(g_listLock);
                for (auto it = g_listed.begin(); it != g_listed.end();)
                {
                    if (now - it->second.seen > 180)
                    {
                        it = g_listed.erase(it);
                        continue;
                    }
                    const Listed& e = it->second;
                    answer += "S\t" + e.address + "\t" + e.name + "\t" + e.mode + "\t" + e.players + "\t" + e.maxPlayers + "\t" + e.access + "\t" + e.version + "\n";
                    ++it;
                }
            }
        }
        const std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nConnection: close\r\nContent-Length: " +
                                  std::to_string(answer.size()) + "\r\n\r\n" + answer;
        send(s, reply.data(), static_cast<int>(reply.size()), 0);
        closesocket(s);
    }

    void MasterService()
    {
        SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(static_cast<u_short>(g_cfg.masterPort));
        a.sin_addr.s_addr = INADDR_ANY;
        if (l == INVALID_SOCKET || bind(l, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(l, 32) != 0)
        {
            Log("master list: could not listen on TCP " + std::to_string(g_cfg.masterPort));
            return;
        }
        Log("master server list on TCP " + std::to_string(g_cfg.masterPort) + " (GET /list)");
        for (;;)
        {
            sockaddr_in from{};
            int len = sizeof(from);
            SOCKET s = accept(l, reinterpret_cast<sockaddr*>(&from), &len);
            if (s == INVALID_SOCKET)
                continue;
            char ip[64] = {};
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
            std::thread(MasterRequest, s, std::string(ip)).detach();
        }
    }

    // --- Resources: what the scripts may ask of the server --------------------------------
    std::shared_ptr<Client> FindPlayer(int id, bool game = false)
    {
        std::lock_guard<std::mutex> l(g_lock);
        for (auto& c : g_clients)
            if (c->id == id && c->game == game && (game || !c->name.empty()))
                return c;
        return nullptr;
    }

    // A player's id from "<id>" or their name (case ignored): 0 when none.
    int PlayerId(const std::string& who)
    {
        if (!who.empty() && who.find_first_not_of("0123456789") == std::string::npos && who.size() < 10)
            return std::atoi(who.c_str());
        std::string want = who;
        std::transform(want.begin(), want.end(), want.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        std::lock_guard<std::mutex> l(g_lock);
        for (auto& c : g_clients)
        {
            std::string name = c->name;
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            if (!c->game && c->joined && name == want)
                return c->id;
        }
        return 0;
    }

    std::string OneLine(std::string s)
    {
        for (char& ch : s)
            if (ch == '\t' || ch == '\n' || ch == '\r')
                ch = ' ';
        return s;
    }

    void ConsoleCommand(const std::string& line);

    struct ServerHost : vimp::script::Host
    {
        std::vector<int> Players() override
        {
            std::vector<int> ids;
            std::lock_guard<std::mutex> l(g_lock);
            for (auto& c : g_clients)
                if (c->joined && !c->game)
                    ids.push_back(c->id);
            std::sort(ids.begin(), ids.end());
            return ids;
        }
        std::string PlayerName(int id) override
        {
            const auto c = FindPlayer(id);
            return c ? c->name : std::string();
        }
        std::vector<std::string> PlayerIdentifiers(int id) override
        {
            std::vector<std::string> out;
            if (const auto c = FindPlayer(id))
            {
                if (!c->discordId.empty())
                    out.push_back("discord:" + c->discordId);
                out.push_back("ip:" + c->address);
            }
            return out;
        }
        std::string PlayerEndpoint(int id) override
        {
            const auto c = FindPlayer(id);
            return c ? c->address : std::string();
        }
        bool PlayerPosition(int id, float& x, float& y, float& z) override
        {
            const auto g = FindPlayer(id, true);
            if (!g)
                return false;
            std::string pos;
            {
                std::lock_guard<std::mutex> l(g_lock);
                pos = g->lastPos;
            }
            return sscanf_s(pos.c_str(), "%f\t%f\t%f", &x, &y, &z) == 3;
        }
        void DropPlayer(int id, const std::string& reason) override
        {
            if (const auto c = FindPlayer(id))
            {
                c->dropReason = OneLine(reason);
                Send(*c, "KICK\t" + c->dropReason);
                shutdown(c->socket, SD_BOTH);
            }
            // Its game too: VI-MP.asi closes the game with the reason (no silent reconnect).
            if (const auto g = FindPlayer(id, true))
            {
                Send(*g, "KICK\t" + OneLine(reason));
                shutdown(g->socket, SD_BOTH);
            }
        }
        void ClientEvent(int target, const std::string& name, const std::string& argsJson) override
        {
            // Lobby clients ignore events they do not know (they show CHAT lines, sent by Chat()).
            const std::string line = "EVENT\t" + OneLine(name) + "\t" + OneLine(argsJson);
            if (target < 0)
                Broadcast(line);
            else if (const auto c = FindPlayer(target))
                Send(*c, line);
            // The same to the player's game, for its client scripts (VI-MP.asi's Lua).
            const std::string game = "CEVENT\t" + OneLine(name) + "\t" + OneLine(argsJson);
            if (target < 0)
                BroadcastGames(game, -1);
            else if (const auto g = FindPlayer(target, true))
                Send(*g, game);
        }
        void ClientResource(const std::string& name, bool started) override
        {
            if (!started)
            {
                BroadcastGames("CSTOP\t" + name, -1);
                return;
            }
            for (const std::string& line : ClientScriptLines(name))
                BroadcastGames(line, -1);
        }
        void Chat(int target, const std::string& author, const std::string& text) override
        {
            const std::string line = "CHAT\t" + Clean(OneLine(author), 48) + "\t" + Clean(OneLine(text), 400);
            if (target < 0)
                Broadcast(line);
            else if (const auto c = FindPlayer(target))
                Send(*c, line);
            else if (target == 0)
                Log("[chat to console] " + author + ": " + text);
        }
        void Log(const std::string& line) override { ::Log(line); }
        std::string Convar(const std::string& name, const std::string& fallback) override
        {
            if (const auto it = g_convars.find(name); it != g_convars.end())
                return it->second;
            if (name == "sv_hostname") return g_cfg.name;
            if (name == "sv_maxclients" || name == "sv_maxClients") return std::to_string(g_cfg.maxPlayers);
            if (name == "sv_projectDesc") return g_cfg.motd;
            if (name == "gametype") return g_cfg.mode;
            return fallback;
        }
        void Console(const std::string& line) override { ConsoleCommand(line); }
    } g_host;

    // "/<command> ..." typed by a player in the chat.
    void PlayerCommand(Client& c, const std::string& line)
    {
        std::string name = line.substr(0, line.find(' '));
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        Log("[command] " + c.name + ": /" + line);
        if (vimp::script::Command(c.id, line))
            return;
        if (name == "help")
        {
            std::string list;
            for (const std::string& cmd : vimp::script::Commands())
                if (cmd.find(' ') == std::string::npos)
                    list += (list.empty() ? "/" : ", /") + cmd;
            const std::string text = list.empty() ? std::string("No commands on this server.") : "Commands: " + list;
            Send(c, "CHAT\t*\t" + text);
            ChatToGames(c.id, "*", text);
            return;
        }
        Send(c, "CHAT\t*\tUnknown command /" + name + " (type /help).");
        ChatToGames(c.id, "*", "Unknown command /" + name + " (type /help).");
    }

    // A chat line a player typed, in the lobby (CHAT) or in the game (the chat resource's
    // _chat:messageEntered): "/..." is a command, the rest goes to everyone unless a resource cancels it.
    void PlayerChat(Client& c, const std::string& typed)
    {
        const std::string text = Clean(typed, 200);
        if (text.size() > 1 && text[0] == '/')
            PlayerCommand(c, text.substr(1));
        else if (!text.empty() && vimp::script::ChatMessage(c.id, c.name, text))
        {
            Log("[chat] " + c.name + ": " + text);
            BroadcastChat(c.name, text);
        }
    }

    // The last string of a JSON array (_chat:messageEntered's message), unescaped; "" when none.
    std::string LastJsonString(const std::string& json)
    {
        std::string last, cur;
        int depth = 0;
        for (std::size_t i = 0; i < json.size(); ++i)
        {
            const char ch = json[i];
            if (ch == '[' || ch == '{')
                ++depth;
            else if (ch == ']' || ch == '}')
                --depth;
            else if (ch == '"')
            {
                cur.clear();
                for (++i; i < json.size() && json[i] != '"'; ++i)
                {
                    if (json[i] != '\\' || i + 1 >= json.size())
                    {
                        cur += json[i];
                        continue;
                    }
                    const char e = json[++i];
                    if (e == 'n' || e == 'r' || e == 't') cur += ' ';
                    else if (e == 'u' && i + 4 < json.size())
                    {
                        const unsigned v = static_cast<unsigned>(std::strtoul(json.substr(i + 1, 4).c_str(), nullptr, 16));
                        i += 4;
                        if (v < 0x80) cur += static_cast<char>(v);
                        else if (v < 0x800) { cur += static_cast<char>(0xC0 | (v >> 6)); cur += static_cast<char>(0x80 | (v & 0x3F)); }
                        else { cur += static_cast<char>(0xE0 | (v >> 12)); cur += static_cast<char>(0x80 | ((v >> 6) & 0x3F)); cur += static_cast<char>(0x80 | (v & 0x3F)); }
                    }
                    else cur += e;
                }
                if (depth == 1)
                    last = cur;
            }
        }
        return last;
    }

    // The server's console (and ExecuteCommand from a resource): its own commands, then the resources'.
    // --- Test bots (console "bot"): fake players beside a player in game, so one person can check that the
    // others are drawn and move. They exist only as POS lines to the games, in the same full form a real game
    // sends (its clock, velocity, flags: the smooth path), 20 a second.
    //   bot [name]          walks a 6 m circle          bot run [name]     runs a 12 m circle
    //   bot drive [name]    drives a 25 m circle in the vehicle model the player last drove (or any world vehicle)
    //   bot lag             the next bots' lines come in bursts (as on a bad connection)     bot clear
    struct Bot { int id; std::string name; double cx, cy, cz, angle, radius, speed; std::string model; bool lag; };
    std::mutex g_botLock;
    std::vector<Bot> g_bots;
    bool g_botLag = false;

    void BotThread()
    {
        constexpr double kStep = 0.05, kTwoPi = 2 * 3.14159265358979;
        for (unsigned tick = 0;; ++tick)
        {
            Sleep(50);
            std::vector<Bot> bots;
            {
                std::lock_guard<std::mutex> l(g_botLock);
                for (Bot& b : g_bots)
                    b.angle = std::fmod(b.angle + b.speed * kStep / b.radius, kTwoPi);
                bots = g_bots;
            }
            const unsigned long long clock = GetTickCount64();
            for (const Bot& b : bots)
            {
                if (b.lag && tick % 6 < 3)
                    continue;   // half the lines dropped in bursts of 150 ms: the copies must stay smooth anyway
                const double x = b.cx + b.radius * std::cos(b.angle), y = b.cy + b.radius * std::sin(b.angle);
                // Going round anticlockwise: velocity (-sin a, cos a) * speed; the game's heading for that
                // direction (facing -sin h, cos h, radians) is the angle itself.
                const double vx = -std::sin(b.angle) * b.speed, vy = std::cos(b.angle) * b.speed;
                const bool driving = !b.model.empty();
                char line[320];
                sprintf_s(line, "POS\t%d\t%s\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%s\t200\t0\t%llu\t%.3f\t%.3f\t0.000\t0.00\t0.00\t0.00\t%d", b.id, b.name.c_str(), x, y,
                          b.cz, b.angle, b.speed, driving ? b.model.c_str() : "0", clock, vx, vy, driving ? 9 : 8);   // 8: height not known, keep to the ground
                BroadcastGames(line, -1);
            }
        }
    }

    void BotCommand(const std::string& raw)
    {
        static std::once_flag started;
        std::string arg = Trim(raw), mode = "walk";
        const std::string first = arg.substr(0, arg.find(' '));
        if (first == "clear" || first == "remove")
        {
            std::vector<Bot> gone;
            {
                std::lock_guard<std::mutex> l(g_botLock);
                gone.swap(g_bots);
            }
            for (const Bot& b : gone)
                BroadcastGames("GONE\t" + std::to_string(b.id), -1);
            Log(std::to_string(gone.size()) + " test bot(s) removed");
            return;
        }
        if (first == "lag")
        {
            g_botLag = !g_botLag;
            Log(std::string("bot lag ") + (g_botLag ? "on: the next bots send in bursts" : "off"));
            return;
        }
        if (first == "walk" || first == "run" || first == "drive")
        {
            mode = first;
            arg = arg.size() > first.size() ? Trim(arg.substr(first.size())) : std::string();
        }
        std::string pos, nearName, model;
        int nearId = 0;
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (auto& c : g_clients)
                if (c->game && !c->lastPos.empty())
                {
                    pos = c->lastPos;
                    nearName = c->name;
                    nearId = c->id;
                    break;
                }
            // The vehicle to drive: the one this player made or drove last, else any world vehicle.
            for (auto it = g_worldVehicles.rbegin(); it != g_worldVehicles.rend() && model.empty(); ++it)
                if (it->owner == nearId)
                    model = it->model;
            if (model.empty() && !g_worldVehicles.empty())
                model = g_worldVehicles.back().model;
        }
        float x = 0, y = 0, z = 0;
        if (pos.empty() || sscanf_s(pos.c_str(), "%f\t%f\t%f", &x, &y, &z) != 3)
        {
            Log("bot: nobody is in the game yet (press Play in VI-MP first)");
            return;
        }
        if (mode == "drive" && model.empty())
        {
            Log("bot drive: no vehicle known yet: make one (F1 > Vehicles, or /car) or drive one, then try again");
            return;
        }
        const double radius = mode == "drive" ? 25.0 : mode == "run" ? 12.0 : 6.0;
        const double speed = mode == "drive" ? 12.0 : mode == "run" ? 5.5 : 1.4;
        std::call_once(started, [] { std::thread(BotThread).detach(); });
        // The circle's centre beside the player: the bot starts at the player's side, never on them.
        // Each bot starts a little further round its circle: two drive bots no longer share the same place.
        static int botCount = 0;
        const double start = 3.14159265358979 + 1.1 * (botCount++ % 5);
        Bot b{ ++g_nextId, Clean(arg.empty() ? "Bot" : arg, 24), x + radius + 3.0, y, z, start, radius, speed,
               mode == "drive" ? model : std::string(), g_botLag };
        if (b.name.empty())
            b.name = "Bot";
        {
            std::lock_guard<std::mutex> l(g_botLock);
            b.name += " " + std::to_string(g_bots.size() + 1);
            g_bots.push_back(b);
        }
        Log("test bot \"" + b.name + "\" (id " + std::to_string(b.id) + ") " + (mode == "drive" ? "drives" : mode == "run" ? "runs" : "walks") +
            " a " + std::to_string(static_cast<int>(radius)) + " m circle beside " + nearName + (b.lag ? " (lag)" : "") +
            "; \"bot clear\" removes the bots");
    }

    void ConsoleCommand(const std::string& raw)
    {
        const std::string line = Trim(raw);
        if (line.empty())
            return;
        std::string cmd = line.substr(0, line.find(' '));
        std::transform(cmd.begin(), cmd.end(), cmd.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const std::string arg = line.size() > cmd.size() ? Trim(line.substr(cmd.size())) : std::string();
        if (cmd == "help")
        {
            Log("console: help, status, say <text>, kick <id> [reason], ban <id | discord id> [reason], unban <discord id | ip>, bans, bot [walk|run|drive] [name] | bot lag | bot clear (test players), start | stop | restart | ensure <resource>, resources, refresh, quit");
            std::string list;
            for (const std::string& c : vimp::script::Commands())
                list += (list.empty() ? "" : ", ") + c;
            if (!list.empty())
                Log("resource commands: " + list);
        }
        else if (cmd == "status")
        {
            const auto ids = g_host.Players();
            Log(std::to_string(ids.size()) + "/" + std::to_string(g_cfg.maxPlayers) + " players on \"" + g_cfg.name + "\" (TCP " + std::to_string(g_cfg.port) + ")");
            for (const int id : ids)
                Log("  [" + std::to_string(id) + "] " + g_host.PlayerName(id) + "  " + g_host.PlayerEndpoint(id) + (FindPlayer(id, true) ? "  in game" : "  in the lobby"));
        }
        else if (cmd == "ban" && !arg.empty())
        {
            // ban <player id | discord id> [reason]
            const std::string who = arg.substr(0, arg.find(' '));
            const std::string reason = arg.size() > who.size() ? Trim(arg.substr(who.size())) : std::string();
            std::string discordId = who, name, ip, hw1, hw2;
            const auto c = who.size() < 10 || who.find_first_not_of("0123456789") != std::string::npos ? FindPlayer(PlayerId(who)) : nullptr;
            if (c)
            {
                discordId = c->discordId;
                name = c->name;
                ip = c->address;
                hw1 = c->hw1;
                hw2 = c->hw2;
            }
            else if (who.find_first_not_of("0123456789") != std::string::npos)
                discordId.clear();
            if (discordId.empty() && ip.empty())
                Log("ban: " + who + " is not a player id (see status) or a Discord id");
            else
            {
                {
                    std::lock_guard<std::mutex> l(g_banLock);
                    auto bans = ReadBans();
                    if (!discordId.empty())
                        bans.erase(std::remove_if(bans.begin(), bans.end(), [&](auto& b) { return b[0] == discordId; }), bans.end());
                    bans.push_back({ discordId, name, OneLine(reason), ip, hw1, hw2 });
                    WriteBans(bans);
                }
                Log("banned " + (name.empty() ? discordId : name) + ": Discord " + (discordId.empty() ? "-" : discordId) + ", IP " + (ip.empty() ? "-" : ip) +
                    ", PC " + (hw1.empty() && hw2.empty() ? "-" : "yes"));
                std::vector<std::shared_ptr<Client>> hit;
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    for (auto& o : g_clients)
                        if (!o->game && ((!discordId.empty() && o->discordId == discordId) || (!ip.empty() && o->address == ip) ||
                                         (!hw1.empty() && o->hw1 == hw1) || (!hw2.empty() && o->hw2 == hw2)))
                            hit.push_back(o);
                }
                for (auto& o : hit)   // (and the same PC / IP under another account)
                    g_host.DropPlayer(o->id, reason.empty() ? "Banned from this server." : "Banned from this server: " + reason);
            }
        }
        else if (cmd == "unban" && !arg.empty())
        {
            std::lock_guard<std::mutex> l(g_banLock);
            auto bans = ReadBans();
            const auto before = bans.size();
            // unban <discord id | ip>: every line with it goes (its IP and PC with it).
            bans.erase(std::remove_if(bans.begin(), bans.end(), [&](auto& b) { return b[0] == arg || b[3] == arg; }), bans.end());
            WriteBans(bans);
            Log(bans.size() < before ? "unbanned " + arg : "unban: " + arg + " is not banned");
        }
        else if (cmd == "bans")
        {
            std::lock_guard<std::mutex> l(g_banLock);
            const auto bans = ReadBans();
            Log(std::to_string(bans.size()) + " banned");
            for (const auto& b : bans)
                Log("  " + (b[0].empty() ? std::string("-") : b[0]) + "  " + b[1] + "  IP " + (b[3].empty() ? std::string("-") : b[3]) + (b[2].empty() ? "" : "  (" + b[2] + ")"));
        }
        else if (cmd == "bot" || cmd == "bots")
            BotCommand(arg);
        else if (cmd == "say" && !arg.empty())
            BroadcastChat("Console", Clean(arg, 200));
        else if (cmd == "kick" && !arg.empty())
        {
            // kick <player id | name> [reason]
            const auto sp = arg.find(' ');
            const int id = PlayerId(arg.substr(0, sp));
            if (!FindPlayer(id))
                Log("kick: no player " + arg.substr(0, sp));
            else
                g_host.DropPlayer(id, sp == std::string::npos ? "Kicked by the server." : Trim(arg.substr(sp + 1)));
        }
        else if ((cmd == "start" || cmd == "ensure") && !arg.empty())
        {
            if (cmd == "ensure")
                vimp::script::Restart(arg);
            else
                vimp::script::Start(arg);
        }
        else if (cmd == "stop" && !arg.empty())
        {
            if (!vimp::script::Stop(arg))
                Log("stop: " + arg + " is not running");
        }
        else if (cmd == "restart" && !arg.empty())
            vimp::script::Restart(arg);
        else if (cmd == "resources" || cmd == "refresh")
        {
            std::string running, available;
            for (const auto& r : vimp::script::Running())
                running += (running.empty() ? "" : ", ") + r;
            for (const auto& r : vimp::script::Available())
                available += (available.empty() ? "" : ", ") + r;
            Log("resources running: " + (running.empty() ? std::string("none") : running));
            Log("resources in the folder: " + (available.empty() ? std::string("none") : available));
        }
        else if (cmd == "quit" || cmd == "exit")
        {
            Log("stopping the server");
            vimp::script::Shutdown();
            std::exit(0);
        }
        else if (!vimp::script::Command(0, line))
            Log("unknown command: " + cmd + " (type help)");
    }

    // --- One client ---------------------------------------------------------------------
    void Serve(std::shared_ptr<Client> c)
    {
        std::string buffer;
        char chunk[1024];
        bool helloed = false;
        for (;;)
        {
            const int n = recv(c->socket, chunk, sizeof(chunk), 0);
            if (n <= 0)
                break;
            buffer.append(chunk, n);
            if (buffer.size() > 128 * 1024)   // a client script's event can carry up to 64 KB (SEVENT)
                break;   // a line that never ends
            for (auto nl = buffer.find('\n'); nl != std::string::npos; nl = buffer.find('\n'))
            {
                std::string line = buffer.substr(0, nl);
                buffer.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                const auto tab = line.find('\t');
                const std::string cmd = line.substr(0, tab);
                const std::string arg = tab == std::string::npos ? std::string() : line.substr(tab + 1);
                if (cmd == "INFO")
                {
                    // A hidden server (public = 0) does not show in server lists.
                    if (g_cfg.listed)
                    {
                        std::string ids;
                        {
                            std::lock_guard<std::mutex> l(g_lock);
                            for (auto& o : g_clients)
                                if (o->joined && !o->discordId.empty())
                                    ids += (ids.empty() ? "" : ",") + o->discordId;
                        }
                        Send(*c, "INFO\t" + std::to_string(JoinedCount()) + "\t" + std::to_string(g_cfg.maxPlayers) + "\t" + g_cfg.name + "\t" + g_cfg.mode +
                                     "\t" + (g_cfg.password.empty() ? "open" : "password") + "\t" + ids + "\t" +
                                     (g_cfg.description.empty() ? g_cfg.motd : g_cfg.description) + "\t" + g_cfg.country + "\t" + ResourceList() + "\t" +
                                     VI_MP_VERSION_STR);   // the VI-MP version it runs, for the server list
                    }
                    goto done;
                }
                if (cmd == "GAME" && !helloed && !c->game)
                {
                    helloed = true;
                    NoReceiveTimeout(c->socket);
                    if (!AttachGame(*c, Trim(arg)))
                    {
                        Send(*c, "GAMEFAIL\tUnknown session: join the server from VI-MP first.");
                        goto done;
                    }
                    Log(c->name + ": game connected from " + c->address);
                    Send(*c, WorldLine());
                    continue;
                }
                if (cmd == "POS" && c->game)
                {
                    RelayPos(*c, arg);
                    continue;
                }
                if (cmd == "DMG" && c->game)
                {
                    // The damage of the car this player drives: 12 hex digits (doors, tyres, windows, health).
                    if (arg.size() == 12 && arg.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos)
                    {
                        {
                            std::lock_guard<std::mutex> l(g_lock);
                            c->damage = arg;
                        }
                        BroadcastGames("DMG\t" + std::to_string(c->id) + "\t" + arg, c->id);
                    }
                    continue;
                }
                if (cmd == "LOOK" && c->game)
                {
                    // The car this player drives: preset<TAB>items, hex. Kept for games that join later, passed on.
                    const bool ok = !arg.empty() && arg.size() <= 2048 &&
                                    arg.find_first_not_of("0123456789abcdefABCDEF,\t") == std::string::npos;
                    if (ok)
                    {
                        {
                            std::lock_guard<std::mutex> l(g_lock);
                            c->look = arg;
                        }
                        BroadcastGames("LOOK\t" + std::to_string(c->id) + "\t" + arg, c->id);
                    }
                    continue;
                }
                if (cmd == "CHAR" && c->game)
                {
                    SetCharacter(*c, arg);
                    continue;
                }
                if (cmd == "OUTFIT" && c->game)
                {
                    // The player's clothes: "hash:variant,..." in hex, at most 96 items. Kept for games that join
                    // later and passed on to the others.
                    const bool ok = !arg.empty() && arg.size() <= 2048 &&
                                    arg.find_first_not_of("0123456789abcdefABCDEF:,") == std::string::npos;
                    if (ok)
                    {
                        {
                            std::lock_guard<std::mutex> l(g_lock);
                            c->outfit = arg;
                        }
                        BroadcastGames("OUTFIT\t" + std::to_string(c->id) + "\t" + arg, c->id);
                    }
                    continue;
                }
                if (cmd == "VEH" && c->game)
                {
                    RelayVehicle(*c, arg);
                    continue;
                }
                if (cmd == "VEHCLEAR" && c->game)
                {
                    ClearVehicles(*c, arg);
                    continue;
                }
                // SEVENT <name> <json array>: a client script's TriggerServerEvent (run only if a resource
                // registered it with RegisterNetEvent). Two hundred a second at most.
                if (cmd == "SEVENT" && c->game)
                {
                    const ULONGLONG nowMs = GetTickCount64();
                    if (nowMs - c->eventWindow > 1000)
                    {
                        c->eventWindow = nowMs;
                        c->events = 0;
                    }
                    const auto tab2 = arg.find('\t');
                    if (++c->events <= 200 && arg.size() <= 64 * 1024)
                    {
                        const std::string name = arg.substr(0, tab2);
                        const std::string json = tab2 == std::string::npos ? std::string("[]") : arg.substr(tab2 + 1);
                        // The chat resource's line typed in the game: the same as the lobby's CHAT.
                        if (name == "_chat:messageEntered")
                        {
                            if (const auto lobby = FindPlayer(c->id); lobby && lobby->joined && c->events <= 10)
                                PlayerChat(*lobby, LastJsonString(json));
                            continue;
                        }
                        if (!vimp::script::NetEvent(c->id, name, json) && c->events == 1)
                            Log(c->name + ": event " + name + " from the game is not registered by any resource (RegisterNetEvent)");
                    }
                    continue;
                }
                // HIT <victim id> <damage> [<weapon spec hash>]: this game hurt the victim's copy; the
                // resources may change the damage (VI-MPWeapons: per weapon) or cancel it; the victim's
                // game takes it (HURT <attacker id> <damage>). Capped, a hundred hits a second at most.
                if (cmd == "HIT" && c->game)
                {
                    int victim = 0, damage = 0;
                    unsigned weapon = 0;
                    const int got = sscanf_s(arg.c_str(), "%d\t%d\t%u", &victim, &damage, &weapon);
                    // A player hurt by the world (fall, crash, fire, water): sent as a hit on themselves with no
                    // weapon. It goes to the resources as a hit from player 0, then back to that player.
                    const bool world = got >= 2 && victim == c->id && (got < 3 || weapon == 0);
                    const int attacker = world ? 0 : c->id;
                    if (got >= 2 && (victim != c->id || world) && damage > 0)
                        damage = vimp::script::PlayerHit(attacker, victim, got >= 3 ? weapon : 0u, damage);
                    if (got >= 2 && (victim != c->id || world) && damage > 0)
                    {
                        const ULONGLONG now = GetTickCount64();
                        if (now - c->hitWindow > 1000)
                            c->hitWindow = now, c->hits = 0;
                        if (++c->hits <= 100)
                        {
                            std::vector<std::shared_ptr<Client>> all;
                            {
                                std::lock_guard<std::mutex> l(g_lock);
                                all = g_clients;
                            }
                            for (auto& v : all)
                                if (v->game && v->id == victim)
                                    Send(*v, "HURT\t" + std::to_string(attacker) + "\t" + std::to_string(damage > 500 ? 500 : damage));
                        }
                    }
                    continue;
                }
                if (cmd == "ADMIN" && c->game)
                {
                    // The game's admin menu: kick / ban <id> [reason], for this server's staff only.
                    const std::string what = arg.substr(0, arg.find('\t')), rest = arg.find('\t') == std::string::npos ? std::string() : Trim(arg.substr(arg.find('\t') + 1));
                    if (!IsListed(*c, g_cfg.admins) && !IsListed(*c, g_cfg.moderators))
                        Send(*c, "ADMINMSG\tNot staff on this server.");
                    else if (what == "bans")
                    {
                        // The ban list, back to the menu (Discord id, name, IP), the first 20.
                        std::vector<std::vector<std::string>> bans;
                        {
                            std::lock_guard<std::mutex> l(g_banLock);
                            bans = ReadBans();
                        }
                        Send(*c, "ADMINMSG\t" + std::to_string(bans.size()) + " banned (unban <Discord id or IP>)");
                        for (std::size_t i = 0; i < bans.size() && i < 20; ++i)
                            Send(*c, "ADMINMSG\t  " + (bans[i][0].empty() ? std::string("-") : bans[i][0]) + "  " + Clean(bans[i][1], 40) + "  IP " +
                                         (bans[i][3].empty() ? std::string("-") : bans[i][3]));
                    }
                    else if ((what == "kick" || what == "ban" || what == "unban") && !rest.empty())
                    {
                        Log(c->name + " (staff, Discord " + c->discordId + "): " + what + " " + rest);
                        ConsoleCommand(what + " " + rest);
                        Send(*c, "ADMINMSG\tDone: " + what + " " + rest);
                    }
                    else
                        Send(*c, "ADMINMSG\tUse: kick <id> [reason]  /  ban <id> [reason]  /  bans  /  unban <Discord id or IP>");
                    continue;
                }
                if (cmd == "HELLO" && !helloed)
                {
                    helloed = true;
                    NoReceiveTimeout(c->socket);
                    // HELLO <protocol> <name> [<password>] [<VI-MP's version>]
                    std::vector<std::string> f;
                    for (std::size_t from = 0;;)
                    {
                        const auto t = arg.find('\t', from);
                        f.push_back(arg.substr(from, t == std::string::npos ? std::string::npos : t - from));
                        if (t == std::string::npos)
                            break;
                        from = t + 1;
                    }
                    c->name = Clean(f.size() > 1 ? f[1] : f[0], 24);
                    if (c->name.empty())
                        c->name = "Player";
                    // The same VI-AIO version on both sides, else refused, saying which side to update.
                    {
                        const std::string theirs = f.size() > 3 ? Trim(f[3]) : std::string();
                        const std::string ours = std::string(VI_VERSION_STR) + "-" + VI_SYNC_REV;
                        if (theirs != ours)
                        {
                            const auto parts = [](const std::string& v) {
                                int a = 0, b = 0, d = 0;
                                sscanf(v.c_str(), "%d.%d.%d", &a, &b, &d);
                                return a * 1000000 + b * 1000 + d;
                            };
                            const bool clientOld = theirs.empty() || parts(theirs) < parts(ours) || (parts(theirs) == parts(ours) && theirs < ours);
                            Send(*c, std::string("KICK\tVersion mismatch: this server runs VI-AIO ") + ours + ", you have " + (theirs.empty() ? std::string("an older one") : theirs) +
                                         (clientOld ? ". Update VI-AIO to join." : ". The server must be updated: tell its owner.") +
                                         "  /  Versions différentes : ce serveur est en VI-AIO " + ours + ", vous avez " + (theirs.empty() ? std::string("une version plus ancienne") : theirs) +
                                         (clientOld ? ". Mettez VI-AIO à jour pour rejoindre." : ". Le serveur doit être mis à jour : prévenez son propriétaire."));
                            Log(c->name + " from " + c->address + ": refused, version " + (theirs.empty() ? "older" : theirs) + " (server " + ours + ")");
                            goto done;
                        }
                    }
                    if (!g_cfg.password.empty() && (f.size() < 3 || f[2] != g_cfg.password))
                    {
                        Send(*c, "KICK\tWrong or missing password (address: password@ip:port).");
                        Log(c->name + " from " + c->address + ": wrong password");
                        goto done;
                    }
                    if (JoinedCount() >= g_cfg.maxPlayers)
                    {
                        Send(*c, "KICK\tThe server is full.");
                        goto done;
                    }
                    if (const std::string banned = BanReason("", c->address, "", ""); !banned.empty())
                    {
                        Send(*c, "KICK\t" + banned);
                        Log(c->name + " from " + c->address + ": banned (IP)");
                        goto done;
                    }
                    if (g_cfg.discordRequired)
                        Send(*c, "NEEDDISCORD\t" + g_salt);   // VI-MP answers HWID, then the player's Discord access token
                    else
                    {
                        if (!Admit(*c))
                            goto done;
                        Joined(*c);
                        Log(c->name + " joined from " + c->address);
                        BroadcastChat("*", c->name + " joined.");
                        SendPlayers();
                        vimp::script::PlayerJoining(c->id);
                    }
                }
                else if (cmd == "HWID" && helloed && !c->joined)
                {
                    const auto sep = arg.find('\t');
                    auto hex = [](std::string h) {
                        h = Trim(h);
                        return h.size() == 64 && h.find_first_not_of("0123456789abcdef") == std::string::npos ? h : std::string();
                    };
                    c->hw1 = hex(arg.substr(0, sep));
                    c->hw2 = sep == std::string::npos ? std::string() : hex(arg.substr(sep + 1));
                }
                else if (cmd == "DISCORD" && helloed && !c->joined && c->discordId.empty())
                {
                    // Discord says whose token it is (for VI-MP's app only).
                    const DiscordUser u = DiscordMe(Trim(arg));
                    if (u.id.empty())
                    {
                        Send(*c, "KICK\tDiscord sign-in refused: restart VI-MP to sign in again.");
                        Log(c->name + " from " + c->address + ": Discord token refused");
                        goto done;
                    }
                    if (const std::string banned = BanReason(u.id, c->address, c->hw1, c->hw2); !banned.empty())
                    {
                        Send(*c, "KICK\t" + banned);
                        Log(c->name + " from " + c->address + ": banned (Discord " + u.name + ", " + u.id + ")");
                        goto done;
                    }
                    c->discordId = u.id;
                    c->discordName = Clean(u.name, 48);
                    c->discordAvatar = Clean(u.avatar, 64);
                    Send(*c, "AUTHOK\t" + c->discordName);
                    if (!Admit(*c))
                        goto done;
                    Joined(*c);
                    Log(c->name + " joined from " + c->address + " (Discord " + c->discordName + ", " + c->discordId + ")");
                    BroadcastChat("*", c->name + " joined.");
                    SendPlayers();
                    vimp::script::PlayerJoining(c->id);
                }
                else if (cmd == "CHAT" && c->joined)
                    PlayerChat(*c, arg);
                else if (cmd == "PING")
                    Send(*c, "PONG");
                else if (cmd == "ASSET" && c->joined && (arg == "image" || arg == "music"))
                    SendAsset(*c, arg);
                else if (cmd == "BYE")
                    goto done;
            }
        }
    done:
        closesocket(c->socket);
        const bool was = c->joined;
        // The resources hear of it while the player is still known (GetPlayerName in playerDropped).
        if (was)
            vimp::script::PlayerDropped(c->id, c->dropReason.empty() ? "Disconnected." : c->dropReason);
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_clients.erase(std::remove(g_clients.begin(), g_clients.end(), c), g_clients.end());
            // A player who leaves the lobby leaves the game too.
            if (was)
                for (auto& o : g_clients)
                    if (o->game && o->id == c->id)
                        shutdown(o->socket, SD_BOTH);
        }
        if (c->game)
        {
            // Unless a newer game connection of the same player is already there.
            bool replaced = false;
            {
                std::lock_guard<std::mutex> l(g_lock);
                replaced = std::any_of(g_clients.begin(), g_clients.end(), [&](auto& o) { return o->game && o->id == c->id; });
            }
            if (!replaced)
            {
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    ReleaseDriving(*c);   // their vehicle stays where they left it
                }
                Log(c->name + ": game disconnected");
                BroadcastGames("GONE\t" + std::to_string(c->id), c->id);
            }
        }
        if (was)
        {
            Log(c->name + " left" + (c->dropReason.empty() ? "" : " (" + c->dropReason + ")"));
            BroadcastChat("*", c->name + " left.");
            SendPlayers();
        }
    }
}

int main(int argc, char** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleW(L"VI-MP server");
    bool local = false;   // --local: this PC only (127.0.0.1), for tests
    // The setup questions only in a console someone types in (not when VI-MP hosts it hidden).
    DWORD consoleMode = 0;
    bool wizard = GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &consoleMode) != 0;
    const bool typing = wizard;   // someone can type commands in this console
    int port = 0;
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--port" && i + 1 < argc)
            port = std::atoi(argv[++i]);
        else if (std::string(argv[i]) == "--local")
            local = true;
        else if (std::string(argv[i]) == "--no-setup")
            wizard = false;
        else if (std::string(argv[i]) == "--setup")
            wizard = true;   // the questions even without a console (answers from a pipe)
    LoadConfig(wizard);
    if (port > 0)
        g_cfg.port = port;
    std::string loaded;
    for (const auto& r : g_cfg.resources)
    {
        std::error_code ec;
        const bool there = fs::is_directory(ExeDir() / "resources" / fs::path(std::u8string(r.begin(), r.end())), ec);
        loaded += (loaded.empty() ? "" : ", ") + r + (there ? "" : " (missing)");
    }
    if (!g_cfg.resources.empty())
        Log("resources: " + loaded);
    // Resources (Lua): started in the order of the ensure lines, then their threads every 50 ms.
    vimp::script::Init(&g_host, ExeDir() / "resources");
    for (const auto& r : g_cfg.resources)
        vimp::script::Start(r);
    std::thread([] {
        for (;;)
        {
            vimp::script::Tick();
            Sleep(50);
        }
    }).detach();
    TimeLine();   // the clock starts with the server
    std::thread([] {
        for (;;)
        {
            Sleep(5000);
            BroadcastGames(TimeLine(), -1);
        }
    }).detach();
    // Console commands (only when someone can type: not when VI-MP hosts the server hidden).
    if (typing)
        std::thread([] {
            for (std::string line; std::getline(std::cin, line);)
                ConsoleCommand(line);
        }).detach();
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<u_short>(g_cfg.port));
    a.sin_addr.s_addr = local ? htonl(INADDR_LOOPBACK) : INADDR_ANY;
    if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(listener, 16) != 0)
    {
        Log("could not listen on TCP " + std::to_string(g_cfg.port) + " (already in use?)");
        return 1;
    }
    Log("VI-MP server \"" + g_cfg.name + "\" listening on TCP " + std::to_string(g_cfg.port) + ", " + std::to_string(g_cfg.maxPlayers) +
        " players max, " + (g_cfg.password.empty() ? "no password" : "password set") + ", " + (g_cfg.listed ? "listed" : "hidden") +
        ", Discord sign-in " + (g_cfg.discordRequired ? "required" : "off"));
    LoadSalt();
    ReadLoadingAssets();
    if (g_cfg.master)
        std::thread(MasterService).detach();
    // In the server list: every minute, "I am here" to the master list (which checks we answer).
    if (g_cfg.listed && !local && !g_cfg.masterUrl.empty())
        std::thread([] {
            std::string last = "-";
            for (;;)
            {
                const std::string r = HttpRequest(L"POST", g_cfg.masterUrl + "/heartbeat", "port=" + std::to_string(g_cfg.port));
                const std::string state = r.rfind("OK", 0) == 0 ? "in the server list (" + g_cfg.masterUrl + ")"
                                        : r.empty() ? "master list " + g_cfg.masterUrl + " unreachable: not in the server list"
                                                    : "not in the server list: " + r.substr(r.find('\t') + 1);
                if (state != last)
                    Log(state);
                last = state;
                Sleep(60000);
            }
        }).detach();
    for (;;)
    {
        sockaddr_in from{};
        int len = sizeof(from);
        SOCKET s = accept(listener, reinterpret_cast<sockaddr*>(&from), &len);
        if (s == INVALID_SOCKET)
            continue;
        auto c = std::make_shared<Client>();
        c->socket = s;
        char ip[64] = {};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        c->address = ip;
        {
            std::lock_guard<std::mutex> l(g_lock);
            // Every player in game has two connections, lobby and game. Past a bound over the player
            // limit a new one is closed at once, so idle connections cannot take all the threads.
            if (g_clients.size() > static_cast<std::size_t>(2 * g_cfg.maxPlayers + 16))
                c.reset();
            else
                g_clients.push_back(c);
        }
        if (!c)
        {
            closesocket(s);
            continue;
        }
        // Ten seconds to finish a send: long enough for a slow link while a loading-screen file goes
        // out in chunks, short enough that a peer which stopped reading is dropped. Thirty seconds
        // for the first line (HELLO or GAME); Serve lifts that when it arrives.
        DWORD sndTimeout = 10000, rcvTimeout = 30000;
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sndTimeout), sizeof(sndTimeout));
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeout), sizeof(rcvTimeout));
        std::thread(Serve, c).detach();
    }
}
