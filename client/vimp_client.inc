// VI-MP client: server browser, lobby, networking with Launch Server, Discord login.
// Included by VI Launcher's launcher.cpp inside its anonymous namespace (it uses its
// drawing, input and settings helpers). Part of VI-MP (GPL-3.0-or-later).

    // --- VI-MP: server browser ----------------------------------------------------------
    struct ServerRow
    {
        std::wstring name, address, mode;
        int players = 0, maxPlayers = 0;
        std::atomic<int> ping{ -2 };   // -2 not measured yet, -1 unreachable, else ms
        ServerRow() = default;
        ServerRow(const ServerRow& o) : name(o.name), address(o.address), mode(o.mode), players(o.players), maxPlayers(o.maxPlayers), ping(o.ping.load()) {}
    };
    std::vector<ServerRow> g_servers;
    std::wstring g_address;            // Direct connect
    RECT g_serverList{}, g_side{}, g_addressBox{}, g_buttons[5]{}, g_lobbyButtons[2]{}, g_chatBox{};
    Anim g_lobbyAnim[2];
    int g_lobbyFocus = 0;              // 0 Play, 1 Leave
    Anim g_serverAnim[10], g_buttonAnim[5];
    int g_mpFocus = 0;                 // 0..n-1 servers, n address, n+1.. buttons
    int g_selected = -1;
    constexpr int kServerRowH = 44, kMaxServers = 8;
    SOCKET g_listen = INVALID_SOCKET;

    fs::path ServersJson() { return ExeDirectory() / L"servers.json"; }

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

    void LoadServers()
    {
        g_servers.clear();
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
        for (auto at = text.find('{', list == std::string::npos ? 0 : list); at != std::string::npos && g_servers.size() < kMaxServers; at = text.find('{', at + 1))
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
                g_servers.push_back(row);
            at = end;
        }
    }

    int TcpPing(const std::wstring& address)
    {
        const auto colon = address.rfind(L':');
        if (colon == std::wstring::npos)
            return -1;
        const std::string host = Narrow(address.substr(0, colon)), port = Narrow(address.substr(colon + 1));
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res)
            return -1;
        int result = -1;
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
            timeval tv{ 1, 0 };
            if (select(0, nullptr, &w, &e, &tv) > 0 && FD_ISSET(s, &w))
                result = static_cast<int>(GetTickCount64() - t0);
            closesocket(s);
        }
        freeaddrinfo(res);
        return result;
    }

    void RefreshPings()
    {
        LoadServers();
        for (std::size_t i = 0; i < g_servers.size(); ++i)
            CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
            {
                auto* job = static_cast<std::pair<std::size_t, std::wstring>*>(p);
                const int ms = TcpPing(job->second);
                PostMessageW(g_main, kPingDone, job->first, static_cast<LPARAM>(ms));
                delete job;
                return 0;
            }, new std::pair<std::size_t, std::wstring>(i, g_servers[i].address), 0, nullptr);
    }

    // The multiplayer layer (placeholder): a log, and for Host a TCP listener on 7777.
    void LayerLog(const std::wstring& text)
    {
        std::error_code ec;
        fs::create_directories(g_content / L"logs", ec);
        std::ofstream out(g_content / L"logs" / L"vi-mp.log", std::ios::app);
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
    std::wstring g_lobbyName, g_lobbyMotd, g_netStatus, g_chatInput, g_discordName;
    std::string g_authUrl, g_authNonce;   // from the server's NEEDAUTH
    std::vector<std::wstring> g_lobbyPlayers, g_chat;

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
            NetSend(L"HELLO\t1\t" + g_playerName + (password.empty() ? L"" : L"\t" + password));
            std::string buffer;
            char chunk[2048];
            for (int n; (n = recv(s, chunk, sizeof(chunk), 0)) > 0;)
            {
                buffer.append(chunk, n);
                for (auto nl = buffer.find('\n'); nl != std::string::npos; nl = buffer.find('\n'))
                {
                    std::string line = buffer.substr(0, nl);
                    buffer.erase(0, nl + 1);
                    if (!line.empty() && line.back() == '\r')
                        line.pop_back();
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

    // A POST of a form to an http(s) URL; returns the body ("" on failure).
    std::string PostForm(const std::string& url, const std::string& form)
    {
        std::string result;
        const std::wstring wurl = Widen(url);
        URL_COMPONENTS u{ sizeof(u) };
        wchar_t host[256] = {}, path[1024] = {};
        u.lpszHostName = host;
        u.dwHostNameLength = 256;
        u.lpszUrlPath = path;
        u.dwUrlPathLength = 1024;
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &u))
            return result;
        HINTERNET session = WinHttpOpen(L"VI-MP", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session)
            return result;
        WinHttpSetTimeouts(session, 8000, 8000, 15000, 15000);
        if (HINTERNET conn = WinHttpConnect(session, host, u.nPort, 0))
        {
            if (HINTERNET req = WinHttpOpenRequest(conn, L"POST", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                   u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0))
            {
                if (WinHttpSendRequest(req, L"Content-Type: application/x-www-form-urlencoded\r\n", static_cast<DWORD>(-1), const_cast<char*>(form.data()),
                                       static_cast<DWORD>(form.size()), static_cast<DWORD>(form.size()), 0) &&
                    WinHttpReceiveResponse(req, nullptr))
                {
                    char buf[4096];
                    DWORD read = 0;
                    while (result.size() < 16 * 1024 && WinHttpReadData(req, buf, sizeof(buf), &read) && read)
                        result.append(buf, read);
                }
                WinHttpCloseHandle(req);
            }
            WinHttpCloseHandle(conn);
        }
        WinHttpCloseHandle(session);
        return result;
    }

    // The Discord code to the central auth service for a ticket (TICKET or LOGINFAILED line).
    void AskTicket(const std::string& code)
    {
        auto* job = new std::string("code=" + code + "&nonce=" + g_authNonce + "\n" + g_authUrl);
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            const std::string j = *static_cast<std::string*>(p);
            delete static_cast<std::string*>(p);
            const auto nl = j.find('\n');
            const std::string r = PostForm(j.substr(nl + 1) + "/ticket", j.substr(0, nl));
            PostLine(r.rfind("OK\t", 0) == 0 ? "TICKET\t" + r.substr(3) : "LOGINFAILED\t" + (r.empty() ? std::string("auth") : r.substr(r.find('\t') + 1)));
            return 0;
        }, job, 0, nullptr);
    }

    // Discord sign-in: the browser, then the code caught on 127.0.0.1:53134 (LOGINCODE line).
    void DiscordLogin(const std::wstring& clientId, const std::wstring& redirect)
    {
        auto* job = new std::wstring(redirect);
        SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(53134);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(listener, 1) != 0)
        {
            if (listener != INVALID_SOCKET)
                closesocket(listener);
            delete job;
            g_netStatus = T(L"Discord sign-in: port 53134 is busy.", L"Connexion Discord : le port 53134 est occupé.");
            return;
        }
        std::wstring encoded;
        for (wchar_t ch : redirect)
        {
            if (iswalnum(ch) || ch == L'-' || ch == L'_' || ch == L'.' || ch == L'~')
                encoded += ch;
            else
            {
                wchar_t hex[4];
                swprintf_s(hex, L"%%%02X", static_cast<unsigned>(ch) & 0xFF);
                encoded += hex;
            }
        }
        const std::wstring url = L"https://discord.com/oauth2/authorize?client_id=" + clientId + L"&response_type=code&scope=identify&redirect_uri=" + encoded;
        // Full screen, VI-MP steps aside (minimized) so the browser shows; it comes back after.
        if (g_full)
            ShowWindow(g_main, SW_MINIMIZE);
        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        g_netStatus = T(L"Sign in with Discord in your browser...", L"Connecte-toi avec Discord dans ton navigateur...");
        static SOCKET s_listener;
        s_listener = listener;
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            delete static_cast<std::wstring*>(p);
            const SOCKET l = s_listener;
            fd_set set;
            FD_ZERO(&set);
            FD_SET(l, &set);
            timeval tv{ 180, 0 };
            std::string code;
            if (select(0, &set, nullptr, nullptr, &tv) > 0)
            {
                SOCKET c = accept(l, nullptr, nullptr);
                char buf[4096] = {};
                const int n = c == INVALID_SOCKET ? 0 : recv(c, buf, sizeof(buf) - 1, 0);
                const std::string req(buf, n > 0 ? n : 0);
                if (const auto at = req.find("code="); at != std::string::npos)
                    code = req.substr(at + 5, req.find_first_of("& \r\n", at + 5) - at - 5);
                const std::string page = code.empty() ? "Sign-in cancelled. / Connexion annulée." : "VI-MP: you are signed in, you can close this tab. / Tu es connecté, tu peux fermer cet onglet.";
                const std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nConnection: close\r\nContent-Length: " +
                                          std::to_string(page.size()) + "\r\n\r\n" + page;
                if (c != INVALID_SOCKET)
                {
                    send(c, reply.data(), static_cast<int>(reply.size()), 0);
                    closesocket(c);
                }
            }
            closesocket(l);
            PostLine(code.empty() ? "LOGINFAILED" : "LOGINCODE\t" + code);
            return 0;
        }, job, 0, nullptr);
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

    int ServerCount() { return static_cast<int>(g_servers.size()); }
    const wchar_t* ButtonText(int b)
    {
        switch (b)
        {
        case 0: return T(L"JOIN", L"REJOINDRE");
        case 1: return T(L"HOST", L"HÉBERGER");
        case 2: return T(L"REFRESH", L"ACTUALISER");
        case 3: return T(L"SETTINGS", L"PARAMÈTRES");
        default: return T(L"BACK", L"RETOUR");
        }
    }

    RECT ServerRect(int i)
    {
        const int y = g_serverList.top + 60 + i * kServerRowH;
        return RECT{ g_serverList.left + 10, y, g_serverList.right - 10, y + kServerRowH - 6 };
    }

    void PaintBrowser(HDC dc)
    {
        // Server list.
        BlendRect(dc, g_serverList, RGB(16, 8, 24), 130);
        SelectObject(dc, g_font.big);
        ShadowText(dc, T(L"SERVERS", L"SERVEURS"), RECT{ g_serverList.left + 24, g_serverList.top + 14, g_serverList.right, g_serverList.top + 46 },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE, kPink);
        const int cName = g_serverList.left + 24, cPlayers = g_serverList.right - 330, cPing = g_serverList.right - 210, cMode = g_serverList.right - 120;
        SelectObject(dc, g_font.tiny);
        const int hy = g_serverList.top + 34;
        ShadowText(dc, T(L"Players", L"Joueurs"), RECT{ cPlayers, hy, cPing, hy + 24 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(200, 180, 215));
        ShadowText(dc, L"Ping", RECT{ cPing, hy, cMode, hy + 24 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(200, 180, 215));
        ShadowText(dc, L"Mode", RECT{ cMode, hy, g_serverList.right - 10, hy + 24 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(200, 180, 215));
        for (int i = 0; i < ServerCount(); ++i)
        {
            const ServerRow& s = g_servers[i];
            const RECT r = ServerRect(i);
            const float a = g_serverAnim[i].hover;
            BlendRect(dc, r, RGB(40, 24, 56), 120);
            if (i == g_selected)
                BlendRect(dc, r, kPink, 90);
            if (a > 0.01f)
            {
                BlendGradient(dc, r, kPink, kPurple, static_cast<BYTE>(220 * a), static_cast<BYTE>(70 * a), 0.9f);
                Outline(dc, r, kWhite, static_cast<BYTE>(255 * a), 2);
            }
            SelectObject(dc, g_font.bold);
            ShadowText(dc, s.name, RECT{ cName, r.top, cPlayers - 10, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            SelectObject(dc, g_font.normal);
            ShadowText(dc, std::to_wstring(s.players) + L" / " + std::to_wstring(s.maxPlayers), RECT{ cPlayers, r.top, cPing, r.bottom },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            const int ping = s.ping.load();
            ShadowText(dc, ping == -2 ? L"..." : (ping < 0 ? L"\x2014" : std::to_wstring(ping) + L" ms"), RECT{ cPing, r.top, cMode, r.bottom },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            ShadowText(dc, s.mode, RECT{ cMode, r.top, r.right - 6, r.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        if (g_servers.empty())
        {
            SelectObject(dc, g_font.normal);
            ShadowText(dc, T(L"No server yet: Host starts yours, or type an address in Direct connect.", L"Pas encore de serveur : Héberger lance le tien, ou tape une adresse dans Connexion directe."),
                       ServerRect(0), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        // Under the list: what VI-MP is for now.
        {
            const int top = ServerRect(std::max(1, ServerCount())).top + 20;
            RECT note{ g_serverList.left + 24, top, g_serverList.right - 24, g_serverList.bottom - 20 };
            BlendRect(dc, RECT{ note.left, note.top, note.left + 4, note.top + 110 }, kPink, 255);
            note.left += 18;
            SelectObject(dc, g_font.big);
            ShadowText(dc, T(L"VI-MP is in development", L"VI-MP est en développement"), RECT{ note.left, note.top, note.right, note.top + 30 },
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, g_font.normal);
            RECT body{ note.left, note.top + 38, note.right, note.bottom };
            SetTextColor(dc, RGB(238, 230, 245));
            DrawTextW(dc, T(L"Join and Host already start the game. Playing together (other players in your world) is not there yet: it will come with the next updates.",
                            L"Rejoindre et Héberger lancent déjà le jeu. Jouer ensemble (voir les autres joueurs dans ton monde) n'est pas encore là : ça arrivera avec les prochaines mises à jour."),
                      -1, &body, DT_LEFT | DT_WORDBREAK);
        }
        // Side: player, direct connect, buttons.
        BlendRect(dc, g_side, RGB(16, 8, 24), 130);
        SelectObject(dc, g_font.tiny);
        ShadowText(dc, T(L"PLAYER", L"JOUEUR"), RECT{ g_side.left + 22, g_side.top + 14, g_side.right, g_side.top + 34 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(255, 120, 190));
        SelectObject(dc, g_font.big);
        ShadowText(dc, g_playerName, RECT{ g_side.left + 22, g_side.top + 34, g_side.right - 20, g_side.top + 68 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, g_font.tiny);
        ShadowText(dc, T(L"DIRECT CONNECT", L"CONNEXION DIRECTE"), RECT{ g_side.left + 22, g_addressBox.top - 24, g_side.right, g_addressBox.top - 4 },
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE, RGB(255, 120, 190));
        const bool addrFocus = g_mpFocus == ServerCount();
        BlendRect(dc, g_addressBox, kWhite, static_cast<BYTE>(addrFocus ? 70 : 40));
        Outline(dc, g_addressBox, kWhite, static_cast<BYTE>(addrFocus ? 230 : 90), addrFocus ? 2 : 1);
        std::wstring addr = g_address.empty() && !addrFocus ? T(L"host:port", L"hôte:port") : g_address;
        if (addrFocus && (GetTickCount64() / 500) % 2 == 0)
            addr += L"|";
        SelectObject(dc, g_font.normal);
        ShadowText(dc, addr, RECT{ g_addressBox.left + 12, g_addressBox.top, g_addressBox.right - 8, g_addressBox.bottom }, DT_LEFT | DT_VCENTER | DT_SINGLELINE,
                   g_address.empty() && !addrFocus ? RGB(190, 175, 205) : kWhite);
        for (int b = 0; b < 5; ++b)
        {
            const Anim& a = g_buttonAnim[b];
            const int grow = static_cast<int>(a.hover * 3.0f - a.press * 3.0f);
            const RECT r{ g_buttons[b].left - grow, g_buttons[b].top - grow, g_buttons[b].right + grow, g_buttons[b].bottom + grow };
            if (b == 0)
                BlendGradient(dc, r, kPink, kPurple, static_cast<BYTE>(200 + 55 * a.hover), static_cast<BYTE>(150 + 60 * a.hover));
            else
            {
                BlendRect(dc, r, RGB(40, 24, 56), 170);
                if (a.hover > 0.01f)
                    BlendGradient(dc, r, kPink, kPurple, static_cast<BYTE>(200 * a.hover), static_cast<BYTE>(60 * a.hover), 0.9f);
            }
            if (a.press > 0.01f)
                BlendRect(dc, r, RGB(0, 0, 0), static_cast<BYTE>(80 * a.press));
            if (a.hover > 0.01f)
                Outline(dc, r, kWhite, static_cast<BYTE>(255 * a.hover), 3);
            SelectObject(dc, b == 0 ? g_font.play : g_font.bold);
            ShadowText(dc, ButtonText(b), r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

