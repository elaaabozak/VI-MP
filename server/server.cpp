// VI-MP dedicated server (Server\Launch Server.exe): players connect over TCP, sign in with Discord when
// the server asks for it, see each other in the player list and chat.
//
// Protocol: UTF-8 text lines ending with "\n", fields separated by a tab.
//   client -> server   HELLO <protocol> <name>      first line
//                      INFO                          a server-list query (answered, then closed)
//                      AUTH <code>                   a Discord OAuth2 code (scope identify)
//                      CHAT <text>                   PING                         BYE
//   server -> client   WELCOME <server name> <motd>  NEEDAUTH <client id> <redirect uri>
//                      AUTHOK <discord name>         AUTHFAIL <reason>
//                      PLAYERS <name> <name> ...     CHAT <from> <text>           INFO <players> <max> <name> <mode>
//                      KICK <reason>                 PONG
// Config: server.cfg beside the exe (key = value, "ensure <resource>" lines, # comments). On the
// first start in a console it is made by a few setup questions (name, max players, port,
// password, server list, resources); after that it is read as it is. The Discord client secret is
// only in discord.secret beside the exe (one line), never in any program or repository; without
// it Discord sign-in is off. Built as "Launch Server.exe". Part of VI-MP (GPL-3.0-or-later).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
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

namespace
{
    constexpr int kProtocol = 1;

    struct Config
    {
        std::string name = "VI-MP server";
        std::string motd = "Welcome!";
        std::string mode = "Free roam";
        int port = 30120;
        int maxPlayers = 32;
        std::string password;          // empty: anyone may join
        bool listed = true;            // answers server-list queries (INFO)
        std::vector<std::string> resources;   // "ensure <name>" lines: folders in resources\ beside the exe
        bool discordRequired = true;
        std::string discordClientId = "1580396550281240709";
        std::string discordRedirect = "http://127.0.0.1:53134/callback";
        std::string discordSecret;   // discord.secret
    } g_cfg;

    struct Client
    {
        SOCKET socket = INVALID_SOCKET;
        std::string name, discordId, discordName, address;
        bool joined = false;
        std::mutex sendLock;
    };

    std::mutex g_lock;
    std::vector<std::shared_ptr<Client>> g_clients;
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

