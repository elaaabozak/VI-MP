// VI-MP client: server browser, lobby, networking with Launch Server, Discord login.
// Included by VI Launcher's launcher.cpp inside its anonymous namespace (it uses its
// drawing, input and settings helpers). Part of VI-MP (GPL-3.0-or-later).

    // --- VI-MP: server browser ----------------------------------------------------------
    struct ServerRow
    {
        std::wstring name, address, mode, desc, country;   // desc: its line under the name; country: 2 letters (FR...)
        std::wstring version;                              // the VI-MP version it runs ("0.1.1"); empty: older than 0.1.1
        std::vector<std::wstring> resources;               // the server's resources (INFO), shown as tags
        int players = 0, maxPlayers = 0;
        std::atomic<int> ping{ -2 };   // -2 not measured yet, -1 unreachable, else ms
        bool live = false, locked = false;   // live: the server answered INFO (name, players, mode are its own)
        std::string ids;                      // its players' Discord ids (INFO), for friends
        ServerRow() = default;
        ServerRow(const ServerRow& o) : name(o.name), address(o.address), mode(o.mode), desc(o.desc), country(o.country), players(o.players), maxPlayers(o.maxPlayers), ping(o.ping.load()),
                                        live(o.live), locked(o.locked), ids(o.ids), resources(o.resources), version(o.version) {}
        ServerRow& operator=(const ServerRow& o)
        {
            name = o.name;
            address = o.address;
            mode = o.mode;
            desc = o.desc;
            country = o.country;
            players = o.players;
            maxPlayers = o.maxPlayers;
            ping = o.ping.load();
            live = o.live;
            locked = o.locked;
            ids = o.ids;
            resources = o.resources;
            version = o.version;
            return *this;
        }
    };
    std::vector<ServerRow> g_servers;  // the list shown: the public servers (master list) or the recent ones (servers.json)
    int g_listTab = 0;                 // 0 public, 1 recent, 2 favorites
    int g_masterState = 0;             // public list: 0 loading, 1 received, 2 the master list did not answer
    constexpr UINT kMasterList = WM_APP + 8;
    int g_serverGen = 0;               // bumped by LoadServers: late answers for an older list are dropped
    // A server's answer to INFO (posted by RefreshPings' threads as kServerInfo).
    struct ServerInfo
    {
        int gen = 0;                   // -1: only for the friends (where they are)
        std::size_t index = 0;
        int ping = -1, players = 0, maxPlayers = 0;
        bool live = false, locked = false;
        std::wstring name, mode, address, desc, country, version;
        std::vector<std::wstring> resources;
        std::string ids;
    };
    constexpr UINT kServerInfo = WM_APP + 5;
    std::wstring g_address;            // Direct connect
    RECT g_serverList{}, g_side{}, g_addressBox{}, g_buttons[5]{}, g_lobbyButtons[3]{}, g_chatBox{};
    Anim g_lobbyAnim[3];
    int g_lobbyFocus = 0;              // 0 Play, 1 Settings, 2 Leave
    Anim g_serverAnim[10], g_buttonAnim[5];
    constexpr int kMpButtons = 3;      // Join, Host, Refresh (Settings and Quit are in the side bar)
    int g_mpFocus = 0;                 // 0..n-1 servers, n address, n+1.. buttons
    int g_selected = -1;
    constexpr int kServerRowH = 54, kMaxServers = 10;
    RECT g_listTabs[3]{};
    std::vector<RECT> g_starRects;     // each shown row's favorite star
    SOCKET g_listen = INVALID_SOCKET;

    fs::path ServersJson() { return ConfigFile(L"servers.json"); }

    std::string JsonField(const std::string& obj, const char* key)
    {
        const std::string k = std::string("\"") + key + "\"";
        auto at = obj.find(k);
        if (at == std::string::npos)
            return {};
        at = obj.find(':', at + k.size());
        if (at == std::string::npos)
            return {};
        ++at;
        while (at < obj.size() && (obj[at] == ' ' || obj[at] == '\t'))
            ++at;
        if (at < obj.size() && obj[at] == '"')
        {
            const auto end = obj.find('"', at + 1);
            return end == std::string::npos ? std::string() : obj.substr(at + 1, end - at - 1);
        }
        auto end = at;
        while (end < obj.size() && (std::isdigit(static_cast<unsigned char>(obj[end])) || obj[end] == '-'))
            ++end;
        return obj.substr(at, end - at);
    }

    std::vector<ServerRow> ReadRecents()
    {
        std::vector<ServerRow> rows;
        if (!fs::exists(ServersJson()))
        {
            std::ofstream out(ServersJson(), std::ios::trunc);
            out << "{\n  \"_comment\": \"Your servers. Add one per line: { \\\"name\\\": \\\"My server\\\", \\\"address\\\": \\\"host:port\\\", \\\"mode\\\": \\\"Free roam\\\", \\\"players\\\": 0, \\\"max_players\\\": 32 }\",\n"
                   "  \"servers\": [\n"
                   "  ]\n}\n";
        }
        std::ifstream in(ServersJson(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto list = text.find("\"servers\"");
        for (auto at = text.find('{', list == std::string::npos ? 0 : list); at != std::string::npos && rows.size() < kMaxServers; at = text.find('{', at + 1))
        {
            const auto end = text.find('}', at);
            if (end == std::string::npos)
                break;
            const std::string obj = text.substr(at, end - at + 1);
            ServerRow row;
            row.name = Widen(JsonField(obj, "name"));
            row.address = Widen(JsonField(obj, "address"));
            row.mode = Widen(JsonField(obj, "mode"));
            row.players = std::atoi(JsonField(obj, "players").c_str());
            row.maxPlayers = std::atoi(JsonField(obj, "max_players").c_str());
            // The placeholder row older versions wrote ("Local server (example)") is not shown.
            if (!row.address.empty() && row.name.find(L"(example)") == std::wstring::npos)
                rows.push_back(row);
            at = end;
        }
        return rows;
    }

    // Favorites: Content\config\favorites.txt, one "address<TAB>name" a line (the star of a row).
    std::vector<std::pair<std::wstring, std::wstring>> ReadFavorites()
    {
        std::vector<std::pair<std::wstring, std::wstring>> out;
        std::ifstream in(ConfigFile(L"favorites.txt"), std::ios::binary);
        for (std::string line; std::getline(in, line);)
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const auto tab = line.find('\t');
            const std::wstring address = Widen(line.substr(0, tab));
            if (!address.empty())
                out.push_back({ address, tab == std::string::npos ? address : Widen(line.substr(tab + 1)) });
        }
        return out;
    }
    bool IsFavorite(const std::wstring& address)
    {
        for (const auto& f : ReadFavorites())
            if (_wcsicmp(f.first.c_str(), address.c_str()) == 0)
                return true;
        return false;
    }
    void ToggleFavorite(const ServerRow& row)
    {
        auto list = ReadFavorites();
        const auto it = std::find_if(list.begin(), list.end(), [&](const auto& f) { return _wcsicmp(f.first.c_str(), row.address.c_str()) == 0; });
        if (it != list.end())
            list.erase(it);
        else
            list.push_back({ row.address, row.name });
        std::ofstream out(ConfigFile(L"favorites.txt"), std::ios::binary | std::ios::trunc);
        for (const auto& [address, name] : list)
            out << Narrow(address) << '\t' << Narrow(name) << "\n";
    }

    int JoinedSlots()
    {
        for (const ServerRow& r : g_servers)
            if (_wcsicmp(r.address.c_str(), g_mpServer.c_str()) == 0 && r.maxPlayers > 0)
                return r.maxPlayers;
        for (const ServerRow& r : ReadRecents())
            if (_wcsicmp(r.address.c_str(), g_mpServer.c_str()) == 0 && r.maxPlayers > 0)
                return r.maxPlayers;
        return 0;
    }

    void LoadServers()
    {
        ++g_serverGen;
        if (g_listTab == 2)
        {
            g_servers.clear();
            for (const auto& [address, name] : ReadFavorites())
            {
                ServerRow row;
                row.address = address;
                row.name = name;
                g_servers.push_back(row);
            }
            return;
        }
        g_servers = ReadRecents();
    }

    // --- HTTP (WinHTTP): an answer's status and body ---------------------------------------
    struct HttpReply { int status = 0; std::string body; };

    HttpReply HttpCall(const wchar_t* method, const std::string& url, const std::string& body = {}, const std::wstring& headers = {})
    {
        HttpReply reply;
        const std::wstring wurl = Widen(url);
        URL_COMPONENTS u{ sizeof(u) };
        wchar_t host[256] = {}, path[2048] = {};
        u.lpszHostName = host;
        u.dwHostNameLength = 256;
        u.lpszUrlPath = path;
        u.dwUrlPathLength = 2048;
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &u))
            return reply;
        // The query string is part of the path to send.
        std::wstring full = path;
        if (const auto q = wurl.find(L'?'); q != std::wstring::npos && full.find(L'?') == std::wstring::npos)
            full += wurl.substr(q);
        HINTERNET session = WinHttpOpen(L"VI-MP", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session)
            return reply;
        WinHttpSetTimeouts(session, 8000, 8000, 10000, 15000);
        if (HINTERNET conn = WinHttpConnect(session, host, u.nPort, 0))
        {
            if (HINTERNET req = WinHttpOpenRequest(conn, method, full.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                   u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0))
            {
                if (WinHttpSendRequest(req, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), headers.empty() ? 0 : static_cast<DWORD>(-1),
                                       body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                                       static_cast<DWORD>(body.size()), 0) &&
                    WinHttpReceiveResponse(req, nullptr))
                {
                    DWORD status = 0, size = sizeof(status);
                    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
                    reply.status = static_cast<int>(status);
                    char buf[8192];
                    DWORD read = 0;
                    while (reply.body.size() < 4 * 1024 * 1024 && WinHttpReadData(req, buf, sizeof(buf), &read) && read)
                        reply.body.append(buf, read);
                }
                WinHttpCloseHandle(req);
            }
            WinHttpCloseHandle(conn);
        }
        WinHttpCloseHandle(session);
        return reply;
    }

    // A JSON string's \uXXXX and \" escapes (names from Discord).
    std::string JsonUnescape(const std::string& in)
    {
        std::wstring w;
        const std::wstring s = Widen(in);
        for (std::size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] == L'\\' && i + 1 < s.size())
            {
                const wchar_t n = s[++i];
                if (n == L'u' && i + 4 < s.size())
                {
                    w += static_cast<wchar_t>(std::wcstoul(s.substr(i + 1, 4).c_str(), nullptr, 16));
                    i += 4;
                }
                else
                    w += n == L'n' ? L' ' : n;
            }
            else
                w += s[i];
        }
        return Narrow(w);
    }

    struct Seen { std::wstring server; std::wstring address; std::uint64_t when = 0; };
    std::map<std::string, Seen> g_seen;          // a Discord id -> the server whose INFO listed it last

    // One server of the list asked for its card: connect (the time it takes is the ping), "INFO",
    // and its answer "INFO <players> <max> <name> <mode> <open|password>" (a hidden server closes
    // without answering: then only the ping, and the name and mode of servers.json stay).
    ServerInfo QueryServer(const std::wstring& address)
    {
        ServerInfo info;
        std::wstring host = address, port = std::to_wstring(30120);
        if (const auto at = host.rfind(L'@'); at != std::wstring::npos)
            host = host.substr(at + 1);
        if (const auto colon = host.rfind(L':'); colon != std::wstring::npos)
        {
            port = host.substr(colon + 1);
            host = host.substr(0, colon);
        }
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(Narrow(host).c_str(), Narrow(port).c_str(), &hints, &res) != 0 || !res)
            return info;
        SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (s != INVALID_SOCKET)
        {
            u_long nb = 1;
            ioctlsocket(s, FIONBIO, &nb);
            const auto t0 = GetTickCount64();
            connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen));
            fd_set w, e;
            FD_ZERO(&w);
            FD_ZERO(&e);
            FD_SET(s, &w);
            FD_SET(s, &e);
            timeval tv{ 1, 500000 };
            if (select(0, nullptr, &w, &e, &tv) > 0 && FD_ISSET(s, &w))
            {
                info.ping = static_cast<int>(GetTickCount64() - t0);
                const char ask[] = "INFO\n";
                send(s, ask, sizeof(ask) - 1, 0);
                std::string line;
                const auto until = GetTickCount64() + 1500;
                while (line.find('\n') == std::string::npos && GetTickCount64() < until && line.size() < 1024)
                {
                    fd_set r;
                    FD_ZERO(&r);
                    FD_SET(s, &r);
                    timeval wait{ 0, 200000 };
                    if (select(0, &r, nullptr, nullptr, &wait) <= 0)
                        continue;
                    char chunk[512];
                    const int n = recv(s, chunk, sizeof(chunk), 0);
                    if (n <= 0)
                        break;
                    line.append(chunk, n);
                }
                if (const auto nl = line.find('\n'); nl != std::string::npos)
                    line.erase(nl);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                std::vector<std::string> f;
                for (std::size_t at = 0;;)
                {
                    const auto tab = line.find('\t', at);
                    f.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
                    if (tab == std::string::npos)
                        break;
                    at = tab + 1;
                }
                if (f.size() >= 5 && f[0] == "INFO")
                {
                    info.ids = f.size() >= 7 ? f[6] : std::string();
                    info.live = true;
                    info.players = std::atoi(f[1].c_str());
                    info.maxPlayers = std::atoi(f[2].c_str());
                    info.name = Widen(f[3]);
                    info.mode = Widen(f[4]);
                    info.locked = f.size() >= 6 && f[5] == "password";
                    info.desc = f.size() >= 8 ? Widen(f[7]) : std::wstring();
                    info.country = f.size() >= 9 ? Widen(f[8]) : std::wstring();
                    if (f.size() >= 10)   // its resources, comma separated
                    {
                        std::string one;
                        for (const char ch : f[9] + ",")
                            if (ch == ',')
                            {
                                if (!one.empty() && info.resources.size() < 24)
                                    info.resources.push_back(Widen(one.substr(0, 24)));
                                one.clear();
                            }
                            else
                                one += ch;
                    }
                    info.version = f.size() >= 11 ? Widen(f[10].substr(0, 32)) : std::wstring();   // VI-MP 0.1.1 and later
                }
            }
            closesocket(s);
        }
        freeaddrinfo(res);
        return info;
    }

    // Asks one server (a thread); its answer comes back as kServerInfo.
    void QueryAsync(int gen, std::size_t index, const std::wstring& address)
    {
        auto* job = new ServerInfo;
        job->gen = gen;
        job->index = index;
        job->address = address;
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            auto* job = static_cast<ServerInfo*>(p);
            ServerInfo info = QueryServer(job->address);
            info.gen = job->gen;
            info.index = job->index;
            info.address = job->address;
            *job = info;
            if (!PostMessageW(g_main, kServerInfo, 0, reinterpret_cast<LPARAM>(job)))
                delete job;
            return 0;
        }, job, 0, nullptr);
    }

    // The master list's servers: "S <address> <name> <mode> <players> <max> <access>" lines.
    std::vector<ServerRow> ParseMasterList(const std::string& body)
    {
        std::vector<ServerRow> rows;
        std::size_t at = 0;
        while (at < body.size())
        {
            auto nl = body.find('\n', at);
            if (nl == std::string::npos)
                nl = body.size();
            std::string line = body.substr(at, nl - at);
            at = nl + 1;
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const std::vector<std::wstring> f = [&] {
                std::vector<std::wstring> out;
                const std::wstring w = Widen(line);
                for (std::size_t from = 0;;)
                {
                    const auto t = w.find(L'\t', from);
                    out.push_back(w.substr(from, t == std::wstring::npos ? std::wstring::npos : t - from));
                    if (t == std::wstring::npos)
                        break;
                    from = t + 1;
                }
                return out;
            }();
            if (f.size() < 7 || f[0] != L"S")
                continue;
            ServerRow r;
            r.address = f[1];
            r.name = f[2];
            r.mode = f[3];
            r.players = _wtoi(f[4].c_str());
            r.maxPlayers = _wtoi(f[5].c_str());
            r.locked = f[6] == L"password";
            r.version = f.size() >= 8 ? f[7].substr(0, 32) : std::wstring();
            rows.push_back(r);
        }
        std::stable_sort(rows.begin(), rows.end(), [](const ServerRow& a, const ServerRow& b) { return a.players > b.players; });
        if (rows.size() > static_cast<std::size_t>(kMaxServers))
            rows.resize(kMaxServers);
        return rows;
    }

    // The list shown, again: the recent servers from servers.json, or the public ones from the
    // master list; then each server is asked for its card (INFO: live name, players, ping).
    void RefreshPings()
    {
        if (g_listTab == 1 || g_listTab == 2)
        {
            LoadServers();
            for (std::size_t i = 0; i < g_servers.size(); ++i)
                QueryAsync(g_serverGen, i, g_servers[i].address);
            return;
        }
        ++g_serverGen;
        g_servers.clear();
        g_masterState = 0;
        auto* job = new std::pair<int, std::string>(g_serverGen, g_masterUrl);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            auto* job = static_cast<std::pair<int, std::string>*>(p);
            const HttpReply r = HttpCall(L"GET", job->second + "/list");
            auto* rows = new std::vector<ServerRow>(ParseMasterList(r.body));
            const bool ok = r.status == 200 && r.body.rfind("OK", 0) == 0;
            if (!PostMessageW(g_main, kMasterList, MAKEWPARAM(job->first & 0x7FFF, ok ? 1 : 0), reinterpret_cast<LPARAM>(rows)))
                delete rows;
            delete job;
            return 0;
        }, job, 0, nullptr);
    }

    // The master list's answer (kMasterList).
    void ApplyMasterList(int gen, bool ok, std::vector<ServerRow>* rows)
    {
        if ((g_serverGen & 0x7FFF) != gen || g_listTab != 0)
            return;
        g_masterState = ok ? 1 : 2;
        g_servers = *rows;
        if (g_selected >= static_cast<int>(g_servers.size()))
            g_selected = -1;
        for (std::size_t i = 0; i < g_servers.size(); ++i)
            QueryAsync(g_serverGen, i, g_servers[i].address);
    }

    // Friends: every known server (recent and public) asked who is on it (only g_seen changes).
    void RefreshFriends()
    {
        for (const ServerRow& r : ReadRecents())
            QueryAsync(-1, 0, r.address);
        auto* url = new std::string(g_masterUrl);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            const std::string url = *static_cast<std::string*>(p);
            delete static_cast<std::string*>(p);
            for (const ServerRow& r : ParseMasterList(HttpCall(L"GET", url + "/list").body))
                QueryAsync(-1, 0, r.address);
            return 0;
        }, url, 0, nullptr);
    }

    // A server's answer, into its row (kServerInfo).
    void ApplyServerInfo(const ServerInfo& info)
    {
        // Friends: who is on this server.
        if (info.live && !info.ids.empty())
            for (std::size_t at = 0; at <= info.ids.size();)
            {
                auto comma = info.ids.find(',', at);
                if (comma == std::string::npos)
                    comma = info.ids.size();
                const std::string id = info.ids.substr(at, comma - at);
                if (!id.empty())
                    g_seen[id] = { info.name, info.address, GetTickCount64() };
                at = comma + 1;
            }
        if (info.gen != g_serverGen || info.index >= g_servers.size())
            return;
        ServerRow& row = g_servers[info.index];
        row.ping = info.ping;
        if (!info.live)
            return;
        row.live = true;
        row.locked = info.locked;
        row.ids = info.ids;
        row.players = info.players;
        row.maxPlayers = info.maxPlayers;
        if (!info.name.empty())
            row.name = info.name;
        if (!info.mode.empty())
            row.mode = info.mode;
        row.desc = info.desc;
        row.resources = info.resources;
        row.version = info.version;
        row.country.clear();
        for (const wchar_t ch : info.country)
            if (row.country.size() < 2 && std::iswalpha(ch))
                row.country += static_cast<wchar_t>(std::towupper(ch));
    }

    // servers.json written back (the servers joined by address are added to it: the list's history).
    std::string JsonText(const std::wstring& text)
    {
        std::string out;
        for (const char ch : Narrow(text))
            if (ch == '"' || ch == '\\')
                out += '\'';
            else if (static_cast<unsigned char>(ch) >= 32)
                out += ch;
        return out;
    }

    void SaveServers(const std::vector<ServerRow>& rows)
    {
        std::ofstream out(ServersJson(), std::ios::trunc | std::ios::binary);
        out << "{\n  \"_comment\": \"Your servers (the ones you join by address are added here). One per line: { \\\"name\\\": \\\"My server\\\", \\\"address\\\": \\\"host:port\\\", \\\"mode\\\": \\\"Free roam\\\", \\\"players\\\": 0, \\\"max_players\\\": 32 }\",\n"
               "  \"servers\": [\n";
        for (std::size_t i = 0; i < rows.size(); ++i)
        {
            const ServerRow& r = rows[i];
            out << "    { \"name\": \"" << JsonText(r.name) << "\", \"address\": \"" << JsonText(r.address) << "\", \"mode\": \"" << JsonText(r.mode)
                << "\", \"players\": " << r.players << ", \"max_players\": " << r.maxPlayers << " }" << (i + 1 < rows.size() ? "," : "") << "\n";
        }
        out << "  ]\n}\n";
    }

    // The server just joined (WELCOME), kept in the recent servers (servers.json): its row updated,
    // or a new one at the top.
    void RememberServer(const std::wstring& address, const std::wstring& name)
    {
        if (address.empty())
            return;
        std::vector<ServerRow> rows = ReadRecents();
        auto same = [&](const ServerRow& r) { return _wcsicmp(r.address.c_str(), address.c_str()) == 0; };
        const auto it = std::find_if(rows.begin(), rows.end(), same);
        ServerRow row = it != rows.end() ? *it : ServerRow{};
        if (it != rows.end())
            rows.erase(it);
        row.address = address;
        if (!name.empty())
            row.name = name;
        if (row.name.empty())
            row.name = address;
        if (row.maxPlayers <= 0)
            row.maxPlayers = 32;
        rows.insert(rows.begin(), row);   // the most recent first
        if (rows.size() > static_cast<std::size_t>(kMaxServers))
            rows.resize(kMaxServers);
        SaveServers(rows);
        if (g_listTab == 1)
            RefreshPings();
    }

    // The multiplayer layer (placeholder): a log, and for Host a TCP listener on 7777.
    void LayerLog(const std::wstring& text)
    {
        std::error_code ec;
        fs::create_directories(g_content / L"logs", ec);
        std::ofstream out(g_content / L"logs" / L"VI-Launcher.log", std::ios::app);
        SYSTEMTIME t;
        GetLocalTime(&t);
        char stamp[32];
        sprintf_s(stamp, "%02u:%02u:%02u ", t.wHour, t.wMinute, t.wSecond);
        out << stamp << Narrow(text) << "\n";
    }

    // --- VI-MP networking: our dedicated server (Server\Launch Server.exe, src/server/server.cpp) ----
    // One TCP connection; lines "<COMMAND>\t<fields...>\n" both ways. The reading thread posts
    // each line to the window (kNetLine). Discord sign-in, when the server asks: the browser
    // opens Discord's authorize page, which sends the player back to 127.0.0.1:53134/callback;
    // the code goes with the server's nonce to the central auth service (which alone holds the
    // app's secret) for a ticket, and the ticket to the server, which checks it there.
    constexpr UINT kNetLine = WM_APP + 4;
    constexpr int kDefaultPort = 30120;
    SOCKET g_net = INVALID_SOCKET;
    HANDLE g_serverProc = nullptr;     // the server Host started
    std::wstring g_lobbyMotd, g_netStatus, g_chatInput, g_discordName;   // g_lobbyName: launcher.cpp
    std::wstring ShownDiscordName();
    std::vector<std::wstring> g_lobbyPlayers, g_chat;
    // g_mpServer / g_mpSession (launcher.cpp, read by Launch): the server's host:port and our
    // session token (SESSION), handed to the game as VI_MP_SERVER / VI_MP_SESSION for VI-MP.asi.

    void NetSend(const std::wstring& line)
    {
        if (g_net == INVALID_SOCKET)
            return;
        const std::string data = Narrow(line) + "\n";
        send(g_net, data.data(), static_cast<int>(data.size()), 0);
    }

    void PostLine(const std::string& line)
    {
        auto* copy = new std::wstring(Widen(line));
        if (!PostMessageW(g_main, kNetLine, 0, reinterpret_cast<LPARAM>(copy)))
            delete copy;
    }

    // The events the launcher posts to itself about a connection (failed, closed, where it
    // connected, the Discord sign-in). Only this file sends them: a server's line with one of
    // these names is dropped in the reader.
    bool IsLauncherEvent(const std::string& line)
    {
        static const char* const kNames[] = { "FAILED", "SERVERADDR", "CLOSED", "DISCORDTOKEN", "DISCORDOK", "DISCORDBAD", "DISCORDFAIL" };
        const std::size_t tab = line.find('\t');
        const std::string name = line.substr(0, tab == std::string::npos ? line.size() : tab);
        for (const char* const n : kNames)
            if (name == n)
                return true;
        return false;
    }

    // --- A server's password: asked in a small window of its own (the text hidden), then joined with it.
    struct PasswordAsk { std::wstring server, answer; bool ok = false; };

    LRESULT CALLBACK PasswordProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        auto* ask = reinterpret_cast<PasswordAsk*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (msg)
        {
        case WM_CREATE:
        {
            ask = static_cast<PasswordAsk*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(ask));
            HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
            HWND label = CreateWindowExW(0, L"STATIC", (T(L"Password of ", L"Mot de passe de ") + ask->server).c_str(), WS_CHILD | WS_VISIBLE, 16, 14, 330, 20,
                                         hwnd, nullptr, nullptr, nullptr);
            HWND edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL, 16, 40, 330, 26,
                                        hwnd, reinterpret_cast<HMENU>(100), nullptr, nullptr);
            HWND ok = CreateWindowExW(0, L"BUTTON", T(L"Join", L"Rejoindre"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 166, 80, 86, 28, hwnd,
                                      reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);
            HWND cancel = CreateWindowExW(0, L"BUTTON", T(L"Cancel", L"Annuler"), WS_CHILD | WS_VISIBLE | WS_TABSTOP, 260, 80, 86, 28, hwnd,
                                          reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
            for (HWND h : { label, edit, ok, cancel })
                SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            SetFocus(edit);
            return 0;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)
            {
                if (LOWORD(wp) == IDOK && ask)
                {
                    wchar_t text[128]{};
                    GetDlgItemTextW(hwnd, 100, text, 128);
                    ask->answer = text;
                    ask->ok = !ask->answer.empty();
                }
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    // Asks the password of `server` (modal over `owner`); empty when cancelled.
    std::wstring AskPassword(HWND owner, const std::wstring& server)
    {
        static bool registered = false;
        if (!registered)
        {
            WNDCLASSW wc{};
            wc.lpfnWndProc = PasswordProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
            wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
            wc.lpszClassName = L"VI-MP password";
            RegisterClassW(&wc);
            registered = true;
        }
        PasswordAsk ask;
        ask.server = server;
        RECT o{};
        GetWindowRect(owner, &o);
        const int w = 380, h = 160;
        HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, L"VI-MP password", L"VI-MP", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                                    (o.left + o.right - w) / 2, (o.top + o.bottom - h) / 2, w, h, owner, nullptr, GetModuleHandleW(nullptr), &ask);
        if (!hwnd)
            return {};
        ShowWindow(hwnd, SW_SHOW);
        EnableWindow(owner, FALSE);
        MSG m;
        while (IsWindow(hwnd) && GetMessageW(&m, nullptr, 0, 0) > 0)
        {
            if (!IsDialogMessageW(hwnd, &m))
            {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
        return ask.ok ? ask.answer : std::wstring();
    }

    // Connects to host[:port] and reads lines until the server closes (then "CLOSED").
    void NetConnect(const std::wstring& address)
    {
        auto* job = new std::wstring(address);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            std::wstring address = *static_cast<std::wstring*>(p);
            delete static_cast<std::wstring*>(p);
            // password@host:port: a server with a password.
            std::wstring password;
            if (const auto at = address.rfind(L'@'); at != std::wstring::npos)
            {
                password = address.substr(0, at);
                address = address.substr(at + 1);
            }
            std::wstring host = address, port = std::to_wstring(kDefaultPort);
            if (const auto colon = address.rfind(L':'); colon != std::wstring::npos)
            {
                host = address.substr(0, colon);
                port = address.substr(colon + 1);
            }
            addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(Narrow(host).c_str(), Narrow(port).c_str(), &hints, &res) != 0 || !res)
            {
                PostLine("FAILED");
                return 0;
            }
            SOCKET s = INVALID_SOCKET;
            for (addrinfo* a = res; a && s == INVALID_SOCKET; a = a->ai_next)
            {
                s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
                if (s != INVALID_SOCKET && connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen)) != 0)
                {
                    closesocket(s);
                    s = INVALID_SOCKET;
                }
            }
            freeaddrinfo(res);
            if (s == INVALID_SOCKET)
            {
                PostLine("FAILED");
                return 0;
            }
            g_net = s;
            PostLine("SERVERADDR\t" + Narrow(host) + ":" + Narrow(port));
            NetSend(L"HELLO\t1\t" + g_playerName + L"\t" + password + L"\t" + VI_VERSION_WSTR + L"-" + VI_SYNC_REV_W);   // the server refuses another version
            std::string buffer;
            std::vector<char> chunk(64 * 1024);   // big lines too: a server's loading screen files (ASSETDATA)
            for (int n; (n = recv(s, chunk.data(), static_cast<int>(chunk.size()), 0)) > 0;)
            {
                const std::size_t from = buffer.size();
                buffer.append(chunk.data(), n);
                for (auto nl = buffer.find('\n', from); nl != std::string::npos; nl = buffer.find('\n'))
                {
                    std::string line = buffer.substr(0, nl);
                    buffer.erase(0, nl + 1);
                    if (!line.empty() && line.back() == '\r')
                        line.pop_back();
                    if (!IsLauncherEvent(line))   // never one of the launcher's own events from a server
                        PostLine(line);
                }
            }
            closesocket(s);
            if (g_net == s)
                g_net = INVALID_SOCKET;
            PostLine("CLOSED");
            return 0;
        }, job, 0, nullptr);
    }

    void NetLeave()
    {
        if (g_net != INVALID_SOCKET)
        {
            NetSend(L"BYE");
            shutdown(g_net, SD_BOTH);
        }
        if (g_serverProc)
        {
            TerminateProcess(g_serverProc, 0);   // the server this VI-MP started (by its handle)
            CloseHandle(g_serverProc);
            g_serverProc = nullptr;
        }
    }

    // --- A server's loading screen (LOADING, then ASSET for the files VI-MP lacks) --------------
    // Joining goes straight into the game (no lobby): once the server's session and its loading
    // screen's files are here, the game starts by itself.
    std::string g_assetBuf[2];        // image, music: being received (ASSETDATA)
    bool g_assetWait[2] = {};
    std::size_t g_assetSize[2] = {};   // their sizes (LOADING), for the download's share
    bool g_autoPlay = false;          // set at WELCOME: start the game once ready

    std::string FromBase64(const std::wstring& text)
    {
        static int value[256];
        static bool made = false;
        if (!made)
        {
            for (int& v : value)
                v = -1;
            const char* abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            for (int i = 0; i < 64; ++i)
                value[static_cast<unsigned char>(abc[i])] = i;
            made = true;
        }
        std::string out;
        out.reserve(text.size() * 3 / 4);
        unsigned acc = 0;
        int bits = 0;
        for (const wchar_t ch : text)
        {
            if (ch > 255 || value[ch] < 0)
                continue;
            acc = acc << 6 | static_cast<unsigned>(value[ch]);
            bits += 6;
            if (bits >= 8)
            {
                bits -= 8;
                out += static_cast<char>(acc >> bits & 0xFF);
            }
        }
        return out;
    }

    // The server's picture as a .bmp beside it (VI-SP's loading screen reads .bmp), and in memory
    // for VI-MP's own cover.
    void UseServerPicture(const std::string& bytes)
    {
        g_serverCover = DecodeImageBytes(bytes.data(), bytes.size(), 1920);
        if (!g_serverCover)
            return;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = g_serverCover.w;
        bi.bmiHeader.biHeight = g_serverCover.h;   // bottom-up, as a .bmp file keeps it
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 24;
        bi.bmiHeader.biCompression = BI_RGB;
        const int stride = (g_serverCover.w * 3 + 3) & ~3;
        std::vector<BYTE> pixels(static_cast<std::size_t>(stride) * g_serverCover.h);
        HDC dc = GetDC(nullptr);
        const int rows = GetDIBits(dc, g_serverCover.bmp, 0, g_serverCover.h, pixels.data(), &bi, DIB_RGB_COLORS);
        ReleaseDC(nullptr, dc);
        if (rows != g_serverCover.h)
            return;
        BITMAPFILEHEADER fh{};
        fh.bfType = 0x4D42;
        fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        fh.bfSize = fh.bfOffBits + static_cast<DWORD>(pixels.size());
        bi.bmiHeader.biSizeImage = static_cast<DWORD>(pixels.size());
        std::ofstream out(ServerFile(g_srvLoading.image, L".bmp"), std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
        out.write(reinterpret_cast<const char*>(&bi.bmiHeader), sizeof(BITMAPINFOHEADER));
        out.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    }

    // LOADING <picture hash> <music hash> <line> <Discord>.
    void OnServerLoading(const std::vector<std::wstring>& f)
    {
        g_srvLoading = {};
        g_srvLoading.known = true;
        g_srvLoading.image = f.size() >= 2 ? Narrow(f[1]) : std::string();
        g_srvLoading.music = f.size() >= 3 ? Narrow(f[2]) : std::string();
        g_srvLoading.text = f.size() >= 4 ? f[3] : std::wstring();
        g_srvLoading.discord = f.size() >= 5 ? f[4] : std::wstring();
        for (int k = 0; k < 2; ++k)
            g_assetSize[k] = f.size() >= static_cast<std::size_t>(6 + k) ? static_cast<std::size_t>(_wtoi64(f[5 + k].c_str())) : 0;
        for (std::string* h : { &g_srvLoading.image, &g_srvLoading.music })
            if (h->find_first_not_of("0123456789abcdef") != std::string::npos || h->size() > 32)
                h->clear();   // only a hash names a file here
        g_serverCover = {};
        std::error_code ec;
        fs::create_directories(ServerCacheDir(), ec);
        g_assetWait[0] = !g_srvLoading.image.empty() && !fs::exists(ServerFile(g_srvLoading.image, L".img"), ec);
        g_assetWait[1] = !g_srvLoading.music.empty() && !fs::exists(ServerFile(g_srvLoading.music, L".mp3"), ec);
        if (!g_srvLoading.image.empty() && !g_assetWait[0])
        {
            std::ifstream in(ServerFile(g_srvLoading.image, L".img"), std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            UseServerPicture(bytes);
        }
        for (int k = 0; k < 2; ++k)
            if (g_assetWait[k])
            {
                g_assetBuf[k].clear();
                NetSend(k == 0 ? L"ASSET\timage" : L"ASSET\tmusic");
            }
        if (g_assetWait[0] || g_assetWait[1])
        {
            g_downloadShare = 0.0f;
            g_status = T(L"Downloading the server's files...", L"Téléchargement des fichiers du serveur...");
        }
    }

    // The download's share and its line ("Downloading the server's files: 42 % (3.1 / 7.4 MB)").
    void ShowDownload()
    {
        std::size_t got = 0, total = 0;
        for (int k = 0; k < 2; ++k)
            if (g_assetWait[k] || !g_assetBuf[k].empty())
            {
                got += g_assetBuf[k].size();
                total += std::max(g_assetSize[k], g_assetBuf[k].size());
            }
        if (!total || (!g_assetWait[0] && !g_assetWait[1]))
        {
            g_downloadShare = -1.0f;
            return;
        }
        g_downloadShare = std::min(1.0f, static_cast<float>(got) / static_cast<float>(total));
        wchar_t line[160];
        swprintf(line, 160, T(L"Downloading the server's files: %d %% (%.1f / %.1f MB)", L"Téléchargement des fichiers du serveur : %d %% (%.1f / %.1f Mo)"),
                 static_cast<int>(g_downloadShare * 100.0f), got / 1048576.0, total / 1048576.0);
        g_status = line;
    }

    // ASSETDATA / ASSETEND: a file of the loading screen arriving.
    void OnServerAsset(const std::vector<std::wstring>& f, bool end)
    {
        if (f.size() < 3)
            return;
        const int k = f[1] == L"image" ? 0 : f[1] == L"music" ? 1 : -1;
        if (k < 0 || !g_assetWait[k])
            return;
        if (!end)
        {
            if (g_assetBuf[k].size() < (40u << 20))
                g_assetBuf[k] += FromBase64(f[2]);
            ShowDownload();
            return;
        }
        g_assetWait[k] = false;
        const std::string& hash = k == 0 ? g_srvLoading.image : g_srvLoading.music;
        if (Narrow(f[2]) == hash && !g_assetBuf[k].empty())
        {
            std::ofstream(ServerFile(hash, k == 0 ? L".img" : L".mp3"), std::ios::binary | std::ios::trunc)
                .write(g_assetBuf[k].data(), static_cast<std::streamsize>(g_assetBuf[k].size()));
            if (k == 0)
                UseServerPicture(g_assetBuf[k]);
        }
        g_assetBuf[k].clear();
        g_assetBuf[k].shrink_to_fit();
        ShowDownload();
        if (!g_assetWait[0] && !g_assetWait[1])
            g_status = T(L"Server's files downloaded.", L"Fichiers du serveur téléchargés.");
    }

    void LobbyButton(HWND hwnd, int b);

    // Joined, session and loading screen here: the game starts (no lobby to wait in).
    void MaybeAutoPlay(HWND hwnd)
    {
        if (!g_autoPlay || g_mpSession.empty() || !g_srvLoading.known || g_assetWait[0] || g_assetWait[1])
            return;
        g_autoPlay = false;
        g_status = T(L"Joining ", L"Connexion à ") + g_lobbyName + L"...";
        LobbyButton(hwnd, 0);
    }

    // --- The menus' music (RCDATA 22, built into VI-MP.exe) -----------------------------------
    // Stored scrambled in the exe (assets/vimp_music.bin, made by tools/scramble_music.py), so it is no
    // readable file there; written unscrambled to a temporary file only while it plays (MCI needs a
    // file), and that file is deleted when it stops. Off/on and its volume: the button at the top right.
    RECT g_musicToggle{}, g_musicMinus{}, g_musicPlus{};
    bool g_menuMusicPlaying = false;
    fs::path g_menuMusicFile;

    void MenuMusicStop()
    {
        if (g_menuMusicPlaying)
            mciSendStringW(L"close vimpmenu", nullptr, 0, nullptr);
        g_menuMusicPlaying = false;
        if (!g_menuMusicFile.empty())
        {
            std::error_code ec;
            fs::remove(g_menuMusicFile, ec);
            g_menuMusicFile.clear();
        }
    }

    void MenuMusicVolume()
    {
        // The ear hears loudness on a curve: 1000 x (percent / 100) ^ 1.5 (5 % is low, 1 % barely heard).
        const int level = static_cast<int>(1000.0 * pow(g_menuMusicVol / 100.0, 1.5) + 0.5);   // 0..1000
        if (g_menuMusicPlaying)
            mciSendStringW((L"setaudio vimpmenu volume to " + std::to_wstring(level)).c_str(), nullptr, 0, nullptr);
    }

    // Plays it when it is on, VI-MP's window shows its menus and no game runs; stops it otherwise.
    void MenuMusicApply()
    {
        const bool want = IsMp() && g_menuMusicOn && g_menuMusicVol > 0 && !FindGamePid();
        if (!want)
        {
            MenuMusicStop();
            return;
        }
        if (g_menuMusicPlaying)
        {
            MenuMusicVolume();
            return;
        }
        HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(22), RT_RCDATA);
        HGLOBAL data = res ? LoadResource(nullptr, res) : nullptr;
        if (!data)
            return;
        const DWORD size = SizeofResource(nullptr, res);
        const auto* in = static_cast<const unsigned char*>(LockResource(data));
        std::string bytes(size, '\0');
        unsigned key = 0x9E3779B9u;   // the same stream as tools/scramble_music.py
        for (DWORD i = 0; i < size; ++i)
        {
            key = key * 1664525u + 1013904223u;
            bytes[i] = static_cast<char>(in[i] ^ static_cast<unsigned char>(key >> 24));
        }
        wchar_t dir[MAX_PATH]{};
        GetTempPathW(MAX_PATH, dir);
        g_menuMusicFile = fs::path(dir) / (L"vimp-" + std::to_wstring(GetCurrentProcessId()) + L".tmp");
        {
            std::ofstream out(g_menuMusicFile, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
        const std::wstring open = L"open \"" + g_menuMusicFile.wstring() + L"\" type mpegvideo alias vimpmenu";
        if (mciSendStringW(open.c_str(), nullptr, 0, nullptr) != 0)
        {
            std::error_code ec;
            fs::remove(g_menuMusicFile, ec);
            g_menuMusicFile.clear();
            return;
        }
        g_menuMusicPlaying = true;
        MenuMusicVolume();
        mciSendStringW(L"play vimpmenu repeat", nullptr, 0, nullptr);
    }

    // The control at the top right, left of `right`: the note (on/off), then - volume +.
    void PaintMusicControl(HDC dc, int right, int top)
    {
        const int h = 26;
        g_musicPlus = { right - h, top, right, top + h };
        g_musicMinus = { right - 3 * h - 52, top, right - 2 * h - 52, top + h };
        g_musicToggle = { g_musicMinus.left - h - 8, top, g_musicMinus.left - 8, top + h };
        const RECT value{ g_musicMinus.right, top, g_musicPlus.left, top + h };
        BoxShape(dc, g_musicToggle, 0, g_menuMusicOn ? kPink : kPanel, g_menuMusicOn ? kPurple : kPanel, 240, 240);
        BoxOutline(dc, g_musicToggle, 0, kWhite, 40, 1);
        SelectObject(dc, g_font.icon);
        PlainText(dc, g_menuMusicOn ? L"\xE767" : L"\xE74F", g_musicToggle, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
        FillBox(dc, RECT{ g_musicMinus.left, top, g_musicPlus.right, top + h }, 0, kPanel, 228);
        BoxOutline(dc, RECT{ g_musicMinus.left, top, g_musicPlus.right, top + h }, 0, kWhite, 30, 1);
        SelectObject(dc, g_font.bold);
        PlainText(dc, L"\x2212", g_musicMinus, DT_CENTER | DT_VCENTER | DT_SINGLELINE, g_menuMusicOn ? kWhite : kMuted);
        PlainText(dc, L"+", g_musicPlus, DT_CENTER | DT_VCENTER | DT_SINGLELINE, g_menuMusicOn ? kWhite : kMuted);
        SelectObject(dc, g_font.tiny);
        PlainText(dc, std::to_wstring(g_menuMusicVol) + L" %", value, DT_CENTER | DT_VCENTER | DT_SINGLELINE, g_menuMusicOn ? kWhite : kMuted);
    }

    // A click on the control: true when it took it.
    bool MusicClick(POINT pt)
    {
        if (PtInRect(&g_musicToggle, pt))
            g_menuMusicOn = !g_menuMusicOn;
        else if (PtInRect(&g_musicMinus, pt))
            g_menuMusicVol = std::max(0, g_menuMusicVol - (g_menuMusicVol > 10 ? 5 : 1));
        else if (PtInRect(&g_musicPlus, pt))
            g_menuMusicVol = std::min(100, g_menuMusicVol + (g_menuMusicVol >= 10 ? 5 : 1));
        else
            return false;
        WritePrefs();
        MenuMusicApply();
        return true;
    }

    // --- Discord: who uses VI-MP (asked at start, "Initialisation") -------------------------
    // No secret anywhere: Discord's implicit grant (response_type=token) for VI-MP's app gives the
    // access token straight to us (browser -> 127.0.0.1:53134). We read who it is (/users/@me),
    // keep it (encrypted for this Windows user, about 7 days) and give it to the servers we join
    // (DISCORD <token>), which ask Discord themselves. Lines posted to the window (OnNetLine):
    // DISCORDTOKEN <token>, DISCORDOK <id> <name> <avatar>, DISCORDBAD, DISCORDFAIL <why>.
    constexpr const char* kDiscordClientId = "1580396550281240709";
    std::string g_discordToken, g_discordId, g_discordAvatar;
    enum class InitState { Checking, Browser, Failed, Done };
    InitState g_initState = InitState::Checking;
    std::wstring g_initError;
    RECT g_initButtons[2]{};
    Anim g_initAnim[2];
    int g_initFocus = 0;

    fs::path DiscordFile() { return g_content / L"data" / L"vimp-discord.bin"; }

    void SaveDiscordToken(const std::string& token)
    {
        DATA_BLOB in{ static_cast<DWORD>(token.size()), reinterpret_cast<BYTE*>(const_cast<char*>(token.data())) }, out{};
        if (!CryptProtectData(&in, L"VI-MP", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
            return;
        std::error_code ec;
        fs::create_directories(DiscordFile().parent_path(), ec);
        std::ofstream(DiscordFile(), std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(out.pbData), out.cbData);
        LocalFree(out.pbData);
    }

    std::string LoadDiscordToken()
    {
        std::ifstream f(DiscordFile(), std::ios::binary);
        const std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (data.empty())
            return {};
        DATA_BLOB in{ static_cast<DWORD>(data.size()), reinterpret_cast<BYTE*>(const_cast<char*>(data.data())) }, out{};
        if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
            return {};
        std::string token(reinterpret_cast<const char*>(out.pbData), out.cbData);
        LocalFree(out.pbData);
        return token;
    }

    void ForgetDiscordToken()
    {
        std::error_code ec;
        fs::remove(DiscordFile(), ec);
    }

    // Whose token it is (a thread; the answer as a line).
    void CheckDiscord(const std::string& token)
    {
        auto* job = new std::string(token);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            const std::string token = *static_cast<std::string*>(p);
            delete static_cast<std::string*>(p);
            const HttpReply r = HttpCall(L"GET", "https://discord.com/api/users/@me", {}, L"Authorization: Bearer " + Widen(token) + L"\r\n");
            const std::string id = JsonField(r.body, "id");
            if (r.status == 200 && !id.empty())
            {
                std::string name = JsonUnescape(JsonField(r.body, "global_name"));
                if (name.empty())
                    name = JsonUnescape(JsonField(r.body, "username"));
                std::replace(name.begin(), name.end(), '\t', ' ');
                PostLine("DISCORDOK\t" + id + "\t" + name + "\t" + JsonField(r.body, "avatar"));
            }
            else if (r.status == 401 || r.status == 403)
                PostLine("DISCORDBAD");
            else
                PostLine("DISCORDFAIL\tnet");
            return 0;
        }, job, 0, nullptr);
    }

    // The sign-in's own mark: a new one for every browser login, sent with the request and asked
    // for on the answer, so that only the page Discord sent back can hand us a token.
    std::string g_discordState;

    std::string NewDiscordState()
    {
        HCRYPTPROV prov = 0;
        unsigned char bytes[16] = {};
        if (!CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT))
            return {};
        const BOOL ok = CryptGenRandom(prov, static_cast<DWORD>(sizeof(bytes)), bytes);
        CryptReleaseContext(prov, 0);
        if (!ok)
            return {};
        static const char* const kHex = "0123456789abcdef";
        std::string out;
        out.reserve(sizeof(bytes) * 2);
        for (unsigned char b : bytes)
        {
            out += kHex[b >> 4];
            out += kHex[b & 15];
        }
        return out;
    }

    std::wstring DiscordAuthUrl()
    {
        return L"https://discord.com/oauth2/authorize?client_id=" + Widen(kDiscordClientId) +
               L"&response_type=token&scope=identify&redirect_uri=http%3A%2F%2F127.0.0.1%3A53134%2Fcallback&state=" + Widen(g_discordState);
    }

    // Discord's page in the browser; the token comes back to 127.0.0.1:53134 (its fragment, which
    // a browser never sends, is handed over by a small page: /callback -> /token?access_token=...).
    void DiscordBrowserLogin()
    {
        SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(53134);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(listener, 4) != 0)
        {
            if (listener != INVALID_SOCKET)
                closesocket(listener);
            PostLine("DISCORDFAIL\tport");
            return;
        }
        g_discordState = NewDiscordState();
        if (g_discordState.empty())
        {
            closesocket(listener);   // no mark: no sign-in (never one without it)
            PostLine("DISCORDFAIL\tnet");
            return;
        }
        const std::wstring url = DiscordAuthUrl();
        if (g_full)
            ShowWindow(g_main, SW_MINIMIZE);   // full screen: VI-MP steps aside for the browser
        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        static SOCKET s_listener;
        s_listener = listener;
        CreateThread(nullptr, 0, [](LPVOID) -> DWORD
        {
            const SOCKET l = s_listener;
            const auto until = GetTickCount64() + 300000;
            std::string token, error;
            auto answer = [](SOCKET c, const char* type, const std::string& page) {
                const std::string reply = std::string("HTTP/1.1 200 OK\r\nContent-Type: ") + type + "; charset=utf-8\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
                                          std::to_string(page.size()) + "\r\n\r\n" + page;
                send(c, reply.data(), static_cast<int>(reply.size()), 0);
            };
            auto param = [](const std::string& query, const std::string& key) {
                const std::string k = key + "=";
                for (std::size_t at = 0; at < query.size();)
                {
                    std::size_t end = query.find('&', at);
                    if (end == std::string::npos)
                        end = query.size();
                    if (query.compare(at, k.size(), k) == 0)
                        return query.substr(at + k.size(), end - at - k.size());
                    at = end + 1;
                }
                return std::string();
            };
            while (token.empty() && error.empty() && GetTickCount64() < until)
            {
                fd_set set;
                FD_ZERO(&set);
                FD_SET(l, &set);
                timeval tv{ 1, 0 };
                if (select(0, &set, nullptr, nullptr, &tv) <= 0)
                    continue;
                SOCKET c = accept(l, nullptr, nullptr);
                if (c == INVALID_SOCKET)
                    continue;
                DWORD timeout = 5000;
                setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                char buf[8192] = {};
                const int n = recv(c, buf, sizeof(buf) - 1, 0);
                const std::string req(buf, n > 0 ? n : 0);
                const auto sp1 = req.find(' '), sp2 = sp1 == std::string::npos ? sp1 : req.find(' ', sp1 + 1);
                const std::string target = sp2 == std::string::npos ? std::string() : req.substr(sp1 + 1, sp2 - sp1 - 1);
                const std::string path = target.substr(0, target.find('?'));
                const std::string query = target.find('?') == std::string::npos ? std::string() : target.substr(target.find('?') + 1);
                if (path == "/callback")
                    answer(c, "text/html",
                           "<!doctype html><meta charset=utf-8><title>VI-MP</title><body style='background:#120a1e;color:#fff;font-family:Segoe UI'>"
                           "<script>var q=location.hash.length>1?location.hash.substring(1):location.search.substring(1);location.replace('/token?'+q);</script>"
                           "VI-MP...</body>");
                else if (path == "/token" && !g_discordState.empty() && param(query, "state") == g_discordState)
                {   // only the answer to the sign-in we started
                    token = param(query, "access_token");
                    error = token.empty() ? (param(query, "error").empty() ? std::string("cancel") : param(query, "error")) : std::string();
                    answer(c, "text/html",
                           std::string("<!doctype html><meta charset=utf-8><title>VI-MP</title><body style='background:#120a1e;color:#fff;font-family:Segoe UI;"
                                       "display:flex;align-items:center;justify-content:center;height:90vh;font-size:22px'>") +
                               (token.empty() ? "Connexion annul&eacute;e. / Sign-in cancelled."
                                              : "VI-MP : tu es connect&eacute;, tu peux fermer cet onglet. / You are signed in, you can close this tab.") +
                               "</body>");
                }
                else
                    send(c, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", 63, 0);
                closesocket(c);
            }
            closesocket(l);
            PostLine(!token.empty() ? "DISCORDTOKEN\t" + token : "DISCORDFAIL\t" + (error.empty() ? std::string("timeout") : std::string("cancel")));
            return 0;
        }, nullptr, 0, nullptr);
    }

    // --- This PC, for servers' bans (HWID): two hashes, mixed with the server's own salt ---------
    std::string Sha256Hex(const std::string& data)
    {
        std::string out;
        HCRYPTPROV prov = 0;
        HCRYPTHASH hash = 0;
        if (CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT))
        {
            if (CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash))
            {
                BYTE digest[32] = {};
                DWORD size = sizeof(digest);
                if (CryptHashData(hash, reinterpret_cast<const BYTE*>(data.data()), static_cast<DWORD>(data.size()), 0) &&
                    CryptGetHashParam(hash, HP_HASHVAL, digest, &size, 0))
                {
                    char hex[3];
                    for (DWORD i = 0; i < size; ++i)
                    {
                        sprintf_s(hex, "%02x", digest[i]);
                        out += hex;
                    }
                }
                CryptDestroyHash(hash);
            }
            CryptReleaseContext(prov, 0);
        }
        return out;
    }

    // The motherboard's id (SMBIOS system UUID): the same after Windows is installed again.
    std::string BoardId()
    {
        const UINT size = GetSystemFirmwareTable(0x52534D42 /* 'RSMB' */, 0, nullptr, 0);
        if (size < 8)
            return {};
        std::vector<BYTE> raw(size);
        if (GetSystemFirmwareTable(0x52534D42 /* 'RSMB' */, 0, raw.data(), size) != size)
            return {};
        // RawSMBIOSData: 8 bytes of header, then the structures (type, length, handle, ... strings, 0 0).
        std::size_t at = 8;
        while (at + 4 <= raw.size())
        {
            const BYTE type = raw[at], length = raw[at + 1];
            if (length < 4 || at + length > raw.size())
                break;
            if (type == 1 && length >= 0x18)
            {
                std::string id;
                char hex[3];
                bool blank = true;
                for (int i = 0; i < 16; ++i)
                {
                    const BYTE b = raw[at + 8 + i];
                    blank = blank && (b == 0 || b == 0xFF);
                    sprintf_s(hex, "%02x", b);
                    id += hex;
                }
                return blank ? std::string() : id;
            }
            std::size_t next = at + length;
            while (next + 1 < raw.size() && (raw[next] || raw[next + 1]))
                ++next;
            at = next + 2;
            if (type == 127)
                break;
        }
        return {};
    }

    // Windows' install id (MachineGuid).
    std::string WindowsId()
    {
        wchar_t value[128] = {};
        DWORD size = sizeof(value);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, value, &size) != ERROR_SUCCESS)
            return {};
        return Narrow(value);
    }

    // "HWID <pc 1> <pc 2>" for a server (its salt: the same PC gives other hashes elsewhere).
    std::wstring HwidLine(const std::string& salt)
    {
        const std::string board = BoardId(), windows = WindowsId();
        return L"HWID\t" + Widen(board.empty() ? std::string() : Sha256Hex("vimp-board|" + salt + "|" + board)) + L"\t" +
               Widen(windows.empty() ? std::string() : Sha256Hex("vimp-windows|" + salt + "|" + windows));
    }

    // VI-MP's start: the kept token checked, else Discord's page.
    void StartInit(HWND hwnd)
    {
        g_screen = Screen::Init;
        g_initError.clear();
        g_discordToken = LoadDiscordToken();
        if (g_discordToken.empty())
        {
            g_initState = InitState::Browser;
            DiscordBrowserLogin();
        }
        else
        {
            g_initState = InitState::Checking;
            CheckDiscord(g_discordToken);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // --- Pictures: Discord avatars (ours, the lobby's players, friends) -----------------------
    constexpr UINT kAvatarDone = WM_APP + 7;
    std::map<std::string, Image> g_avatars;      // by Discord id
    std::set<std::string> g_avatarAsked;
    std::map<std::wstring, std::pair<std::string, std::string>> g_profiles;   // a lobby player's name -> Discord id, avatar

    void FetchAvatar(const std::string& id, const std::string& hash)
    {
        if (id.empty() || id.find_first_not_of("0123456789") != std::string::npos || !g_avatarAsked.insert(id).second)
            return;
        auto* job = new std::pair<std::string, std::string>(id, hash);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            auto* job = static_cast<std::pair<std::string, std::string>*>(p);
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            // No picture of their own: Discord's default one (by id).
            const std::string url = !job->second.empty() && job->second.find_first_of("/?&") == std::string::npos
                                        ? "https://cdn.discordapp.com/avatars/" + job->first + "/" + job->second + ".png?size=128"
                                        : "https://cdn.discordapp.com/embed/avatars/" + std::to_string((std::stoull(job->first) >> 22) % 6) + ".png";
            const HttpReply r = HttpCall(L"GET", url);
            auto* done = new std::pair<std::string, Image>(job->first, r.status == 200 ? DecodeImageBytes(r.body.data(), r.body.size(), 128) : Image{});
            delete job;
            CoUninitialize();
            if (!PostMessageW(g_main, kAvatarDone, 0, reinterpret_cast<LPARAM>(done)))
                delete done;
            return 0;
        }, job, 0, nullptr);
    }

    // --- Friends: kept on this PC (friends.json), by Discord id --------------------------------
    struct Friend
    {
        std::string id;
        std::wstring name;
        std::string avatar;
        bool discord = false;     // a Discord friend (Social SDK): not saved, not removed here
        bool online = false;      // Discord says online (Social SDK)
        std::wstring status;      // Discord's status and game, if the Social SDK is linked
        std::wstring server;      // the VI-MP server they play on (their Discord activity's party), else empty
    };
    std::vector<Friend> g_friends;
    std::wstring g_pendingJoin;
    // The joined server's slots (its INFO, from the lists), 0 when unknown.
    int JoinedSlots();   // a server to join, asked from Discord ("Join" on a friend's activity)

    fs::path FriendsJson() { return ConfigFile(L"friends.json"); }

    void SaveFriends()
    {
        std::ofstream out(FriendsJson(), std::ios::trunc | std::ios::binary);
        out << "{\n  \"friends\": [\n";
        std::vector<const Friend*> mine;
        for (const Friend& f : g_friends)
            if (!f.discord)
                mine.push_back(&f);
        for (std::size_t i = 0; i < mine.size(); ++i)
        {
            const Friend& f = *mine[i];
            std::string name = Narrow(f.name);
            for (char& ch : name)
                if (ch == '"' || ch == '\\')
                    ch = '\'';
            out << "    { \"id\": \"" << f.id << "\", \"name\": \"" << name << "\", \"avatar\": \"" << f.avatar << "\" }"
                << (i + 1 < mine.size() ? "," : "") << "\n";
        }
        out << "  ]\n}\n";
    }

    void LoadFriends()
    {
        g_friends.clear();
        std::ifstream in(FriendsJson(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        for (auto at = text.find('{', text.find('[') == std::string::npos ? text.size() : text.find('[')); at != std::string::npos && g_friends.size() < 200;
             at = text.find('{', at + 1))
        {
            const auto end = text.find('}', at);
            if (end == std::string::npos)
                break;
            const std::string obj = text.substr(at, end - at + 1);
            Friend f{ JsonField(obj, "id"), Widen(JsonField(obj, "name")), JsonField(obj, "avatar") };
            if (!f.id.empty() && f.id.find_first_not_of("0123456789") == std::string::npos)
                g_friends.push_back(f);
            at = end;
        }
    }

    bool IsFriend(const std::string& id)
    {
        return std::any_of(g_friends.begin(), g_friends.end(), [&](const Friend& f) { return f.id == id; });
    }

    void AddFriend(const std::string& id, const std::wstring& name, const std::string& avatar)
    {
        if (id.empty() || id == g_discordId || id.find_first_not_of("0123456789") != std::string::npos)
            return;
        for (Friend& f : g_friends)
            if (f.id == id)
            {
                if (f.discord)
                {
                    f.discord = false;   // a Discord friend kept here too
                    SaveFriends();
                }
                return;
            }
        g_friends.push_back({ id, name.empty() ? Widen(id) : name, avatar });
        SaveFriends();
        FetchAvatar(id, avatar);
    }

    void RemoveFriend(const std::string& id)
    {
        g_friends.erase(std::remove_if(g_friends.begin(), g_friends.end(), [&](const Friend& f) { return f.id == id; }), g_friends.end());
        SaveFriends();
    }

    // Where a friend was seen in the last 3 minutes (empty: not on a server we know).
    const Seen* FriendSeen(const std::string& id)
    {
        const auto it = g_seen.find(id);
        return it != g_seen.end() && GetTickCount64() - it->second.when < 180000 ? &it->second : nullptr;
    }

    std::vector<std::wstring> Fields(const std::wstring& line)
    {
        std::vector<std::wstring> f;
        std::size_t at = 0;
        for (auto tab = line.find(L'\t'); ; tab = line.find(L'\t', at))
        {
            f.push_back(line.substr(at, tab == std::wstring::npos ? std::wstring::npos : tab - at));
            if (tab == std::wstring::npos)
                break;
            at = tab + 1;
        }
        return f;
    }

    void AddChat(const std::wstring& text)
    {
        g_chat.push_back(text);
        if (g_chat.size() > 60)
            g_chat.erase(g_chat.begin());
    }

    // --- The server list's filters: hide full / empty / with a password, one country, the order -----
    struct ServerFilter
    {
        bool notFull = false, notEmpty = false, open = false;
        std::wstring country;   // empty: every country
        int sort = 0;           // 0 players, 1 ping, 2 name
    } g_filter;
    std::vector<int> g_view;   // the rows shown: indexes into g_servers, filtered and sorted
    constexpr int kFilterChips = 5;
    RECT g_filterChips[kFilterChips]{};

    void RebuildView()
    {
        g_view.clear();
        for (int i = 0; i < static_cast<int>(g_servers.size()); ++i)
        {
            const ServerRow& s = g_servers[i];
            if (g_filter.notFull && s.maxPlayers > 0 && s.players >= s.maxPlayers)
                continue;
            if (g_filter.notEmpty && s.players == 0)
                continue;
            if (g_filter.open && s.locked)
                continue;
            if (!g_filter.country.empty() && _wcsicmp(s.country.c_str(), g_filter.country.c_str()) != 0)
                continue;
            g_view.push_back(i);
        }
        std::stable_sort(g_view.begin(), g_view.end(), [](int a, int b)
        {
            const ServerRow &x = g_servers[a], &y = g_servers[b];
            switch (g_filter.sort)
            {
            case 1:
            {
                const int px = x.ping.load(), py = y.ping.load();
                return (px < 0 ? INT_MAX : px) < (py < 0 ? INT_MAX : py);
            }
            case 2: return _wcsicmp(x.name.c_str(), y.name.c_str()) < 0;
            default: return x.players > y.players;
            }
        });
    }
    // The rows shown (the filters applied); Shown(i): the i-th of them.
    int ServerCount()
    {
        RebuildView();
        return static_cast<int>(g_view.size());
    }
    ServerRow& Shown(int i) { return g_servers[g_view[i]]; }

    // The countries of the servers in the list, for the country filter (in the order met).
    std::vector<std::wstring> ListedCountries()
    {
        std::vector<std::wstring> out;
        for (const ServerRow& s : g_servers)
            if (!s.country.empty() && std::find(out.begin(), out.end(), s.country) == out.end())
                out.push_back(s.country);
        std::sort(out.begin(), out.end());
        return out;
    }

    std::wstring ChipText(int c)
    {
        switch (c)
        {
        case 0: return T(L"Not full", L"Non pleins");
        case 1: return T(L"Not empty", L"Non vides");
        case 2: return T(L"No password", L"Sans mot de passe");
        case 3: return T(L"Country: ", L"Pays : ") + (g_filter.country.empty() ? std::wstring(T(L"all", L"tous")) : g_filter.country);
        default: return T(L"Sort: ", L"Tri : ") + std::wstring(g_filter.sort == 1 ? L"ping" : g_filter.sort == 2 ? T(L"name", L"nom") : T(L"players", L"joueurs"));
        }
    }
    bool ChipOn(int c)
    {
        return c == 0 ? g_filter.notFull : c == 1 ? g_filter.notEmpty : c == 2 ? g_filter.open : c == 3 ? !g_filter.country.empty() : g_filter.sort != 0;
    }
    void ChipClick(int c)
    {
        if (c == 0)
            g_filter.notFull = !g_filter.notFull;
        else if (c == 1)
            g_filter.notEmpty = !g_filter.notEmpty;
        else if (c == 2)
            g_filter.open = !g_filter.open;
        else if (c == 3)
        {
            const std::vector<std::wstring> all = ListedCountries();
            auto it = std::find(all.begin(), all.end(), g_filter.country);
            g_filter.country = g_filter.country.empty() ? (all.empty() ? std::wstring() : all.front())
                             : (it == all.end() || it + 1 == all.end()) ? std::wstring() : *(it + 1);
        }
        else
            g_filter.sort = (g_filter.sort + 1) % 3;
        g_selected = -1;
    }

    // A country's flag, drawn (GDI shows no flag emoji): the common ones in their colours, else its code.
    void DrawFlag(HDC dc, const RECT& r, const std::wstring& code)
    {
        struct Flag { const wchar_t* code; bool vertical; COLORREF c[3]; int n; };
        static const Flag flags[] = {
            { L"FR", true, { RGB(0, 85, 164), RGB(255, 255, 255), RGB(239, 65, 53) }, 3 },
            { L"BE", true, { RGB(0, 0, 0), RGB(253, 218, 36), RGB(239, 51, 64) }, 3 },
            { L"IT", true, { RGB(0, 146, 70), RGB(255, 255, 255), RGB(206, 43, 55) }, 3 },
            { L"IE", true, { RGB(22, 155, 98), RGB(255, 255, 255), RGB(255, 136, 62) }, 3 },
            { L"RO", true, { RGB(0, 43, 127), RGB(252, 209, 22), RGB(206, 17, 38) }, 3 },
            { L"MX", true, { RGB(0, 104, 71), RGB(255, 255, 255), RGB(206, 17, 38) }, 3 },
            { L"CI", true, { RGB(247, 127, 0), RGB(255, 255, 255), RGB(0, 158, 96) }, 3 },
            { L"ML", true, { RGB(20, 181, 58), RGB(252, 209, 22), RGB(206, 17, 38) }, 3 },
            { L"SN", true, { RGB(0, 133, 63), RGB(253, 239, 66), RGB(227, 27, 35) }, 3 },
            { L"DE", false, { RGB(0, 0, 0), RGB(221, 0, 0), RGB(255, 206, 0) }, 3 },
            { L"NL", false, { RGB(174, 28, 40), RGB(255, 255, 255), RGB(33, 70, 139) }, 3 },
            { L"LU", false, { RGB(237, 41, 57), RGB(255, 255, 255), RGB(0, 161, 222) }, 3 },
            { L"RU", false, { RGB(255, 255, 255), RGB(0, 57, 166), RGB(213, 43, 30) }, 3 },
            { L"AT", false, { RGB(237, 41, 57), RGB(255, 255, 255), RGB(237, 41, 57) }, 3 },
            { L"HU", false, { RGB(206, 41, 57), RGB(255, 255, 255), RGB(71, 112, 80) }, 3 },
            { L"BG", false, { RGB(255, 255, 255), RGB(0, 150, 110), RGB(214, 38, 18) }, 3 },
            { L"LT", false, { RGB(253, 185, 19), RGB(0, 106, 68), RGB(193, 39, 45) }, 3 },
            { L"EE", false, { RGB(0, 114, 206), RGB(0, 0, 0), RGB(255, 255, 255) }, 3 },
            { L"UA", false, { RGB(0, 87, 183), RGB(255, 215, 0), 0 }, 2 },
            { L"PL", false, { RGB(255, 255, 255), RGB(220, 20, 60), 0 }, 2 },
            { L"ES", false, { RGB(170, 21, 27), RGB(241, 191, 0), RGB(170, 21, 27) }, 3 },
            { L"CO", false, { RGB(252, 209, 22), RGB(0, 56, 147), RGB(206, 17, 38) }, 3 },
            { L"AR", false, { RGB(116, 172, 223), RGB(255, 255, 255), RGB(116, 172, 223) }, 3 },
        };
        BoxOutline(dc, r, 0, kWhite, 60, 1);
        const int w = r.right - r.left, h = r.bottom - r.top;
        if (code.empty())
        {
            // The server did not set its country: a white flag with a question mark.
            FillBox(dc, r, 0, RGB(245, 245, 245), 255);
            SelectObject(dc, g_font.tiny);
            PlainText(dc, L"?", r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(70, 40, 90));
            return;
        }
        for (const Flag& f : flags)
            if (code == f.code)
            {
                for (int k = 0; k < f.n; ++k)
                {
                    RECT part = f.vertical ? RECT{ r.left + w * k / f.n, r.top, r.left + w * (k + 1) / f.n, r.bottom }
                                           : RECT{ r.left, r.top + h * k / f.n, r.right, r.top + h * (k + 1) / f.n };
                    if (!f.vertical && f.n == 3 && (code == L"ES"))   // Spain: the middle band twice as tall
                        part = k == 0 ? RECT{ r.left, r.top, r.right, r.top + h / 4 } : k == 1 ? RECT{ r.left, r.top + h / 4, r.right, r.bottom - h / 4 } : RECT{ r.left, r.bottom - h / 4, r.right, r.bottom };
                    FillBox(dc, part, 0, f.c[k], 255);
                }
                return;
            }
        auto fill = [&](const RECT& x, COLORREF c) { FillBox(dc, x, 0, c, 255); };
        if (code == L"CH")
        {
            fill(r, RGB(218, 41, 28));
            fill(RECT{ r.left + w / 2 - 2, r.top + 3, r.left + w / 2 + 2, r.bottom - 3 }, RGB(255, 255, 255));
            fill(RECT{ r.left + w / 2 - 6, r.top + h / 2 - 2, r.left + w / 2 + 6, r.top + h / 2 + 2 }, RGB(255, 255, 255));
            return;
        }
        if (code == L"CA")
        {
            fill(r, RGB(255, 255, 255));
            fill(RECT{ r.left, r.top, r.left + w / 4, r.bottom }, RGB(216, 6, 33));
            fill(RECT{ r.right - w / 4, r.top, r.right, r.bottom }, RGB(216, 6, 33));
            fill(RECT{ r.left + w / 2 - 3, r.top + h / 2 - 3, r.left + w / 2 + 3, r.top + h / 2 + 3 }, RGB(216, 6, 33));
            return;
        }
        if (code == L"JP")
        {
            fill(r, RGB(255, 255, 255));
            fill(RECT{ r.left + w / 2 - 4, r.top + h / 2 - 4, r.left + w / 2 + 4, r.top + h / 2 + 4 }, RGB(188, 0, 45));
            return;
        }
        if (code == L"US" || code == L"GB" || code == L"UK")
        {
            const bool us = code == L"US";
            for (int k = 0; k < 7; ++k)
                fill(RECT{ r.left, r.top + h * k / 7, r.right, r.top + h * (k + 1) / 7 }, us ? (k % 2 ? RGB(255, 255, 255) : RGB(178, 34, 52)) : RGB(1, 33, 105));
            if (us)
                fill(RECT{ r.left, r.top, r.left + w * 2 / 5, r.top + h * 4 / 7 }, RGB(60, 59, 110));
            else
            {
                fill(RECT{ r.left, r.top + h / 2 - 3, r.right, r.top + h / 2 + 3 }, RGB(255, 255, 255));
                fill(RECT{ r.left + w / 2 - 3, r.top, r.left + w / 2 + 3, r.bottom }, RGB(255, 255, 255));
                fill(RECT{ r.left, r.top + h / 2 - 1, r.right, r.top + h / 2 + 1 }, RGB(200, 16, 46));
                fill(RECT{ r.left + w / 2 - 1, r.top, r.left + w / 2 + 1, r.bottom }, RGB(200, 16, 46));
            }
            return;
        }
        if (code == L"MA" || code == L"DZ" || code == L"TN" || code == L"TR" || code == L"PT" || code == L"BR")
        {
            const COLORREF base = code == L"BR" ? RGB(0, 156, 59) : code == L"DZ" ? RGB(255, 255, 255) : RGB(193, 39, 45);
            fill(r, base);
            if (code == L"DZ")
                fill(RECT{ r.left, r.top, r.left + w / 2, r.bottom }, RGB(0, 98, 51));
            if (code == L"PT")
                fill(RECT{ r.left, r.top, r.left + w * 2 / 5, r.bottom }, RGB(0, 102, 0));
            const COLORREF mark = code == L"MA" ? RGB(0, 98, 51) : code == L"BR" ? RGB(255, 223, 0) : code == L"PT" ? RGB(255, 204, 0) : code == L"DZ" ? RGB(210, 16, 52) : RGB(255, 255, 255);
            fill(RECT{ r.left + w / 2 - 3, r.top + h / 2 - 3, r.left + w / 2 + 3, r.top + h / 2 + 3 }, mark);
            return;
        }
        // Unknown: its code in a dark box.
        FillBox(dc, r, 0, RGB(40, 30, 55), 255);
        SelectObject(dc, g_font.tiny);
        PlainText(dc, code, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kText);
    }
    const wchar_t* ButtonText(int b)
    {
        switch (b)
        {
        case 0: return T(L"JOIN", L"REJOINDRE");
        case 1: return T(L"HOST", L"HÉBERGER");
        default: return T(L"REFRESH", L"ACTUALISER");
        }
    }

    RECT ServerRect(int i)
    {
        const int y = g_serverList.top + 96 + i * kServerRowH;
        return RECT{ g_serverList.left + 10, y, g_serverList.right - 10, y + kServerRowH - 6 };
    }

    // A player's square: their Discord picture when we have it, else their initial on a colour of
    // their own (the same name, the same colour). id: their Discord id when known.
    // --- VI-MP: our profile's picture (chosen on this PC, else Discord's) ------------------------
    Image g_myPicture;
    fs::path MyPictureFile() { return ConfigFile(L"VI-MP-profile.img"); }
    void LoadMyPicture()
    {
        if (g_myPicture)
            DeleteObject(g_myPicture.bmp);
        g_myPicture = {};
        std::ifstream in(MyPictureFile(), std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!bytes.empty())
            g_myPicture = DecodeImageBytes(bytes.data(), bytes.size(), 320);
    }

    void Avatar(HDC dc, const RECT& r, const std::wstring& name, std::string id = {})
    {
        if (g_myPicture && ((!id.empty() && id == g_discordId) || (id.empty() && name == g_playerName)))
        {
            DrawCover(dc, r, g_myPicture);
            BoxOutline(dc, r, 0, kWhite, 40, 1);
            return;
        }
        if (id.empty())
        {
            if (const auto p = g_profiles.find(name); p != g_profiles.end())
                id = p->second.first;
            else if (name == g_playerName)
                id = g_discordId;
        }
        if (const auto it = g_avatars.find(id); !id.empty() && it != g_avatars.end() && it->second)
        {
            DrawCover(dc, r, it->second);
            BoxOutline(dc, r, 0, kWhite, 40, 1);
            return;
        }
        static const COLORREF colours[] = { RGB(233, 30, 140), RGB(120, 50, 200), RGB(40, 150, 220), RGB(30, 170, 120),
                                            RGB(240, 140, 40), RGB(200, 60, 60), RGB(90, 90, 210), RGB(20, 160, 170) };
        unsigned h = 2166136261u;
        for (const wchar_t ch : name)
            h = (h ^ static_cast<unsigned>(std::towlower(ch))) * 16777619u;
        BoxShape(dc, r, 0, colours[h % 8], Mix(colours[h % 8], RGB(0, 0, 0), 0.35f), 255, 255, true);
        SelectObject(dc, g_font.bold);
        PlainText(dc, name.empty() ? L"?" : std::wstring(1, static_cast<wchar_t>(std::towupper(name[0]))), r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
    }

    void PaintBrowser(HDC dc)
    {
        // Server list: a panel, the column names, then one row per server.
        Panel(dc, g_serverList);
        int live = 0;
        for (const ServerRow& s : g_servers)
            live += s.live ? 1 : 0;
        // The two lists: public (master list) and recent (the servers joined).
        for (int t = 0; t < 3; ++t)
        {
            const RECT& r = g_listTabs[t];
            const bool on = t == g_listTab, hot = PtInRect(&r, g_mouse) != 0;
            if (on)
                BoxShape(dc, RECT{ r.left, r.bottom - 3, r.right, r.bottom }, 0, kPink, kPurple, 255, 255);
            else if (hot)
                BlendRect(dc, RECT{ r.left, r.bottom - 2, r.right, r.bottom }, kWhite, 60);
            SelectObject(dc, g_font.bold);
            PlainText(dc, t == 0 ? T(L"Public", L"Publics") : t == 1 ? T(L"Recent", L"Récents") : T(L"Favorites", L"Favoris"), r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, on ? kWhite : hot ? kText : kMuted);
        }
        // The filters: small chips on the tabs' line (lit when on).
        for (int c = 0; c < kFilterChips; ++c)
        {
            const RECT& r = g_filterChips[c];
            const bool on = ChipOn(c), hot = PtInRect(&r, g_mouse) != 0;
            if (on)
                BoxShape(dc, r, 0, kPink, kPurple, 220, 220, true);
            else
                FillBox(dc, r, 0, kWhite, static_cast<BYTE>(hot ? 34 : 16));
            BoxOutline(dc, r, 0, kWhite, static_cast<BYTE>(on ? 0 : hot ? 90 : 36), 1);
            SelectObject(dc, g_font.tiny);
            PlainText(dc, ChipText(c), r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, on || hot ? kWhite : kText);
        }
        const int cName = g_serverList.left + 34, cPlayers = g_serverList.right - 330, cPing = g_serverList.right - 210, cMode = g_serverList.right - 120;
        const int hy = g_serverList.top + 60;
        const int shownCount = ServerCount();
        Label(dc, T(L"Server", L"Serveur") + std::wstring(L"   ") + std::to_wstring(live) + T(L" online / ", L" en ligne / ") + std::to_wstring(g_servers.size()) +
                      (shownCount != static_cast<int>(g_servers.size()) ? T(L"  (", L"  (") + std::to_wstring(shownCount) + T(L" shown)", L" affichés)") : std::wstring()),
              RECT{ cName, hy, cPlayers, hy + 22 });
        Label(dc, T(L"Players", L"Joueurs"), RECT{ cPlayers, hy, cPing, hy + 22 });
        Label(dc, L"Ping", RECT{ cPing, hy, cMode, hy + 22 });
        Label(dc, L"Mode", RECT{ cMode, hy, g_serverList.right - 10, hy + 22 });
        Rule(dc, g_serverList.left + 10, g_serverList.right - 10, hy + 26, 26);
        g_starRects.assign(std::min(shownCount, kMaxServers), RECT{});
        const auto favorites = ReadFavorites();
        for (int i = 0; i < shownCount && i < kMaxServers; ++i)
        {
            const ServerRow& s = Shown(i);
            const RECT r = ServerRect(i);
            if (r.bottom > g_serverList.bottom - 8)
                break;
            const float a = g_serverAnim[i].hover;
            const bool chosen = i == g_selected;
            // The chosen server: a white row with dark text, like the game's menus.
            const COLORREF ink = chosen ? RGB(30, 18, 40) : kText, quiet = chosen ? RGB(95, 80, 105) : kMuted;
            if (chosen)
            {
                const int mid = r.left + (r.right - r.left) * 3 / 5;
                FillBox(dc, RECT{ r.left, r.top, mid, r.bottom }, 0, RGB(255, 255, 255), 250);
                BoxShape(dc, RECT{ mid, r.top, r.right, r.bottom }, 0, RGB(255, 255, 255), RGB(225, 210, 235), 250, 235);
            }
            else if (a > 0.01f)
                FillBox(dc, r, 0, kWhite, static_cast<BYTE>(22 * a));
            Rule(dc, r.left, r.right, r.bottom + 2, 14);
            // Its country's flag, a lock when it has a password, the name and its line under it.
            int nameLeft = cName;
            const int my = (r.top + r.bottom) / 2;
            if (s.live)
            {
                DrawFlag(dc, RECT{ cName, my - 8, cName + 24, my + 8 }, s.country);   // no country: a white flag
                nameLeft += 32;
            }
            if (s.locked)
            {
                SelectObject(dc, g_font.icon);
                PlainText(dc, L"\xE72E", RECT{ nameLeft, r.top, nameLeft + 22, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
                nameLeft += 24;
            }
            SelectObject(dc, g_font.bold);
            const bool hasDesc = !s.desc.empty();
            PlainText(dc, s.name, RECT{ nameLeft, r.top + (hasDesc ? 4 : 0), cPlayers - 10, hasDesc ? my + 2 : r.bottom },
                      DT_LEFT | (hasDesc ? DT_BOTTOM : DT_VCENTER) | DT_SINGLELINE | DT_END_ELLIPSIS, chosen ? ink : a > 0.5f ? kWhite : kText);
            if (hasDesc)
            {
                SelectObject(dc, g_font.tiny);
                PlainText(dc, s.desc, RECT{ nameLeft, my + 3, cPlayers - 10, r.bottom - 2 }, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS, quiet);
            }
            SelectObject(dc, g_font.normal);
            // Players as a small fill bar under the count ("-" until the server answered).
            const std::wstring count = s.live || s.maxPlayers > 0 ? std::to_wstring(s.players) + L" / " + std::to_wstring(s.maxPlayers) : L"\x2014";
            PlainText(dc, count, RECT{ cPlayers, r.top, cPing, r.bottom - 8 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, ink);
            const int barW = 64, fill = s.maxPlayers > 0 ? barW * std::min(s.players, s.maxPlayers) / s.maxPlayers : 0;
            BlendRect(dc, RECT{ cPlayers, r.bottom - 6, cPlayers + barW, r.bottom - 4 }, kWhite, 30);
            if (fill > 0)
                BoxShape(dc, RECT{ cPlayers, r.bottom - 6, cPlayers + fill, r.bottom - 4 }, 0, kPink, kPurple, 255, 255);
            // Ping: a coloured dot, green, amber, red; grey while measuring or unreachable.
            const int ping = s.ping.load();
            const COLORREF dot = ping < 0 ? RGB(110, 100, 125) : ping < 80 ? RGB(80, 220, 130) : ping < 160 ? RGB(250, 190, 70) : RGB(240, 80, 90);
            const int cy = (r.top + r.bottom) / 2;
            FillBox(dc, RECT{ cPing, cy - 4, cPing + 8, cy + 4 }, 0, dot, 255);
            PlainText(dc, ping == -2 ? L"..." : (ping < 0 ? T(L"offline", L"hors ligne") : std::to_wstring(ping) + L" ms"), RECT{ cPing + 16, r.top, cMode, r.bottom },
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, ping == -1 ? quiet : ink);
            PlainText(dc, s.mode, RECT{ cMode, r.top, r.right - 40, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, quiet);
            // The favorite star (filled pink when it is one).
            const bool fav = std::any_of(favorites.begin(), favorites.end(), [&](const auto& f) { return _wcsicmp(f.first.c_str(), s.address.c_str()) == 0; });
            const RECT star{ r.right - 36, (r.top + r.bottom) / 2 - 14, r.right - 8, (r.top + r.bottom) / 2 + 14 };
            g_starRects[i] = star;
            SelectObject(dc, g_font.icon);
            PlainText(dc, fav ? L"\xE735" : L"\xE734", star, DT_CENTER | DT_VCENTER | DT_SINGLELINE,
                      fav ? RGB(240, 110, 170) : PtInRect(&star, g_mouse) ? (chosen ? ink : kWhite) : quiet);
        }
        if (g_servers.empty())
        {
            SelectObject(dc, g_font.normal);
            RECT body = ServerRect(0);
            body.bottom = body.top + 100;
            SetTextColor(dc, kMuted);
            const std::wstring text =
                g_listTab == 2 ? std::wstring(T(L"No favorite yet: click the star of a server to keep it here.", L"Aucun favori pour l'instant : cliquez sur l'étoile d'un serveur pour le garder ici."))
                : g_listTab == 1 ? std::wstring(T(L"No recent server yet: the servers you join are kept here.", L"Pas encore de serveur récent : les serveurs rejoints s'ajoutent ici."))
                : g_masterState == 0 ? std::wstring(T(L"Loading the server list...", L"Chargement de la liste des serveurs..."))
                : g_masterState == 2 ? std::wstring(T(L"The VI-MP server list is not available right now: join a server by its IP (on the right).",
                                                    L"Connexion au serveur VI-MP non disponible pour le moment, rejoignez un serveur par IP (à droite)."))
                                     : std::wstring(T(L"No public server online right now. Host starts yours.", L"Aucun serveur public en ligne pour l'instant. Héberger lance le vôtre."));
            DrawTextW(dc, text.c_str(), -1, &body, DT_LEFT | DT_WORDBREAK);
        }
        // Side: direct connect, the buttons, the chosen server.
        Panel(dc, g_side);
        Label(dc, T(L"Direct connect", L"Connexion directe"), RECT{ g_side.left + 20, g_side.top + 16, g_side.right - 20, g_side.top + 36 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        const bool addrFocus = g_mpFocus == ServerCount();
        Field(dc, g_addressBox, addrFocus);
        std::wstring addr = g_address.empty() && !addrFocus ? T(L"host:port", L"hôte:port") : g_address;
        if (addrFocus && (GetTickCount64() / 500) % 2 == 0)
            addr += L"|";
        SelectObject(dc, g_font.normal);
        PlainText(dc, addr, RECT{ g_addressBox.left + 12, g_addressBox.top, g_addressBox.right - 8, g_addressBox.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
                  g_address.empty() && !addrFocus ? kMuted : kWhite);
        for (int b = 0; b < kMpButtons; ++b)
        {
            const Anim& a = g_buttonAnim[b];
            const int grow = static_cast<int>(a.hover * 2.0f - a.press * 2.0f);
            const RECT r{ g_buttons[b].left - grow, g_buttons[b].top - grow, g_buttons[b].right + grow, g_buttons[b].bottom + grow };
            Button(dc, r, ButtonText(b), b == 0 ? g_font.play : g_font.bold, b == 0, a.hover, a.press);
        }
        const int dy = g_buttons[kMpButtons - 1].bottom + 22;
        if (dy + 120 < g_side.bottom)
        {
            Rule(dc, g_side.left + 20, g_side.right - 20, dy, 26);
            Label(dc, T(L"Chosen server", L"Serveur choisi"), RECT{ g_side.left + 20, dy + 12, g_side.right - 20, dy + 32 });
            if (g_selected >= 0 && g_selected < ServerCount())
            {
                const ServerRow& s = Shown(g_selected);
                // The VI-MP version it runs; a different one than ours cannot be joined (the server refuses it).
                const std::wstring ours = VI_MP_VERSION_WSTR;
                const std::wstring version = !s.version.empty() ? (s.version == ours ? s.version : s.version + T(L"  (yours: ", L"  (la vôtre : ") + ours + L")")
                                           : s.live ? std::wstring(T(L"older than 0.1.1", L"antérieure à 0.1.1")) : std::wstring(L"\x2014");
                SelectObject(dc, g_font.big);
                PlainText(dc, s.name, RECT{ g_side.left + 20, dy + 38, g_side.right - 20, dy + 68 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
                const std::pair<std::wstring, std::wstring> lines[] = {
                    { T(L"Address", L"Adresse"), s.address },
                    { L"Mode", s.mode.empty() ? L"\x2014" : s.mode },
                    { T(L"Country", L"Pays"), s.country.empty() ? L"\x2014" : s.country },
                    { L"Version", version },
                    { T(L"Access", L"Accès"), !s.live ? L"\x2014" : s.locked ? T(L"Password", L"Mot de passe") : T(L"Open", L"Ouvert") } };
                int ly = dy + 74;
                for (const auto& [key, value] : lines)
                {
                    if (ly + 22 > g_side.bottom - 10)
                        break;
                    Label(dc, key, RECT{ g_side.left + 20, ly, g_side.left + 110, ly + 22 });
                    SelectObject(dc, g_font.normal);
                    PlainText(dc, value, RECT{ g_side.left + 110, ly, g_side.right - 20, ly + 22 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kText);
                    ly += 26;
                }
                // The resources the server runs, as tags under Access.
                if (!s.resources.empty() && ly + 50 < g_side.bottom - 10)
                {
                    Label(dc, T(L"Resources", L"Ressources"), RECT{ g_side.left + 20, ly + 6, g_side.right - 20, ly + 26 });
                    ly += 32;
                    int x = g_side.left + 20;
                    SelectObject(dc, g_font.normal);
                    for (const std::wstring& res : s.resources)
                    {
                        const int w = TextWidth(dc, g_font.normal, res) + 22;
                        if (x + w > g_side.right - 20)
                        {
                            x = g_side.left + 20;
                            ly += 32;
                        }
                        if (ly + 26 > g_side.bottom - 10)
                            break;
                        const RECT tag{ x, ly, x + w, ly + 26 };
                        FillBox(dc, tag, 0, kWhite, 26);
                        BoxOutline(dc, tag, 0, kPink, 140, 1);
                        PlainText(dc, res, tag, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kText);
                        x += w + 8;
                    }
                }
            }
            else
            {
                SelectObject(dc, g_font.normal);
                PlainText(dc, T(L"Click a server in the list.", L"Cliquez sur un serveur de la liste."), RECT{ g_side.left + 20, dy + 38, g_side.right - 20, dy + 62 },
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kMuted);
            }
        }
    }

    // --- VI-MP: side bar, page header, profile -------------------------
    constexpr int kNavW = kMpNavW, kNavItems = 6;
    RECT g_navPanel{}, g_nav[kNavItems]{}, g_statTiles[4]{}, g_cards[2]{};
    Anim g_navAnim[kNavItems], g_cardAnim[2];
    int g_cardFocus = 0;

    bool InLobby() { return g_net != INVALID_SOCKET && !g_lobbyName.empty(); }
    // The side bar's items: 0 Home, 1 Profile, 2 Servers, 3 Friends, 4 Settings, 5 Quit. No lobby: joining a
    // server starts the game (kNavLobby is no item, kept for the old lobby screen's code).
    constexpr int kNavLobby = -100, kNavSettings = 4, kNavQuit = 5;
    int NavIndex()
    {
        switch (g_screen)
        {
        case Screen::Profile: return 0;
        case Screen::Account: return 1;
        case Screen::Browser: return 2;
        case Screen::Friends: return 3;
        case Screen::Lobby: return 2;
        case Screen::Settings: return kNavSettings;
        default: return -1;
        }
    }
    bool NavEnabled(int) { return true; }
    const wchar_t* NavIcon(int i)
    {
        static const wchar_t* icons[kNavItems] = { L"\xE80F", L"\xE77B", L"\xE774", L"\xE716", L"\xE713", L"\xE7E8" };
        return icons[i];
    }
    const wchar_t* NavText(int i)
    {
        switch (i)
        {
        case 0: return L"Home";
        case 1: return T(L"Profile", L"Profil");
        case 2: return T(L"Servers", L"Serveurs");
        case 3: return T(L"Friends", L"Amis");
        case kNavSettings: return T(L"Settings", L"Paramètres");
        default: return T(L"Quit", L"Quitter");
        }
    }

    // VI-MP's pages as tabs on one line under the page's name, like the game's own menus: LB / RB around
    // them (PgUp / PgDn, the pad's shoulders go from one to the next), the current one white. The player
    // (picture and name) at the right end. Quit: the Back key on Home (the hints at the bottom).
    void PaintNav(HDC dc, const RECT& client)
    {
        const int top = 70, bottom = 104;
        int x = g_serverList.left;
        const auto pad = [&](const wchar_t* glyph)
        {
            const int w = std::max(34, TextWidth(dc, g_font.tiny, glyph) + 14);
            const RECT g{ x, top + 6, x + w, bottom - 6 };
            BoxOutline(dc, g, 6, kWhite, 200, 1);
            SelectObject(dc, g_font.tiny);
            PlainText(dc, glyph, g, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
            x += w + 8;
        };
        pad(ShoulderLabel(false));
        const int active = NavIndex();
        for (int i = 0; i < kNavItems; ++i)
        {
            if (i == kNavQuit)
            {
                g_nav[i] = {};
                continue;
            }
            std::wstring name = NavText(i);
            CharUpperBuffW(name.data(), static_cast<DWORD>(name.size()));
            const int w = TextWidth(dc, g_font.tab, name) + 34;
            const RECT r{ x, top, x + w, bottom };
            g_nav[i] = r;
            const bool on = i == active;
            const float h = g_navAnim[i].hover;
            FillBox(dc, r, 0, on ? RGB(255, 255, 255) : RGB(20, 10, 30), static_cast<BYTE>(on ? 255 : 70 + 60 * h));
            SelectObject(dc, g_font.tab);
            PlainText(dc, name, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE, on ? RGB(40, 20, 50) : RGB(235, 225, 240));
            if (i == 3 && !g_friends.empty())
            {
                int online = 0;
                for (const Friend& f : g_friends)
                    online += FriendSeen(f.id) || f.online ? 1 : 0;
                if (online)
                {
                    const RECT dot{ r.right - 12, r.top + 5, r.right - 4, r.top + 13 };
                    FillBox(dc, dot, 4, RGB(80, 220, 130), 255);
                }
            }
            x += w + 4;
        }
        x += 4;
        pad(ShoulderLabel(true));
        // The player at the right end: picture, name, Discord.
        const int right = g_side.right;
        Avatar(dc, RECT{ right - 34, top, right, bottom }, g_playerName, g_discordId);
        SelectObject(dc, g_font.bold);
        PlainText(dc, g_playerName, RECT{ right - 300, top - 2, right - 44, top + 18 }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
        Label(dc, InLobby() ? T(L"On ", L"Sur ") + g_lobbyName : g_discordName.empty() ? std::wstring(T(L"Offline", L"Hors ligne")) : L"Discord : " + ShownDiscordName(),
              RECT{ right - 300, top + 16, right - 44, bottom }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, InLobby() ? RGB(120, 225, 160) : kMuted);
        (void)client;
    }

    // The page's name at the top of the content, a line under it, the dev badge on the right.
    void PaintPageHeader(HDC dc, const RECT& client)
    {
        const int left = g_serverList.left;
        std::wstring title, sub;
        switch (g_screen)
        {
        case Screen::Profile:
            title = L"HOME";
            sub = T(L"Welcome, ", L"Bienvenue, ") + g_playerName;
            break;
        case Screen::Account:
            title = T(L"PROFILE", L"PROFIL");
            sub = T(L"Your in-game name and your picture", L"Votre pseudo en jeu et votre image");
            break;
        case Screen::Browser:
            title = T(L"SERVERS", L"SERVEURS");
            sub = T(L"Choose a server, or type its address", L"Choisissez un serveur ou saisissez son adresse");
            break;
        case Screen::Lobby:
            title = T(L"LOBBY", L"SALON");
            sub = g_lobbyName + T(L"  \x2022  the players and the chat, Play starts the game", L"  \x2022  les joueurs et le chat, Jouer lance le jeu");
            break;
        case Screen::Friends:
            title = T(L"FRIENDS", L"AMIS");
            sub = T(L"Where your friends play", L"Où jouent vos amis");
            break;
        default:
            title = T(L"SETTINGS", L"PARAMÈTRES");
            sub = T(L"VI-MP and the game", L"VI-MP et le jeu");
            break;
        }
        // The page's name (condensed capitals, like the game's menus), its line beside it in small.
        SelectObject(dc, g_font.play);
        ShadowText(dc, title, RECT{ left, 14, client.right - 300, 62 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        const int tw = TextWidth(dc, g_font.play, title);
        SelectObject(dc, g_font.normal);
        PlainText(dc, sub, RECT{ left + tw + 22, 30, client.right - 420, 58 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kMuted);
        DrawDevBadge(dc, g_side.right, 22);
        const int badge = TextWidth(dc, g_font.tiny, T(L"IN DEVELOPMENT", L"EN DÉVELOPPEMENT")) + 24;
        PaintMusicControl(dc, g_side.right - badge - 14, 22);
    }

    // A small statistic: a square of the accent with its icon, then its name and value.
    // The Discord name as shown: hidden in streamer mode (Settings).
    std::wstring ShownDiscordName() { return g_streamer ? std::wstring(T(L"Hidden (streamer mode)", L"Masqué (mode streamer)")) : g_discordName; }

    void StatTile(HDC dc, const RECT& r, const wchar_t* icon, const std::wstring& label, const std::wstring& value, COLORREF valueColour = kWhite)
    {
        SoftShadow(dc, r, 0, 10, 5, 110);
        FillBox(dc, r, 0, kPanel, 120);   // see-through, like the tabs at the top
        BoxOutline(dc, r, 0, kWhite, 22, 1);
        const int side = r.bottom - r.top;
        const RECT sq{ r.left, r.top, r.left + side, r.bottom };
        BoxShape(dc, sq, 0, kPink, kPurple, 240, 240, true);
        SelectObject(dc, g_font.iconBig);
        PlainText(dc, icon, sq, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
        Label(dc, label, RECT{ sq.right + 16, r.top + 12, r.right - 12, r.top + 32 });
        SelectObject(dc, g_font.big);
        PlainText(dc, value, RECT{ sq.right + 16, r.top + 34, r.right - 12, r.bottom - 10 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, valueColour);
    }

    void PaintProfile(HDC dc)
    {
        int live = 0;
        for (const ServerRow& s : g_servers)
            live += s.live ? 1 : 0;
        StatTile(dc, g_statTiles[0], L"\xE77B", T(L"Player name", L"Pseudo"), g_playerName);
        // Discord: their picture in the square, else the icon.
        StatTile(dc, g_statTiles[1], L"\xE8F2", L"Discord", g_discordName.empty() ? T(L"Not linked", L"Non lié") : ShownDiscordName(), g_discordName.empty() ? kMuted : kWhite);
        // The player's own picture on the player tile; the Discord tile keeps Discord's (hidden in streamer mode).
        if (g_myPicture)
        {
            const RECT& t = g_statTiles[0];
            DrawCover(dc, RECT{ t.left, t.top, t.left + (t.bottom - t.top), t.bottom }, g_myPicture);
        }
        if (g_streamer)
            ;
        else if (const auto it = g_avatars.find(g_discordId); it != g_avatars.end() && it->second)
        {
            const RECT& t = g_statTiles[1];
            DrawCover(dc, RECT{ t.left, t.top, t.left + (t.bottom - t.top), t.bottom }, it->second);
        }
        StatTile(dc, g_statTiles[2], L"\xE774", T(L"Servers", L"Serveurs"), std::to_wstring(ServerCount()) + T(L"  (", L"  (") + std::to_wstring(live) + T(L" online)", L" en ligne)"));
        // Online: signed in with Discord and the server list answers (or on a server).
        const bool online = InLobby() || (!g_discordName.empty() && g_masterState == 1);
        StatTile(dc, g_statTiles[3], L"\xE8BD", T(L"Status", L"Statut"), InLobby() ? g_lobbyName : online ? T(L"Online", L"En ligne") : T(L"Offline", L"Hors ligne"),
                 online ? RGB(120, 225, 160) : kWhite);
        // The two big cards: play online (the server list), host (a server on this PC).
        const wchar_t* labels[2] = { T(L"PLAY ONLINE", L"JOUER EN LIGNE"), T(L"HOST", L"HÉBERGER") };
        const wchar_t* subs[2] = { T(L"The server list: join your friends.", L"La liste des serveurs : rejoignez vos amis."),
                                   T(L"Start your server on this PC and join it.", L"Lancez votre serveur sur ce PC et rejoignez-le.") };
        static const float fx[2] = { 0.5f, 0.35f }, fy[2] = { 0.5f, 0.4f }, zoom[2] = { 1.0f, 1.05f };
        for (int pass = 0; pass < 2; ++pass)   // the focused one last, over the other
        {
            const int i = pass == 0 ? 1 - g_cardFocus : g_cardFocus;
            DrawTile(dc, g_cards[i], i, fx[i], fy[i], zoom[i], labels[i], subs[i], g_cardAnim[i], g_font.tile, &g_mpCard[i]);
            // Its icon in an accent square, top left.
            const int grow = static_cast<int>(g_cardAnim[i].hover * 5.0f - g_cardAnim[i].press * 5.0f);
            const RECT sq{ g_cards[i].left - grow + 22, g_cards[i].top - grow + 22, g_cards[i].left - grow + 22 + 52, g_cards[i].top - grow + 22 + 52 };
            BoxShape(dc, sq, 0, kPink, kPurple, 235, 235, true);
            SelectObject(dc, g_font.iconBig);
            PlainText(dc, i == 0 ? L"\xE768" : L"\xE968", sq, DT_CENTER | DT_VCENTER | DT_SINGLELINE, kWhite);
        }
    }

    // --- VI-MP: profile (the in-game name, the picture) -----------------------------------------
    int g_accFocus = 0;   // 0 the name, 1 choose a picture, 2 Discord's picture
    RECT g_accPicture{}, g_accField{}, g_accButtons[2]{};
    Anim g_accAnim[2];

    // --- VI-MP: achievements (this PC: Content\config\vimp_stats.txt) -------------------------
    // Generic ones, unlocked by playing: servers joined, time in VI-MP, hosting, friends.
    struct Stats { int joins = 0, hosted = 0; double minutes = 0; std::set<std::string> servers; bool loaded = false; } g_stats;

    void LoadStats()
    {
        if (g_stats.loaded)
            return;
        g_stats.loaded = true;
        std::ifstream in(ConfigFile(L"vimp_stats.txt"), std::ios::binary);
        for (std::string line; std::getline(in, line);)
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.rfind("joins=", 0) == 0) g_stats.joins = atoi(line.c_str() + 6);
            else if (line.rfind("hosted=", 0) == 0) g_stats.hosted = atoi(line.c_str() + 7);
            else if (line.rfind("minutes=", 0) == 0) g_stats.minutes = atof(line.c_str() + 8);
            else if (line.rfind("server=", 0) == 0) g_stats.servers.insert(line.substr(7));
        }
    }

    void SaveStats()
    {
        std::ofstream out(ConfigFile(L"vimp_stats.txt"), std::ios::binary | std::ios::trunc);
        out << "joins=" << g_stats.joins << "\nhosted=" << g_stats.hosted << "\nminutes=" << static_cast<long long>(g_stats.minutes) << "\n";
        for (const std::string& sv : g_stats.servers)
            out << "server=" << sv << "\n";
    }

    void StatJoin(const std::wstring& address)
    {
        LoadStats();
        ++g_stats.joins;
        g_stats.servers.insert(Narrow(address));
        SaveStats();
    }
    void StatHost()
    {
        LoadStats();
        ++g_stats.hosted;
        SaveStats();
    }
    // A minute in the game (VI-MP's game running), from the launcher's timer.
    void StatMinute()
    {
        LoadStats();
        g_stats.minutes += 1;
        SaveStats();
    }

    struct Achievement { const wchar_t* en; const wchar_t* fr; const wchar_t* aboutEn; const wchar_t* aboutFr; double have, need; };

    std::vector<Achievement> Achievements()
    {
        LoadStats();
        const double servers = static_cast<double>(g_stats.servers.size()), hours = g_stats.minutes / 60.0, friends = static_cast<double>(g_friends.size());
        return {
            { L"First steps", L"Premiers pas", L"Join a server", L"Rejoindre un serveur", servers, 1 },
            { L"Explorer", L"Explorateur", L"Join 10 different servers", L"Rejoindre 10 serveurs différents", servers, 10 },
            { L"Regular", L"Habitué", L"Join servers 50 times", L"Rejoindre des serveurs 50 fois", static_cast<double>(g_stats.joins), 50 },
            { L"Getting started", L"Mise en route", L"Play 1 hour", L"Jouer 1 heure", hours, 1 },
            { L"Veteran", L"Vétéran", L"Play 10 hours", L"Jouer 10 heures", hours, 10 },
            { L"Legend", L"Légende", L"Play 100 hours", L"Jouer 100 heures", hours, 100 },
            { L"Host", L"Hôte", L"Host a server", L"Héberger un serveur", static_cast<double>(g_stats.hosted), 1 },
            { L"Social", L"Sociable", L"Have 5 friends", L"Avoir 5 amis", friends, 5 },
            { L"Popular", L"Populaire", L"Have 20 friends", L"Avoir 20 amis", friends, 20 },
        };
    }

    // Under the profile: the achievements as tiles, unlocked ones in colour, the others with their progress.
    // More than fits (a small window): they scroll (wheel), with a scroll bar.
    int g_achScroll = 0, g_achMax = 0;
    RECT g_achArea{};
    void PaintAchievements(HDC dc, int top)
    {
        const std::vector<Achievement> list = Achievements();
        int unlocked = 0;
        for (const Achievement& a : list)
            unlocked += a.have >= a.need ? 1 : 0;
        Rule(dc, g_serverList.left + 10, g_serverList.right - 10, top, 26);
        Label(dc, T(L"Achievements", L"Succès"), RECT{ g_serverList.left + 24, top + 12, g_serverList.right - 24, top + 32 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        Label(dc, std::to_wstring(unlocked) + L" / " + std::to_wstring(list.size()), RECT{ g_serverList.left + 24, top + 12, g_serverList.right - 24, top + 32 },
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        const int cols = 3, gap = 12, left = g_serverList.left + 20, width = g_serverList.right - 34 - left;
        const int w = (width - gap * (cols - 1)) / cols, h = 64;
        g_achArea = RECT{ g_serverList.left + 10, top + 40, g_serverList.right - 10, g_serverList.bottom - 10 };
        const int rowsTotal = (static_cast<int>(list.size()) + cols - 1) / cols;
        g_achMax = std::max(0, rowsTotal * (h + gap) - gap - static_cast<int>(g_achArea.bottom - g_achArea.top - 4));
        g_achScroll = std::clamp(g_achScroll, 0, g_achMax);
        if (g_achMax > 0)
        {
            const RECT track{ g_serverList.right - 18, g_achArea.top, g_serverList.right - 14, g_achArea.bottom };
            FillBox(dc, track, 0, kWhite, 22);
            const int th = track.bottom - track.top, view = g_achArea.bottom - g_achArea.top;
            const int hh = std::max(30, th * view / (view + g_achMax)), y = track.top + (th - hh) * g_achScroll / g_achMax;
            FillBox(dc, RECT{ track.left, y, track.right, y + hh }, 0, kWhite, 120);
        }
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, g_achArea.left, g_achArea.top, g_achArea.right, g_achArea.bottom);
        for (std::size_t i = 0; i < list.size(); ++i)
        {
            const Achievement& a = list[i];
            const int x = left + static_cast<int>(i % cols) * (w + gap), y = top + 44 - g_achScroll + static_cast<int>(i / cols) * (h + gap);
            if (y > g_achArea.bottom || y + h < g_achArea.top)
                continue;
            const RECT r{ x, y, x + w, y + h };
            const bool done = a.have >= a.need;
            if (done)
                BoxShape(dc, r, 0, kPink, kPurple, 200, 200);
            else
                FillBox(dc, r, 0, kWhite, 14);
            BoxOutline(dc, r, 0, kWhite, static_cast<BYTE>(done ? 90 : 30), 1);
            SelectObject(dc, g_font.icon);
            PlainText(dc, done ? L"\xE735" : L"\xE72E", RECT{ r.left + 10, r.top, r.left + 40, r.bottom }, DT_CENTER | DT_VCENTER | DT_SINGLELINE, done ? kWhite : kMuted);
            SelectObject(dc, g_font.bold);
            PlainText(dc, T(a.en, a.fr), RECT{ r.left + 48, r.top + 10, r.right - 10, r.top + 32 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, done ? kWhite : kText);
            SelectObject(dc, g_font.normal);
            std::wstring sub = T(a.aboutEn, a.aboutFr);
            if (!done)
            {
                wchar_t p[48];
                swprintf_s(p, L"  (%d / %d)", static_cast<int>(a.have), static_cast<int>(a.need));
                sub += p;
            }
            PlainText(dc, sub, RECT{ r.left + 48, r.top + 32, r.right - 10, r.bottom - 8 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, done ? kWhite : kMuted);
        }
        RestoreDC(dc, saved);
    }

    void PaintAccount(HDC dc)
    {
        Panel(dc, g_serverList);
        Label(dc, T(L"Your profile", L"Votre profil"), RECT{ g_serverList.left + 24, g_serverList.top + 16, g_serverList.right - 24, g_serverList.top + 36 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        Rule(dc, g_serverList.left + 10, g_serverList.right - 10, g_serverList.top + 48, 26);
        // The picture, big, with the name under it.
        SoftShadow(dc, g_accPicture, 0, 14, 6, 140);
        Avatar(dc, g_accPicture, g_playerName, g_discordId);
        BoxOutline(dc, g_accPicture, 0, kPink, 210, 2);
        SelectObject(dc, g_font.big);
        PlainText(dc, g_playerName, RECT{ g_accPicture.left - 40, g_accPicture.bottom + 12, g_accPicture.right + 40, g_accPicture.bottom + 52 },
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
        SelectObject(dc, g_font.normal);
        PlainText(dc, g_discordName.empty() ? std::wstring(T(L"Discord: not linked", L"Discord : non lié")) : L"Discord : " + ShownDiscordName(),
                  RECT{ g_accPicture.left - 40, g_accPicture.bottom + 52, g_accPicture.right + 40, g_accPicture.bottom + 76 }, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kMuted);
        // The in-game name.
        const int fx = g_accField.left;
        Label(dc, T(L"In-game name", L"Pseudo en jeu"), RECT{ fx, g_accField.top - 26, g_accField.right, g_accField.top - 4 });
        const bool focus = g_accFocus == 0;
        // No box: the name on a line, pink while it is typed in.
        FillBox(dc, RECT{ g_accField.left, g_accField.bottom - 2, g_accField.right, g_accField.bottom }, 0, focus ? RGB(240, 110, 170) : kWhite, static_cast<BYTE>(focus ? 255 : 70));
        std::wstring text = g_playerName;
        if (focus && (GetTickCount64() / 500) % 2 == 0)
            text += L"|";
        SelectObject(dc, g_font.normal);
        PlainText(dc, text, RECT{ g_accField.left + 12, g_accField.top, g_accField.right - 8, g_accField.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
        RECT note{ fx, g_accField.bottom + 12, g_accField.right, g_accField.bottom + 110 };
        SetTextColor(dc, kMuted);
        DrawTextW(dc, T(L"Letters, digits, spaces, _ and -, 20 at most. It is the name the players see in game and in the chat; saved as you type.",
                        L"Lettres, chiffres, espaces, _ et -, 20 au plus. C'est le nom que les joueurs voient en jeu et dans le chat ; enregistré dès la saisie."),
                  -1, &note, DT_LEFT | DT_WORDBREAK);
        // Side: the picture.
        Panel(dc, g_side);
        Label(dc, T(L"Picture", L"Image"), RECT{ g_side.left + 20, g_side.top + 16, g_side.right - 20, g_side.top + 36 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        const wchar_t* labels[2] = { T(L"CHOOSE A PICTURE", L"CHOISIR UNE IMAGE"), T(L"USE DISCORD'S", L"PRENDRE CELLE DE DISCORD") };
        for (int b = 0; b < 2; ++b)
            Button(dc, g_accButtons[b], labels[b], g_font.bold, b == 0, g_accAnim[b].hover, g_accAnim[b].press);
        RECT side{ g_side.left + 20, g_accButtons[1].bottom + 20, g_side.right - 20, g_side.bottom - 14 };
        PaintAchievements(dc, g_accPicture.bottom + 96);
        SetTextColor(dc, kMuted);
        DrawTextW(dc, g_myPicture ? T(L"Your picture is kept on this PC (PNG, JPEG...). Square ones look best.",
                                      L"Votre image est enregistrée sur ce PC (PNG, JPEG...). Les images carrées rendent le mieux.")
                                  : T(L"No picture chosen: your Discord picture is used.", L"Aucune image choisie : votre photo Discord est utilisée."),
                  -1, &side, DT_LEFT | DT_WORDBREAK);
        // The Discord account, apart: shown, never changed here (sign-in decides it). Hidden in streamer mode.
        const int dy = g_accButtons[1].bottom + 110;
        Rule(dc, g_side.left + 20, g_side.right - 20, dy, 26);
        Label(dc, L"Discord", RECT{ g_side.left + 20, dy + 12, g_side.right - 20, dy + 32 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        const std::pair<std::wstring, std::wstring> rows[] = {
            { T(L"Name", L"Nom"), g_discordName.empty() ? std::wstring(T(L"Not linked", L"Non lié")) : ShownDiscordName() },
            { L"ID", g_discordId.empty() ? std::wstring(L"\x2014") : g_streamer ? std::wstring(T(L"Hidden", L"Masqué")) : Widen(g_discordId) } };
        // As the settings' rows: the name on the left, the value on the right, a thin line under each.
        int ry = dy + 40;
        for (const auto& [key, value] : rows)
        {
            const RECT row{ g_side.left + 12, ry, g_side.right - 12, ry + 42 };
            FillBox(dc, row, 0, kWhite, 14);
            BlendRect(dc, RECT{ row.left, row.bottom - 1, row.right, row.bottom }, kWhite, 40);
            SelectObject(dc, g_font.normal);
            PlainText(dc, key, RECT{ row.left + 14, row.top, row.left + 120, row.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(240, 232, 245));
            PlainText(dc, value, RECT{ row.left + 120, row.top, row.right - 14, row.bottom }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
            ry += 46;
        }
        RECT discordNote{ g_side.left + 20, ry + 6, g_side.right - 20, g_side.bottom - 14 };
        SelectObject(dc, g_font.normal);
        SetTextColor(dc, kMuted);
        DrawTextW(dc, T(L"From your Discord sign-in: not editable here.", L"Vient de votre connexion Discord : non modifiable ici."),
                  -1, &discordNote, DT_LEFT | DT_WORDBREAK);
    }

    // --- VI-MP: friends ----------------------------------------------------------------------
    std::wstring g_friendInput;        // a Discord id to add
    int g_friendFocus = 0;             // 0..n-1 friends, n the id field, n+1 Add, n+2 Refresh
    int g_friendScroll = 0;            // the first friend shown (more friends than rows: a scroll bar)
    RECT g_friendField{}, g_friendButtons[2]{};
    Anim g_friendAnim[2];
    std::vector<RECT> g_friendJoin, g_friendRemove;   // per friend (empty rect: none)
    std::vector<std::pair<RECT, std::wstring>> g_lobbyAdd;   // the lobby's "+ friend" squares, by player

    RECT FriendRect(int i)
    {
        const int y = g_serverList.top + 60 + i * 52;
        return RECT{ g_serverList.left + 10, y, g_serverList.right - 10, y + 46 };
    }
    int VisibleFriends()
    {
        return std::max(0, static_cast<int>((g_serverList.bottom - 10 - (g_serverList.top + 60)) / 52));
    }

    void PaintFriends(HDC dc)
    {
        Panel(dc, g_serverList);
        int online = 0;
        for (const Friend& f : g_friends)
            online += FriendSeen(f.id) || f.online ? 1 : 0;
        Label(dc, T(L"Your friends", L"Vos amis"), RECT{ g_serverList.left + 24, g_serverList.top + 16, g_serverList.right - 24, g_serverList.top + 36 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        Label(dc, std::to_wstring(online) + T(L" online / ", L" en ligne / ") + std::to_wstring(g_friends.size()),
              RECT{ g_serverList.left + 24, g_serverList.top + 16, g_serverList.right - 24, g_serverList.top + 36 }, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        Rule(dc, g_serverList.left + 10, g_serverList.right - 10, g_serverList.top + 48, 26);
        // Online first.
        std::vector<int> order(g_friends.size());
        for (std::size_t i = 0; i < order.size(); ++i)
            order[i] = static_cast<int>(i);
        const auto rank = [](const Friend& f) { return FriendSeen(f.id) ? 2 : f.online ? 1 : 0; };
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return rank(g_friends[a]) > rank(g_friends[b]); });
        g_friendJoin.assign(g_friends.size(), RECT{});
        g_friendRemove.assign(g_friends.size(), RECT{});
        g_friendScroll = std::clamp(g_friendScroll, 0, std::max(0, static_cast<int>(order.size()) - VisibleFriends()));
        const int shown = std::min(static_cast<int>(order.size()) - g_friendScroll, VisibleFriends());
        if (static_cast<int>(order.size()) > VisibleFriends())
        {
            // The scroll bar (wheel, or Up / Down past the ends).
            const RECT track{ g_serverList.right - 8, g_serverList.top + 60, g_serverList.right - 4, g_serverList.bottom - 10 };
            FillBox(dc, track, 0, kWhite, 22);
            const int th = track.bottom - track.top, total = static_cast<int>(order.size()), vis = VisibleFriends();
            const int h = std::max(30, th * vis / total), y = track.top + (th - h) * g_friendScroll / std::max(1, total - vis);
            FillBox(dc, RECT{ track.left, y, track.right, y + h }, 0, kWhite, 120);
        }
        for (int k = 0; k < shown; ++k)
        {
            const int i = order[k + g_friendScroll];
            const Friend& f = g_friends[i];
            const RECT r = FriendRect(k);
            const bool focus = g_friendFocus == k;
            if (focus)
                FillBox(dc, r, 0, kWhite, 34);   // (light: the row's coloured statuses stay readable)
            BlendRect(dc, RECT{ r.left, r.bottom + 2, r.right, r.bottom + 3 }, kWhite, 30);
            Avatar(dc, RECT{ r.left + 14, r.top + 6, r.left + 48, r.top + 40 }, f.name, f.id);
            const Seen* seen = FriendSeen(f.id);
            SelectObject(dc, g_font.bold);
            PlainText(dc, f.name, RECT{ r.left + 62, r.top + 4, r.right - 220, r.top + 24 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kWhite);
            SelectObject(dc, g_font.normal);
            const int cy = r.top + 34;
            const bool lit = seen || f.online;
            FillBox(dc, RECT{ r.left + 62, cy - 4, r.left + 70, cy + 4 }, 0, seen ? RGB(80, 220, 130) : f.online ? RGB(90, 160, 240) : RGB(110, 100, 125), 255);
            const std::wstring where = seen ? T(L"Online on ", L"En ligne sur ") + seen->server
                                            : !f.status.empty() ? L"Discord : " + f.status
                                                                : std::wstring(T(L"Offline (or on a server you do not know)", L"Hors ligne (ou sur un serveur inconnu)"));
            PlainText(dc, where, RECT{ r.left + 78, r.top + 24, r.right - 220, r.bottom - 2 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
                      seen ? RGB(150, 230, 180) : lit ? RGB(160, 200, 245) : kMuted);
            // Join (online) and remove.
            const RECT rm{ r.right - 44, r.top + 8, r.right - 14, r.bottom - 8 };
            if (!f.discord)   // Discord's own friends are removed on Discord
            {
                g_friendRemove[i] = rm;
                const bool rmHot = PtInRect(&rm, g_mouse) != 0;
                FillBox(dc, rm, 0, rmHot ? RGB(200, 60, 90) : kWhite, static_cast<BYTE>(rmHot ? 200 : 14));
                SelectObject(dc, g_font.icon);
                PlainText(dc, L"\xE711", rm, DT_CENTER | DT_VCENTER | DT_SINGLELINE, rmHot ? kWhite : kMuted);
            }
            if ((seen && !seen->address.empty()) || !f.server.empty())
            {
                const RECT join{ r.right - 170, r.top + 8, r.right - 54, r.bottom - 8 };
                g_friendJoin[i] = join;
                const bool hot = PtInRect(&join, g_mouse) != 0;
                Button(dc, join, T(L"JOIN", L"REJOINDRE"), g_font.bold, true, hot ? 1.0f : 0.0f, 0.0f);
            }
        }
        if (g_friends.empty())
        {
            SelectObject(dc, g_font.normal);
            RECT body{ g_serverList.left + 24, g_serverList.top + 64, g_serverList.right - 24, g_serverList.top + 160 };
            SetTextColor(dc, kMuted);
            DrawTextW(dc, T(L"No friend yet. In a server's lobby, click the + beside a player; or add a Discord id on the right.",
                            L"Aucun ami pour l'instant. Ajoutez un ID Discord à droite."),
                      -1, &body, DT_LEFT | DT_WORDBREAK);
        }
        // Side: add by Discord id, refresh, how it works.
        Panel(dc, g_side);
        Label(dc, T(L"Add a friend", L"Ajouter un ami"), RECT{ g_side.left + 20, g_side.top + 16, g_side.right - 20, g_side.top + 36 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, kSoftPink);
        Label(dc, T(L"Their Discord id", L"Son ID Discord"), RECT{ g_side.left + 20, g_friendField.top - 24, g_side.right - 20, g_friendField.top - 4 });
        const bool fieldFocus = g_friendFocus == std::min(static_cast<int>(g_friends.size()), VisibleFriends());
        Field(dc, g_friendField, fieldFocus);
        std::wstring text = g_friendInput.empty() && !fieldFocus ? std::wstring(L"123456789012345678") : g_friendInput;
        if (fieldFocus && (GetTickCount64() / 500) % 2 == 0)
            text += L"|";
        SelectObject(dc, g_font.normal);
        PlainText(dc, text, RECT{ g_friendField.left + 12, g_friendField.top, g_friendField.right - 8, g_friendField.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
                  g_friendInput.empty() && !fieldFocus ? kMuted : kWhite);
        const wchar_t* labels[2] = { T(L"ADD", L"AJOUTER"), T(L"REFRESH", L"ACTUALISER") };
        for (int b = 0; b < 2; ++b)
            Button(dc, g_friendButtons[b], labels[b], g_font.bold, b == 0, g_friendAnim[b].hover, g_friendAnim[b].press);
        RECT note{ g_side.left + 20, g_friendButtons[1].bottom + 20, g_side.right - 20, g_side.bottom - 14 };
        SelectObject(dc, g_font.normal);
        SetTextColor(dc, kMuted);
        DrawTextW(dc, T(L"Your friends are kept on this PC. You see where they play when their server is in your lists (public or recent).",
                        L"Vos amis sont enregistrés sur ce PC. Vous voyez où ils jouent quand leur serveur figure dans vos listes (publics ou récents)."),
                  -1, &note, DT_LEFT | DT_WORDBREAK);
    }

    // --- VI-MP: "Initialisation" (Discord sign-in before the menus) ---------------------------
    void PaintInit(HDC dc, const RECT& client)
    {
        const int cx = client.right / 2, cy = client.bottom / 2;
        DrawTitle(dc, L"VI-MP", cx, cy - 190);
        SelectObject(dc, g_font.play);
        ShadowText(dc, T(L"INITIALISATION", L"INITIALISATION"), RECT{ 0, cy - 82, client.right, cy - 36 }, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        BoxShape(dc, RECT{ cx - 40, cy - 30, cx + 40, cy - 26 }, 0, kPink, kPurple, 255, 255);
        std::wstring line;
        switch (g_initState)
        {
        case InitState::Checking: line = T(L"Checking your Discord account...", L"Vérification de votre compte Discord..."); break;
        case InitState::Browser: line = T(L"Sign in with Discord in your browser (Authorize), then come back here.", L"Connectez-vous avec Discord dans votre navigateur (Autoriser), puis revenez ici."); break;
        case InitState::Failed: line = g_initError; break;
        default: line = T(L"Signed in as ", L"Connecté en tant que ") + ShownDiscordName(); break;
        }
        SelectObject(dc, g_font.big);
        PlainText(dc, line, RECT{ 40, cy - 6, client.right - 40, cy + 26 }, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
                  g_initState == InitState::Failed ? RGB(255, 170, 190) : kWhite);
        SelectObject(dc, g_font.normal);
        PlainText(dc, T(L"VI-MP needs your Discord account: servers know who plays (no password, no bot, only your public profile).",
                        L"VI-MP nécessite votre compte Discord : les serveurs savent qui joue (aucun mot de passe, seulement votre profil public)."),
                  RECT{ 40, cy + 30, client.right - 40, cy + 56 }, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, kMuted);
        // Waiting: five squares lighting in turn. Failed: Try again / Quit.
        if (g_initState != InitState::Failed)
        {
            const int step = static_cast<int>((GetTickCount64() / 140) % 5);
            for (int i = 0; i < 5; ++i)
            {
                const RECT sq{ cx - 70 + i * 30, cy + 84, cx - 70 + i * 30 + 18, cy + 102 };
                if (i == step)
                    BoxShape(dc, sq, 0, kPink, kPurple, 255, 255);
                else
                    FillBox(dc, sq, 0, kWhite, 40);
            }
            g_initButtons[0] = g_initButtons[1] = RECT{};
            if (g_initState == InitState::Browser)
            {
                g_initButtons[0] = RECT{ cx - 150, cy + 130, cx + 150, cy + 172 };   // open the page again
                Button(dc, g_initButtons[0], T(L"OPEN DISCORD AGAIN", L"ROUVRIR DISCORD"), g_font.bold, false, g_initAnim[0].hover, g_initAnim[0].press);
            }
        }
        else
        {
            g_initButtons[0] = RECT{ cx - 230, cy + 84, cx - 10, cy + 144 };
            g_initButtons[1] = RECT{ cx + 10, cy + 84, cx + 230, cy + 144 };
            Button(dc, g_initButtons[0], T(L"TRY AGAIN", L"RÉESSAYER"), g_font.play, true, g_initAnim[0].hover, g_initAnim[0].press);
            Button(dc, g_initButtons[1], T(L"QUIT", L"QUITTER"), g_font.play, false, g_initAnim[1].hover, g_initAnim[1].press);
        }
    }

