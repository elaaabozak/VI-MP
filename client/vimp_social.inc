// VI-MP and Discord's Social SDK (discord_partner_sdk.dll, from Discord's developer portal; built in only
// when the SDK is in assets\DiscordSocialSdk-*\, see CMakeLists.txt: VIMP_SOCIAL_SDK).
//
// Once VI-MP's own sign-in has said who the player is (DISCORDOK), the SDK is linked to the same Discord
// account (once: Discord's page asks; then a refresh token kept on this PC, encrypted for this Windows
// user, Content\data\vimp-social.bin). It gives:
//   - the player's Discord friends (in Friends, beside the ones added by hand, with their Discord status),
//   - Rich Presence ("VI-MP | server | players" on the player's Discord profile),
//   - the global chat: every VI-MP player in one Discord lobby ("vimp-global"), its messages kept here.
// Everything runs on the window's thread: SocialTick() (the animation timer) runs the SDK's callbacks.
// Part of VI-MP (GPL-3.0-or-later). The SDK itself is Discord's (its terms; License-Notices.txt).

namespace social
{
    std::unique_ptr<discordpp::Client> g_client;
    bool g_ready = false;              // connected and signed in
    bool g_started = false;
    std::wstring g_state;              // a line for Settings / the profile (what the link is doing)
    uint64_t g_globalLobby = 0;

    struct ChatLine { std::wstring author; std::wstring text; bool fromDiscord; };
    std::deque<ChatLine> g_chat;       // the global chat, the last 200 lines
    bool g_chatChanged = false;


    constexpr uint64_t kAppId = 1580396550281240709ull;

    fs::path TokenFile() { return g_content / L"data" / L"vimp-social.bin"; }