    // Writes server.cfg from g_cfg, every line explained (FiveM server.cfg style).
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
               "# Discord sign-in (like FiveM): 1 = every player links their Discord account.\n"
               "# The Discord application's client SECRET is NOT written here: put it alone\n"
               "# on one line in the file discord.secret beside Launch Server.exe. Never\n"
               "# share that file or put it on GitHub. Without it, Discord sign-in is off.\n"
               "discord_required = " << (g_cfg.discordRequired ? 1 : 0) << "\n"
               "discord_client_id = " << g_cfg.discordClientId << "\n"
               "discord_redirect = " << g_cfg.discordRedirect << "\n";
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
                ResourceFolders();   // the folder exists for later
            WriteConfig(cfg);
        }
        g_cfg.resources.clear();
        std::ifstream in(cfg);
        for (std::string line; std::getline(in, line);)
        {
            line = Trim(line);
            if (line.empty() || line[0] == '#' || line[0] == ';')
                continue;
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
            else if (k == "mode") g_cfg.mode = v;
            else if (k == "port") g_cfg.port = std::atoi(v.c_str());
            else if (k == "max_players") g_cfg.maxPlayers = std::max(1, std::atoi(v.c_str()));
            else if (k == "password") g_cfg.password = v;
            else if (k == "public") g_cfg.listed = v == "1" || v == "true" || v == "on" || v == "yes";
            else if (k == "discord_required") g_cfg.discordRequired = v == "1" || v == "true" || v == "on";
            else if (k == "discord_client_id") g_cfg.discordClientId = v;
            else if (k == "discord_redirect") g_cfg.discordRedirect = v;
        }
        std::ifstream secret(ExeDir() / "discord.secret");
        std::getline(secret, g_cfg.discordSecret);
        g_cfg.discordSecret = Trim(g_cfg.discordSecret);
    }

    std::string Clean(std::string s, std::size_t max)
    {
        s.erase(std::remove_if(s.begin(), s.end(), [](unsigned char c) { return c < 32; }), s.end());
        if (s.size() > max)
            s.resize(max);
        return s;
    }

    void Send(Client& c, const std::string& line)
    {
        std::lock_guard<std::mutex> l(c.sendLock);
        const std::string data = line + "\n";
        send(c.socket, data.data(), static_cast<int>(data.size()), 0);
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

    void SendPlayers()
    {
        std::string line = "PLAYERS";
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (auto& c : g_clients)
                if (c->joined)
                    line += "\t" + c->name;
        }
        Broadcast(line);
    }

    int JoinedCount()
    {
        std::lock_guard<std::mutex> l(g_lock);
        return static_cast<int>(std::count_if(g_clients.begin(), g_clients.end(), [](auto& c) { return c->joined; }));
    }

    // --- Discord OAuth2: the code from the player's browser, exchanged here with the secret ---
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
        const auto q1 = json.find('"', json.find(':', k) + 1);
        const auto q2 = q1 == std::string::npos ? q1 : json.find('"', q1 + 1);
        return q2 == std::string::npos ? std::string() : json.substr(q1 + 1, q2 - q1 - 1);
    }

    // Returns the Discord user (id, name), or an empty id when the code is refused.
    std::pair<std::string, std::string> DiscordUser(const std::string& code)
    {
        const std::string form = "grant_type=authorization_code&code=" + UrlEncode(code) + "&redirect_uri=" + UrlEncode(g_cfg.discordRedirect) +
                                 "&client_id=" + UrlEncode(g_cfg.discordClientId) + "&client_secret=" + UrlEncode(g_cfg.discordSecret);
        const std::string token = JsonString(Https(L"POST", L"/api/oauth2/token", form, L"Content-Type: application/x-www-form-urlencoded\r\n"), "access_token");
        if (token.empty())
            return {};
        const std::string me = Https(L"GET", L"/api/users/@me", "", L"Authorization: Bearer " + Wide(token) + L"\r\n");
        const std::string name = JsonString(me, "global_name").empty() ? JsonString(me, "username") : JsonString(me, "global_name");
        return { JsonString(me, "id"), name };
    }

    bool DiscordOn() { return g_cfg.discordRequired && !g_cfg.discordSecret.empty(); }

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
            if (buffer.size() > 16 * 1024)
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
                        Send(*c, "INFO\t" + std::to_string(JoinedCount()) + "\t" + std::to_string(g_cfg.maxPlayers) + "\t" + g_cfg.name + "\t" + g_cfg.mode +
                                     "\t" + (g_cfg.password.empty() ? "open" : "password"));
                    goto done;
                }
                if (cmd == "HELLO" && !helloed)
                {
                    helloed = true;
                    // HELLO <protocol> <name> [<password>]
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
                    if (DiscordOn())
                        Send(*c, "NEEDAUTH\t" + g_cfg.discordClientId + "\t" + g_cfg.discordRedirect);
                    else
                    {
                        c->joined = true;
                        Send(*c, "WELCOME\t" + g_cfg.name + "\t" + g_cfg.motd);
                        Log(c->name + " joined from " + c->address);
                        Broadcast("CHAT\t*\t" + c->name + " joined.");
                        SendPlayers();
                    }
                }
                else if (cmd == "AUTH" && helloed && !c->joined && DiscordOn())
                {
                    const auto [id, name] = DiscordUser(Trim(arg));
                    if (id.empty())
                    {
                        Send(*c, "AUTHFAIL\tDiscord sign-in failed, try again.");
                        continue;
                    }
                    c->discordId = id;
                    c->discordName = name;
                    c->joined = true;
                    Send(*c, "AUTHOK\t" + name);
                    Send(*c, "WELCOME\t" + g_cfg.name + "\t" + g_cfg.motd);
                    Log(c->name + " joined from " + c->address + " (Discord " + name + ", " + id + ")");
                    Broadcast("CHAT\t*\t" + c->name + " joined.");
                    SendPlayers();
                }
                else if (cmd == "CHAT" && c->joined)
                {
                    const std::string text = Clean(arg, 200);
                    if (!text.empty())
                    {
                        Log("[chat] " + c->name + ": " + text);
                        Broadcast("CHAT\t" + c->name + "\t" + text);
                    }
                }
                else if (cmd == "PING")
                    Send(*c, "PONG");
                else if (cmd == "BYE")
                    goto done;
            }
        }
    done:
        closesocket(c->socket);
        const bool was = c->joined;
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_clients.erase(std::remove(g_clients.begin(), g_clients.end(), c), g_clients.end());
        }
        if (was)
        {
            Log(c->name + " left");
            Broadcast("CHAT\t*\t" + c->name + " left.");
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
        ", Discord sign-in " + (DiscordOn() ? "required" : (g_cfg.discordRequired ? "OFF (no discord.secret beside the exe)" : "off")));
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
            g_clients.push_back(c);
        }
        std::thread(Serve, c).detach();
    }
}