    void SaveRefresh(const std::string& token)
    {
        DATA_BLOB in{ static_cast<DWORD>(token.size()), reinterpret_cast<BYTE*>(const_cast<char*>(token.data())) }, out{};
        if (!CryptProtectData(&in, L"VI-MP social", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
            return;
        std::error_code ec;
        fs::create_directories(TokenFile().parent_path(), ec);
        std::ofstream(TokenFile(), std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(out.pbData), out.cbData);
        LocalFree(out.pbData);
    }

    std::string LoadRefresh()
    {
        std::ifstream f(TokenFile(), std::ios::binary);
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

    void Log(const std::wstring& text) { LayerLog(L"discord sdk: " + text); }

    void Redraw()
    {
        if (g_main)
            InvalidateRect(g_main, nullptr, FALSE);
    }

    std::wstring StatusWord(discordpp::StatusType s)
    {
        switch (s)
        {
        case discordpp::StatusType::Online: return T(L"Online", L"En ligne");
        case discordpp::StatusType::Idle: return T(L"Away", L"Absent");
        case discordpp::StatusType::Dnd: return T(L"Do not disturb", L"Ne pas déranger");
        default: return T(L"Offline", L"Hors ligne");
        }
    }

    // The Discord friends, put in Friends' list (not saved: Discord keeps them) beside the ones added by hand.
    void ReadFriends()
    {
        if (!g_client)
            return;
        g_friends.erase(std::remove_if(g_friends.begin(), g_friends.end(), [](const Friend& f) { return f.discord; }), g_friends.end());
        for (const discordpp::RelationshipHandle& r : g_client->GetRelationships())
        {
            if (r.DiscordRelationshipType() != discordpp::RelationshipType::Friend)
                continue;
            const std::optional<discordpp::UserHandle> u = r.User();
            if (!u)
                continue;
            const std::string id = std::to_string(u->Id());
            std::wstring status = StatusWord(u->Status());
            std::wstring server;   // a VI-MP server they play on (their party: "vimp:<address>")
            if (const std::optional<discordpp::Activity> a = u->GameActivity())
            {
                status += L"  \x2022  " + Widen(a->Name() + (a->Details() ? " - " + *a->Details() : std::string()) + (a->State() ? " | " + *a->State() : std::string()));
                if (const std::optional<discordpp::ActivityParty> p = a->Party(); p && p->Id().rfind("vimp:", 0) == 0)
                    server = Widen(p->Id().substr(5));
            }
            const auto mine = std::find_if(g_friends.begin(), g_friends.end(), [&](const Friend& f) { return f.id == id; });
            if (mine != g_friends.end())
            {
                mine->status = status;   // added by hand too: keeps its place, gains the Discord status
                mine->server = server;
                continue;
            }
            Friend f{ id, Widen(u->DisplayName()), u->Avatar().value_or(std::string()) };
            f.discord = true;
            f.online = u->Status() != discordpp::StatusType::Offline;
            f.status = status;
            f.server = server;
            g_friends.push_back(std::move(f));
            FetchAvatar(id, u->Avatar().value_or(std::string()));
        }
        Redraw();
    }

    void AddChat(const std::wstring& author, const std::wstring& text, bool fromDiscord)
    {
        g_chat.push_back({ author, text, fromDiscord });
        while (g_chat.size() > 200)
            g_chat.pop_front();
        g_chatChanged = true;
        Redraw();
    }

    // "VI-MP | <server> | <n> players" (or "In the menus") on the player's Discord profile.
    // The Rich Presence picture: the key of the art asset uploaded in the Discord app.
    constexpr const char* kLargeImage =
        "cwuxhueakngsjp8kahd3w9ojew6pebamdkeqpjdrt5bs9ucqdsqap1xosea2jekzuyjpydyu3sxmjpaoa7hghjpmlkhqtdwewf_fcavxktjhgbfs2lreslfvrjyggauqhngbz0eibgyse1gkprhtzxma8akxxfc90wx09xvugkyl8aen-4s6qxbncbdk-zd6";

    void Presence(const std::wstring& server, int players, int maxPlayers)
    {
        if (!g_ready)
            return;
        discordpp::Activity a;
        a.SetType(discordpp::ActivityTypes::Playing);
        a.SetName("VI-MP");
        if (server.empty())
            a.SetDetails(Narrow(T(L"In the menus", L"Dans les menus")));
        else
        {
            a.SetDetails(Narrow(server));
            a.SetState(Narrow(T(L"On a server", L"Sur un serveur")));
            // The party: "(players of slots)" on Discord; its id and join secret carry the server's
            // address, so friends join from Discord ("Join") or from VI-MP's friend list.
            discordpp::ActivityParty party;
            const std::string address = Narrow(g_mpServer);
            const bool reachable = !address.empty() && address.rfind("127.", 0) != 0 && address.rfind("localhost", 0) != 0;
            party.SetId("vimp:" + (reachable ? address : std::string("local")));
            party.SetCurrentSize(std::max(1, players));
            party.SetMaxSize(std::max(std::max(1, players), maxPlayers > 0 ? maxPlayers : 32));
            party.SetPrivacy(discordpp::ActivityPartyPrivacy::Public);
            a.SetParty(party);
            if (reachable)
            {
                discordpp::ActivitySecrets secrets;
                secrets.SetJoin("vimp:" + address);
                a.SetSecrets(secrets);
            }
        }
        // VI-MP's picture (the art asset uploaded in the Discord app: Rich Presence > Art Assets).
        discordpp::ActivityAssets assets;
        assets.SetLargeImage(std::string(kLargeImage));
        assets.SetLargeText(std::string("VI-MP"));
        a.SetAssets(assets);
        discordpp::ActivityTimestamps t;
        t.SetStart(static_cast<uint64_t>(time(nullptr)) * 1000);
        a.SetTimestamps(t);
        g_client->UpdateRichPresence(std::move(a), [](discordpp::ClientResult r) {
            if (!r.Successful())
                Log(L"rich presence refused: " + Widen(r.Error()));
        });
    }

    void JoinGlobalChat()
    {
        g_client->CreateOrJoinLobby("vimp-global-chat-v1", [](discordpp::ClientResult r, uint64_t lobby) {
            if (!r.Successful())
            {
                Log(L"global chat lobby refused: " + Widen(r.Error()));
                return;
            }
            g_globalLobby = lobby;
            Log(L"in the global chat");
            g_client->GetLobbyMessagesWithLimit(lobby, 50, [](discordpp::ClientResult r2, std::vector<discordpp::MessageHandle> messages) {
                if (!r2.Successful())
                    return;
                for (auto it = messages.rbegin(); it != messages.rend(); ++it)
                {
                    const std::optional<discordpp::UserHandle> a = it->Author();
                    AddChat(a ? Widen(a->DisplayName()) : L"?", Widen(it->Content()), !it->SentFromGame());
                }
            });
        });
    }

    void OnReady()
    {
        g_ready = true;
        g_state = T(L"Linked: friends, chat and Rich Presence", L"Lié : amis, chat et Rich Presence");
        Log(L"ready");
        ReadFriends();
        Presence(L"", 0, 0);
        JoinGlobalChat();
    }

    // The token in hand: given to the client, which then connects.
    void UseToken(const std::string& access, const std::string& refresh)
    {
        if (!refresh.empty())
            SaveRefresh(refresh);
        // Back from the browser: VI-MP in front again, as it was.
        if (g_main && IsIconic(g_main) && !FindGamePid())
        {
            ShowWindow(g_main, SW_RESTORE);
            ApplyMpDisplay(g_main);
            SetForegroundWindow(g_main);
        }
        g_client->UpdateToken(discordpp::AuthorizationTokenType::Bearer, access, [](discordpp::ClientResult r) {
            if (r.Successful())
                g_client->Connect();
            else
                Log(L"token refused: " + Widen(r.Error()));
        });
    }

    // First link on this PC: Discord's page asks the player once.
    void Authorize()
    {
        // Never while the game runs (it covers the browser): asked again at the next start of VI-MP.
        if (FindGamePid())
        {
            Log(L"authorize: later (the game is running)");
            return;
        }
        // VI-MP steps aside (full screen, above everything) so that the browser's Discord page shows.
        if (g_main)
        {
            SetWindowPos(g_main, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            ShowWindow(g_main, SW_MINIMIZE);
        }
        g_state = T(L"Waiting for Discord's page...", L"En attente de la page Discord...");
        auto verifier = std::make_shared<discordpp::AuthorizationCodeVerifier>(g_client->CreateAuthorizationCodeVerifier());
        discordpp::AuthorizationArgs args;
        args.SetClientId(kAppId);
        args.SetScopes(discordpp::Client::GetDefaultCommunicationScopes());
        args.SetCodeChallenge(verifier->Challenge());
        g_client->Authorize(args, [verifier](discordpp::ClientResult r, std::string code, std::string redirect) {
            if (!r.Successful())
            {
                g_state = T(L"Not linked (Discord's page was closed)", L"Non lié (page Discord fermée)");
                Log(L"authorize: " + Widen(r.Error()));
                Redraw();
                return;
            }
            g_client->GetToken(kAppId, code, verifier->Verifier(), redirect,
                               [](discordpp::ClientResult r2, std::string access, std::string refresh, discordpp::AuthorizationTokenType, int32_t,
                                  std::string) {
                                   if (!r2.Successful())
                                   {
                                       // Most often: "Public Client" is off in the app's OAuth2 settings.
                                       g_state = T(L"Not linked (Discord refused the token)", L"Non lié (Discord a refusé le jeton)");
                                       Log(L"get token: " + Widen(r2.Error()) + L" " + Widen(r2.ResponseBody()));
                                       Redraw();
                                       return;
                                   }
                                   UseToken(access, refresh);
                               });
        });
    }

    // After VI-MP's sign-in (DISCORDOK): the kept link refreshed, else Discord's page once.
    void Start()
    {
        if (g_started)
            return;
        g_started = true;
        g_client = std::make_unique<discordpp::Client>();
        g_client->SetApplicationId(kAppId);
        // "Join" on a friend's VI-MP activity in Discord: its secret is "vimp:<address>"; VI-MP joins it.
        g_client->SetActivityJoinCallback([](std::string secret) {
            if (secret.rfind("vimp:", 0) == 0 && secret.size() > 5)
            {
                g_pendingJoin = Widen(secret.substr(5));
                Log(L"join from Discord: " + g_pendingJoin);
            }
        });
        g_client->AddLogCallback([](std::string message, discordpp::LoggingSeverity severity) {
            if (severity >= discordpp::LoggingSeverity::Warning)
                Log(Widen(message));
        }, discordpp::LoggingSeverity::Warning);
        g_client->SetStatusChangedCallback([](discordpp::Client::Status status, discordpp::Client::Error, int32_t) {
            if (status == discordpp::Client::Status::Ready)
                OnReady();
            else if (status == discordpp::Client::Status::Disconnected)
                g_ready = false;
        });
        g_client->SetRelationshipGroupsUpdatedCallback([](uint64_t) { ReadFriends(); });
        g_client->SetMessageCreatedCallback([](uint64_t id) {
            const std::optional<discordpp::MessageHandle> m = g_client->GetMessageHandle(id);
            if (!m || !m->Lobby() || m->Lobby()->Id() != g_globalLobby)
                return;
            const std::optional<discordpp::UserHandle> a = m->Author();
            AddChat(a ? Widen(a->DisplayName()) : L"?", Widen(m->Content()), !m->SentFromGame());
        });
        const std::string refresh = LoadRefresh();
        if (refresh.empty())
        {
            Authorize();
            return;
        }
        g_state = T(L"Linking...", L"Liaison...");
        g_client->RefreshToken(kAppId, refresh,
                               [](discordpp::ClientResult r, std::string access, std::string refresh2, discordpp::AuthorizationTokenType, int32_t,
                                  std::string) {
                                   if (r.Successful())
                                       UseToken(access, refresh2);
                                   else
                                   {
                                       Log(L"refresh refused, asking again: " + Widen(r.Error()));
                                       std::error_code ec;
                                       fs::remove(TokenFile(), ec);
                                       Authorize();
                                   }
                               });
    }

    bool SendChat(const std::wstring& text)
    {
        if (!g_ready || !g_globalLobby || text.empty())
            return false;
        g_client->SendLobbyMessage(g_globalLobby, Narrow(text), [](discordpp::ClientResult r, uint64_t) {
            if (!r.Successful())
                AddChat(L"VI-MP", T(L"Message not sent: ", L"Message non envoyé : ") + Widen(r.Error()), false);
        });
        return true;
    }

    // From the animation timer.
    void Tick() { discordpp::RunCallbacks(); }
}
