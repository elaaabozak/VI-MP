// VI-MP's in-game mod (VI-MP.asi), on ScriptHookVI (../shvi). Loaded only by VI-MP Game.exe.
//
// Step 1: checks that the hook works under VI-SP. Every 5 seconds it writes the local player's
// position, heading and health to Content\bin\mp\mods\ScriptHookVI\ScriptHookVI.log ("[mod] VI-MP: ...").
//
// Step 3 (walking sync): when VI-MP started the game from a server's lobby, it passes
//   VI_MP_SERVER  = host:port of that server       VI_MP_SESSION = our session token (SESSION)
// This mod then opens its own TCP connection to the server ("GAME <token>"), sends the local
// player's state 20 times a second ("POS x y z heading speed") and receives the other players'
// ("POS id name x y z heading speed", "GONE id"). The network runs on its own thread; the script
// fiber only reads and writes a shared state under a lock, so the game never waits on the network.
//
// Others are kept in a small buffer and shown 100 ms in the past, interpolated (vimp's design), as
// peds of the game made with _CREATE_PED_OUTFIT_VARIANT (a random everyday character, the same for
// one player, unless ped_model= is set in mods\VI-MP\VI-MP.ini; draw_peds=0 there turns drawing off). They are also logged every 5 seconds
// (name, position, distance). They walk, run and sprint with the game's own animations (motion=glide
// in VI-MP.ini places them every frame instead). Not yet: cars, jumps, weapons, clothes.
// The way the game's ped spawn is asked (the script's ped task token, the task pinned until done, the
// spawned ped read from the finished task) follows VISE by letilav0 (MIT; see THIRD-PARTY.txt), for the
// game build whose handlers it verified; on any other build the copies are not drawn.
// Part of VI-MP (GPL-3.0-or-later).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <algorithm>
#include <cwctype>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "main.h"
#include <intrin.h>

#pragma comment(lib, "ws2_32.lib")

namespace
{
    // --- Natives ---------------------------------------------------------------------------------
    // Hashes of build 1.0.2.1 (b99f876b74d4a77f). Native hashes are facts of the game; these were
    // identified by other projects (credited in THIRD-PARTY.txt): VIMenu's native tables (argument slot
    // counts too), ReVIved-MP's ScriptHookVI study, nanoeray's ScriptHookVI. A line NAME=<hex> in
    // mods\ScriptHookVI\natives.ini overrides any of them without rebuilding.
    struct Native { const char* name; UINT64 fallback; UINT64 hash; };
    Native g_nat[] = {
        { "PLAYER_PED_ID",                        0x6471F11FF69D8A77ull, 0 },   // () -> Entity
        { "GET_ENTITY_COORDS",                    0x6C660BB25792A0F9ull, 0 },   // (Entity, bool) -> Vector3
        { "GET_ENTITY_HEADING",                   0x91D0AAF83DCF226Aull, 0 },   // (Entity) -> float
        { "GET_ENTITY_HEALTH",                    0x158C3F087DC97878ull, 0 },   // (Entity) -> int
        { "GET_ENTITY_MODEL",                     0x6DEF2C9A2589560Cull, 0 },   // (Entity) -> u64 model
        { "REQUEST_MODEL",                        0x9DB903CF05D701C5ull, 0 },   // (model, 0)
        { "HAS_MODEL_LOADED",                     0x622A2E49ED7C4747ull, 0 },   // (model) -> bool
        { "_CREATE_PED_OUTFIT_VARIANT",           0x84FAC91ED5FE7B56ull, 0 },   // 14 cells incl. the script's ped task token -> async task
        { "DOES_ENTITY_EXIST",                    0xD1F0E9882BD42914ull, 0 },   // (Entity) -> bool
        { "DELETE_ENTITY",                        0x42E65B68B32C7387ull, 0 },   // (pointer to the 16-byte handle)
        { "SET_ENTITY_COORDS_NO_OFFSET",          0x53E25C7ADC65CCAEull, 0 },   // (Entity, Vector3, 4 more slots)
        { "SET_ENTITY_HEADING",                   0xBA3B9AE430D463F9ull, 0 },   // (Entity, float)
        { "SET_ENTITY_AS_MISSION_ENTITY",         0xF7D1A79123E63D77ull, 0 },   // (Entity, 1, 1)
        { "SET_ENTITY_INVINCIBLE",                0x3BD903475A3C78C9ull, 0 },   // (Entity, bool)
        { "SET_BLOCKING_OF_NON_TEMPORARY_EVENTS", 0x9268240B607556B2ull, 0 },   // (Entity, bool)
        { "SET_PED_KEEP_TASK",                    0xF043FD1068E2C789ull, 0 },   // (Entity, bool)
        { "TASK_GO_STRAIGHT_TO_COORD",            0xB0E190742894A84Bull, 0 },   // (Entity, 80-byte block as 10 slots)
        { "SET_ENTITY_VISIBLE",                   0x37B27ED0E86B4B03ull, 0 },   // (Entity, bool)
        { "SET_ENTITY_VISIBLE_REAL",              0x7CD027BC15860A21ull, 0 },   // (Entity, bool, bool)
        { "RESET_ENTITY_ALPHA",                   0xB88626548BB4610Bull, 0 },   // (Entity)
    };
    enum NativeId { PLAYER_PED_ID, GET_ENTITY_COORDS, GET_ENTITY_HEADING, GET_ENTITY_HEALTH, GET_ENTITY_MODEL, REQUEST_MODEL,
                    HAS_MODEL_LOADED, VI_CREATE_PED_ASYNC, DOES_ENTITY_EXIST, DELETE_ENTITY, SET_ENTITY_COORDS_NO_OFFSET,
                    SET_ENTITY_HEADING, SET_ENTITY_AS_MISSION_ENTITY, SET_ENTITY_INVINCIBLE, SET_BLOCKING_OF_NON_TEMPORARY_EVENTS,
                    SET_PED_KEEP_TASK, TASK_GO_STRAIGHT_TO_COORD, SET_ENTITY_VISIBLE, SET_ENTITY_VISIBLE_REAL, RESET_ENTITY_ALPHA, kNatives };
    static_assert(sizeof(g_nat) / sizeof(g_nat[0]) == kNatives, "one hash per NativeId");

    UINT64 N(NativeId id) { return g_nat[id].hash; }

    // The hash of each native: natives.ini first, else ours, kept only if this game's table has it.
    void LoadNatives()
    {
        for (Native& n : g_nat)
        {
            UINT64 h = shviNativeByName(n.name);
            if (!h && shviNativeExists(n.fallback))
                h = n.fallback;
            n.hash = h;
        }
    }

    bool CanDraw()
    {
        for (NativeId id : { GET_ENTITY_MODEL, REQUEST_MODEL, HAS_MODEL_LOADED, VI_CREATE_PED_ASYNC, DOES_ENTITY_EXIST, DELETE_ENTITY,
                             SET_ENTITY_COORDS_NO_OFFSET, SET_ENTITY_HEADING })
            if (!N(id))
                return false;
        return true;
    }

    // --- Settings: mods\VI-MP\VI-MP.ini ----------------------------------------------------------
    struct Settings
    {
        bool drawPeds = true;             // draw_peds=0: only log the others (no ped made in the game)
        UINT64 pedModel = 0;              // ped_model= (hex): the others' model; 0 = the same model as your character
        int delayMs = 100;                // interp_delay_ms=: how far in the past the others are shown
        bool walk = true;                 // motion=glide: placed every frame instead of walking
    } g_set;

    std::wstring ModDir()
    {
        std::wstring d = shviModsDir();
        d += L"\\VI-MP";
        CreateDirectoryW(d.c_str(), nullptr);
        return d;
    }

    void LoadSettings()
    {
        const std::wstring ini = ModDir() + L"\\VI-MP.ini";
        if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            WritePrivateProfileStringW(L"VI-MP", L"draw_peds", L"1", ini.c_str());
            WritePrivateProfileStringW(L"VI-MP", L"ped_model", L"0", ini.c_str());
            WritePrivateProfileStringW(L"VI-MP", L"interp_delay_ms", L"100", ini.c_str());
            WritePrivateProfileStringW(L"VI-MP", L"motion", L"walk", ini.c_str());
        }
        wchar_t motion[16] = {};
        GetPrivateProfileStringW(L"VI-MP", L"motion", L"walk", motion, 16, ini.c_str());
        g_set.walk = _wcsicmp(motion, L"glide") != 0;
        g_set.drawPeds = GetPrivateProfileIntW(L"VI-MP", L"draw_peds", 1, ini.c_str()) != 0;
        g_set.delayMs = static_cast<int>(GetPrivateProfileIntW(L"VI-MP", L"interp_delay_ms", 100, ini.c_str()));
        if (g_set.delayMs < 0 || g_set.delayMs > 1000)
            g_set.delayMs = 100;
        wchar_t model[32] = {};
        GetPrivateProfileStringW(L"VI-MP", L"ped_model", L"0", model, 32, ini.c_str());
        g_set.pedModel = _wcstoui64(model, nullptr, 16);
    }

    void Log(const char* fmt, ...)
    {
        char line[512];
        va_list a;
        va_start(a, fmt);
        vsnprintf(line, sizeof(line), fmt, a);
        va_end(a);
        shviLog(line);
    }

    // --- Shared state (network thread <-> script fiber) -------------------------------------------
    struct Snapshot { ULONGLONG at; float x, y, z, heading, speed; };
    struct Remote
    {
        std::string name;
        std::deque<Snapshot> snaps;   // arrival order, a second at most
        // The drawn copy (script fiber only): asked with _CREATE_PED_OUTFIT_VARIANT, whose task is kept
        // (pinned: strong handle) until the game has made the ped.
        Entity ped{};
        UINT64 model = 0, holder[4]{};
        UINT32 strong = 0;
        ULONGLONG modelAskedAt = 0;
        float blend = 0;              // the gait it was last told (0 standing, 1 walk, 2 run, 3 sprint)
        ULONGLONG nextTask = 0, offSince = 0;
        ULONGLONG taskSince = 0, retryAt = 0;
        bool gone = false;
    };

    std::mutex g_lock;
    std::map<int, Remote> g_remotes;   // by player id
    struct Local { bool valid = false; float x = 0, y = 0, z = 0, heading = 0, speed = 0; ULONGLONG seq = 0; } g_local;
    int g_myId = 0;
    // The admin menu (vimp_admin.inc): this player's role on the server (ROLE: 1 moderator, 2 admin),
    // the server's answers to show (ADMINMSG) and the menu's commands to send (ADMIN). Under g_lock.
    int g_serverRole = 0;
    std::deque<std::string> g_adminIn, g_adminOut;
    volatile bool g_stop = false;
    std::string g_server, g_session;

    std::vector<std::string> Split(const std::string& s)
    {
        std::vector<std::string> f;
        for (size_t from = 0;;)
        {
            const size_t t = s.find('\t', from);
            f.push_back(s.substr(from, t == std::string::npos ? std::string::npos : t - from));
            if (t == std::string::npos)
                break;
            from = t + 1;
        }
        return f;
    }

    void OnLine(const std::string& line)
    {
        const std::vector<std::string> f = Split(line);
        if (f[0] == "POS" && f.size() >= 8)
        {
            const int id = atoi(f[1].c_str());
            Snapshot s{ GetTickCount64(), (float)atof(f[3].c_str()), (float)atof(f[4].c_str()), (float)atof(f[5].c_str()),
                        (float)atof(f[6].c_str()), (float)atof(f[7].c_str()) };
            std::lock_guard<std::mutex> l(g_lock);
            Remote& r = g_remotes[id];
            if (r.snaps.empty())
                Log("VI-MP: %s is in the game (id %d)", f[2].c_str(), id);
            r.name = f[2];
            r.gone = false;
            r.snaps.push_back(s);
            while (r.snaps.size() > 30)
                r.snaps.pop_front();
        }
        else if (f[0] == "GONE" && f.size() >= 2)
        {
            std::lock_guard<std::mutex> l(g_lock);
            auto it = g_remotes.find(atoi(f[1].c_str()));
            if (it != g_remotes.end())
            {
                Log("VI-MP: %s left the game", it->second.name.c_str());
                it->second.gone = true;   // the fiber deletes its ped, then the entry
            }
        }
        else if (f[0] == "GAMEOK" && f.size() >= 2)
        {
            g_myId = atoi(f[1].c_str());
            Log("VI-MP: connected to %s as player %d", g_server.c_str(), g_myId);
        }
        else if (f[0] == "ROLE" && f.size() >= 2)
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_serverRole = f[1] == "admin" ? 2 : f[1] == "moderator" ? 1 : 0;
            Log("VI-MP: you are %s on this server: F1 opens the admin menu", f[1].c_str());
        }
        else if (f[0] == "ADMINMSG" && f.size() >= 2)
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_adminIn.push_back(f[1]);
        }
        else if (f[0] == "KICK")
        {
            // Kicked or banned by the server: the game closes with the reason (as leaving the server would).
            const std::string why = f.size() >= 2 && !f[1].empty() ? f[1] : "Kicked by the server.";
            Log("VI-MP: kicked by the server: %s", why.c_str());
            g_stop = true;
            const std::wstring text = L"VI-MP\n\n" + std::wstring(why.begin(), why.end());
            MessageBoxW(nullptr, text.c_str(), L"VI-MP", MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
            TerminateProcess(GetCurrentProcess(), 0);
        }
        else if (f[0] == "GAMEFAIL")
            Log("VI-MP: the server refused the game: %s", f.size() >= 2 ? f[1].c_str() : "?");
    }

    SOCKET Connect()
    {
        std::string host = g_server, port = "30120";
        if (const size_t c = g_server.rfind(':'); c != std::string::npos)
        {
            host = g_server.substr(0, c);
            port = g_server.substr(c + 1);
        }
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res)
            return INVALID_SOCKET;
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
        if (s != INVALID_SOCKET)
        {
            BOOL noDelay = TRUE;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
        }
        return s;
    }

    bool SendLine(SOCKET s, const std::string& line)
    {
        const std::string data = line + "\n";
        return send(s, data.data(), static_cast<int>(data.size()), 0) == static_cast<int>(data.size());
    }

    // The network thread: connect, GAME <token>, then 20 Hz POS out and lines in; reconnects on loss.
    DWORD WINAPI NetThread(LPVOID)
    {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        ULONGLONG lostAt = GetTickCount64();   // since when the server is not there (0: connected)
        for (DWORD backoff = 1000; !g_stop; backoff = std::min<DWORD>(backoff * 2, 4000))
        {
            SOCKET s = Connect();
            if (s == INVALID_SOCKET)
            {
                // The server closed (or the network went) for 15 s: the game closes with a message,
                // as leaving the server would; no one stays alone in a dead session.
                if (lostAt && GetTickCount64() - lostAt > 15000)
                {
                    Log("VI-MP: the server %s is gone, the game closes", g_server.c_str());
                    g_stop = true;
                    MessageBoxW(nullptr, L"VI-MP\n\nConnection to the server lost (the server was closed or cannot be reached).\n\nConnexion au serveur perdue (le serveur a été fermé ou est injoignable).",
                                L"VI-MP", MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
                    TerminateProcess(GetCurrentProcess(), 0);
                }
                Log("VI-MP: cannot reach %s, retrying in %lu s", g_server.c_str(), backoff / 1000);
                Sleep(backoff);
                continue;
            }
            backoff = 1000;
            lostAt = 0;
            SendLine(s, "GAME\t" + g_session);
            std::string buffer;
            ULONGLONG sentSeq = 0, nextSend = 0;
            bool alive = true;
            while (alive && !g_stop)
            {
                fd_set rd;
                FD_ZERO(&rd);
                FD_SET(s, &rd);
                timeval tv{ 0, 10 * 1000 };
                const int ready = select(0, &rd, nullptr, nullptr, &tv);
                if (ready == SOCKET_ERROR)
                    break;
                if (ready > 0)
                {
                    char chunk[4096];
                    const int n = recv(s, chunk, sizeof(chunk), 0);
                    if (n <= 0)
                        break;
                    buffer.append(chunk, n);
                    if (buffer.size() > 64 * 1024)
                        break;
                    for (size_t nl = buffer.find('\n'); nl != std::string::npos; nl = buffer.find('\n'))
                    {
                        std::string line = buffer.substr(0, nl);
                        buffer.erase(0, nl + 1);
                        if (!line.empty() && line.back() == '\r')
                            line.pop_back();
                        OnLine(line);
                    }
                }
                const ULONGLONG now = GetTickCount64();
                if (now >= nextSend)
                {
                    nextSend = now + 50;   // 20 Hz
                    Local me;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        me = g_local;
                    }
                    std::deque<std::string> admin;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        admin.swap(g_adminOut);
                    }
                    for (const std::string& line : admin)
                        alive = alive && SendLine(s, line);
                    if (me.valid && me.seq != sentSeq)
                    {
                        sentSeq = me.seq;
                        char line[160];
                        sprintf_s(line, "POS\t%.3f\t%.3f\t%.3f\t%.2f\t%.3f", me.x, me.y, me.z, me.heading, me.speed);
                        alive = SendLine(s, line);
                    }
                }
            }
            closesocket(s);
            if (!g_stop)
            {
                Log("VI-MP: connection to %s lost, reconnecting", g_server.c_str());
                lostAt = GetTickCount64();
                std::lock_guard<std::mutex> l(g_lock);
                for (auto& [id, r] : g_remotes)
                    r.gone = true;
            }
        }
        return 0;
    }

    // --- Interpolation: the state 'delay' ms in the past ---------------------------------------------
    float LerpAngle(float a, float b, float t)
    {
        float d = fmodf(b - a + 540.0f, 360.0f) - 180.0f;
        return a + d * t;
    }

    bool Sample(const std::deque<Snapshot>& snaps, ULONGLONG at, Snapshot& out)
    {
        if (snaps.empty())
            return false;
        if (at <= snaps.front().at)
        {
            out = snaps.front();
            return true;
        }
        for (size_t i = 1; i < snaps.size(); ++i)
            if (snaps[i].at >= at)
            {
                const Snapshot& a = snaps[i - 1];
                const Snapshot& b = snaps[i];
                const float t = b.at > a.at ? static_cast<float>(at - a.at) / static_cast<float>(b.at - a.at) : 1.0f;
                out = { at, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, LerpAngle(a.heading, b.heading, t),
                        a.speed + (b.speed - a.speed) * t };
                return true;
            }
        // Newer than the last one: hold it (a short extrapolation would go here).
        out = snaps.back();
        return true;
    }

    // --- Drawing the others (draw_peds=1 and every native known) -------------------------------------
    // Each other player is a ped of the game: made once (_CREATE_PED_OUTFIT_VARIANT, the way the game's
    // own scripts make one), kept out of the game's hands (mission entity, no reactions, invincible), then
    // moved toward where its player was 100 ms ago (Move below; placed every frame with motion=glide).
    ULONGLONG g_spawnBusyUntil = 0;   // one creation at a time

    bool Exists(const Entity& e) { return e.valid() && invoke<bool>(N(DOES_ENTITY_EXIST), e); }

    void DeletePed(Entity& e)
    {
        if (e.valid() && N(DELETE_ENTITY) && Exists(e))
        {
            alignas(16) UINT64 handle[2] = { e.type, e.id };   // DELETE_ENTITY takes the handle by address (and clears 16 bytes)
            invokeVoid(N(DELETE_ENTITY), reinterpret_cast<UINT64>(handle));
        }
        e = Entity{};
    }

    void Place(const Entity& e, const Snapshot& s)
    {
        // The tail as the title's scripts pass it to the SET_ENTITY_COORDS family.
        invokeVoid(N(SET_ENTITY_COORDS_NO_OFFSET), e, Vector3{ s.x, s.y, s.z, 0 }, false, false, 0, -1.0f);
        invokeVoid(N(SET_ENTITY_HEADING), e, s.heading);
    }

    void Adopt(Remote& r)
    {
        // A ped the scripts spawn starts hidden: shown the way the title's own menu does.
        if (N(RESET_ENTITY_ALPHA))
            invokeVoid(N(RESET_ENTITY_ALPHA), r.ped);
        if (N(SET_ENTITY_VISIBLE))
            invokeVoid(N(SET_ENTITY_VISIBLE), r.ped, true);
        if (N(SET_ENTITY_VISIBLE_REAL))
            invokeVoid(N(SET_ENTITY_VISIBLE_REAL), r.ped, true, true);
        // The game must not drive, scare or kill the copy: its player does.
        if (N(SET_ENTITY_AS_MISSION_ENTITY))
            invokeVoid(N(SET_ENTITY_AS_MISSION_ENTITY), r.ped, true, true);
        if (N(SET_BLOCKING_OF_NON_TEMPORARY_EVENTS))
            invokeVoid(N(SET_BLOCKING_OF_NON_TEMPORARY_EVENTS), r.ped, true);
        if (N(SET_PED_KEEP_TASK))
            invokeVoid(N(SET_PED_KEEP_TASK), r.ped, true);
        if (N(SET_ENTITY_INVINCIBLE))
            invokeVoid(N(SET_ENTITY_INVINCIBLE), r.ped, true);
        Log("VI-MP: %s is drawn (ped %016llX:%016llX)", r.name.c_str(), r.ped.type, r.ped.id);
    }

    // --- Making a copy: the game's own async ped spawn -----------------------------------------------
    // The handler offsets VISE verified (game build 1.0.2.1). They are checked against this game's
    // native table before anything is called; a mismatch turns drawing off instead of calling into
    // whatever sits there in another build.
    constexpr UINT64 kRvaRequestModel = 0x04461060ull, kRvaCreatePedVariant = 0x04BC8CF0ull, kRvaPlayerPedId = 0x04504480ull;
    constexpr UINT64 kRvaTaskPin = 0x0381A110ull;     // strong-handle pin helper (holder[4], task)
    constexpr UINT64 kRvaTaskUnpin = 0x0205D410ull;   // strong-handle unpin helper (holder[4], nullptr)
    constexpr UINT64 kPedTaskTypeHash = 0x50C400F33D4A0D55ull;
    UINT64 g_base = 0;
    int g_spawnOk = -1;   // -1 not checked yet, 0 off (build differs or a fault), 1 on

    bool Readable(UINT64 addr, size_t n)
    {
        MEMORY_BASIC_INFORMATION mbi{};
        if (addr < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
            return false;
        return addr + n <= reinterpret_cast<UINT64>(mbi.BaseAddress) + mbi.RegionSize;
    }
    template <typename T> bool Rd(UINT64 addr, T& out)
    {
        if (!Readable(addr, sizeof(T)))
            return false;
        memcpy(&out, reinterpret_cast<const void*>(addr), sizeof(T));
        return true;
    }

    bool SpawnSupported()
    {
        if (g_spawnOk >= 0)
            return g_spawnOk == 1;
        ShviStatus st{};
        st.size = sizeof(st);
        shviGetStatus(&st);
        g_base = st.gameBase;
        const UINT64 rm = shviNativeRva(0x9DB903CF05D701C5ull), cp = shviNativeRva(0x84FAC91ED5FE7B56ull), pp = shviNativeRva(0x6471F11FF69D8A77ull);
        g_spawnOk = (g_base && rm == kRvaRequestModel && cp == kRvaCreatePedVariant && pp == kRvaPlayerPedId) ? 1 : 0;
        if (g_spawnOk)
            Log("VI-MP: game build checked (1.0.2.1 handlers), the other players can be drawn");
        else
            Log("VI-MP: this game build differs (REQUEST_MODEL at %llx, create at %llx): the other players are not drawn, only logged", rm, cp);
        return g_spawnOk == 1;
    }

    UINT64 TlsBlock(int slot)
    {
        if (slot < 0 || slot >= 128)
            return 0;
        const UINT64 arr = __readgsqword(0x58);
        UINT64 blk = 0;
        if (arr < 0x10000 || !Rd(arr + static_cast<UINT64>(slot) * 8, blk) || blk < 0x10000)
            return 0;
        return blk;
    }

    UINT64 CallGetter(UINT64 fn, UINT64 ctx)
    {
        __try { return reinterpret_cast<UINT64 (*)(UINT64)>(fn)(ctx); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }

    // The script program now running on this thread (the game script whose native our tick rides on).
    int g_tlsSlot = -1;
    UINT64 CurrentProgram()
    {
        for (int pass = 0; pass < 2; ++pass)
            for (int slot = 0; slot < 128; ++slot)
            {
                if (pass == 0 && slot != g_tlsSlot)
                    continue;
                const UINT64 blk = TlsBlock(slot);
                UINT64 ctx = 0, frameBase = 0, frame = 0, vtbl = 0, fn = 0;
                if (!blk || !Rd(blk + 0x1478, ctx) || ctx < 0x10000 || !Rd(ctx + 0x40, frameBase) || !Rd(ctx + 0x48, frame) ||
                    frameBase < 0x10000 || frame < frameBase || !Rd(ctx, vtbl) || vtbl < g_base || vtbl > g_base + 0x10000000 ||
                    !Rd(vtbl + 0x20, fn) || fn < g_base || fn > g_base + 0x10000000)
                    continue;
                const UINT64 prog = CallGetter(fn, ctx);
                UINT32 count = 0;
                if (prog < 0x10000 || !Rd(prog + 0x144, count) || count == 0 || count > 64)
                    continue;
                g_tlsSlot = slot;
                return prog;
            }
        return 0;
    }

    // The program's token for ped tasks: without it the spawn corrupts the script heap.
    UINT32 PedTaskToken()
    {
        static UINT64 cachedProg = 0;
        static UINT32 cachedToken = 0;
        const UINT64 prog = CurrentProgram();
        if (!prog)
            return 0;
        if (prog == cachedProg)
            return cachedToken;
        UINT32 count = 0;
        UINT64 table = 0;
        if (!Rd(prog + 0x144, count) || !Rd(prog + 0x148, table) || count == 0 || count > 64 || !Readable(table, count * 24ull))
            return 0;
        UINT32 blocks = 0;
        for (UINT32 i = 0; i < count && blocks < 8192; ++i)
        {
            struct { UINT64 mod, reserved; UINT32 first, end; } e{};
            memcpy(&e, reinterpret_cast<const void*>(table + i * 24ull), sizeof(e));
            UINT64 records = 0;
            if (e.mod < 0x10000 || e.end <= e.first || e.end - e.first > 200000 || !Rd(e.mod + 0x30, records) || records < 0x10000)
                continue;
            for (UINT32 first = e.first; first < e.end && blocks < 8192; first += 64, ++blocks)
            {
                const UINT32 n = (e.end - first < 64) ? e.end - first : 64;
                const UINT64 block = records + static_cast<UINT64>(first - e.first) * 136;
                if (!Readable(block, n * 136ull))
                    break;
                for (UINT32 t = 0; t < n; ++t)
                    if (*reinterpret_cast<const UINT64*>(block + t * 136ull + 0x10) == kPedTaskTypeHash)
                    {
                        cachedProg = prog;
                        cachedToken = first + t;
                        return cachedToken;
                    }
            }
        }
        cachedProg = prog;
        cachedToken = 0;
        return 0;
    }

    bool PinCall(UINT64 rva, UINT64* holder, void* task)
    {
        __try { reinterpret_cast<void (*)(void*, void*)>(g_base + rva)(holder, task); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    // Where a pinned task lives now (the script heap moves objects; the strong handle follows it).
    UINT64 TaskAt(UINT32 handle)
    {
        const UINT64 blk = TlsBlock(g_tlsSlot);
        UINT64 heap = 0, slots = 0, tagged = 0;
        UINT32 stride = 0;
        if (!handle || !blk || !Rd(blk + 0x1470, heap) || heap < 0x10000 || !Rd(heap + 0x1610, slots) || slots < 0x10000 ||
            !Rd(heap + 0x161C, stride) || stride < 8 || stride > 0x1000 ||
            !Rd(slots + static_cast<UINT64>((handle >> 4) & 0xFFFFFF) * stride, tagged))
            return 0;
        return tagged & 0x00FFFFFFFFFFFFFFull;
    }

    // Everyday characters of the game (MurmurHash3 model keys, from VISE's catalog): each other player
    // gets one, picked from their id, so a player looks the same all session.
    const UINT64 kModels[] = {
        0x6F4A92E77592F563ull, 0x1DAA0FB76A94FC2Cull, 0xCB497456903293DEull, 0x3B629271B16A085Eull, 0xB50ECC15B661FDE5ull,
        0xCDE2077F65E4A194ull, 0x66EC502F0BDDFF4Bull, 0x9A3A5AAAEE35D3E4ull, 0x09BA59DF13C72376ull, 0xDA38B803052ADE88ull,
        0x0FFFDD3E009C810Bull, 0x8C3E134C5C6799EEull, 0x630E88BC4361AEE4ull, 0x1004A37EAECC10A3ull,
    };

    UINT64 ModelFor(int id)
    {
        if (g_set.pedModel)
            return g_set.pedModel;
        const UINT32 seed = static_cast<UINT32>(id) * 2654435761u;
        return kModels[(seed >> 7) % (sizeof(kModels) / sizeof(kModels[0]))];
    }

    // One step of making the copy: ask once the model is in, then read the finished task.
    void Spawn(int id, Remote& r, const Snapshot& s, ULONGLONG now)
    {
        if (!SpawnSupported())
            return;
        if (!r.model)
        {
            r.model = ModelFor(id);
            Log("VI-MP: %s is drawn as model %016llX", r.name.c_str(), r.model);
        }
        if (r.strong)
        {
            UINT64 q[8]{};
            const UINT64 at = TaskAt(r.strong);
            if (at && Readable(at, sizeof(q)))
            {
                memcpy(q, reinterpret_cast<const void*>(at), sizeof(q));
                const UINT32 status = static_cast<UINT32>((q[2] >> 16) & 0xFF);
                if (status >= 5)
                {
                    PinCall(kRvaTaskUnpin, r.holder, nullptr);
                    r.strong = 0;
                    g_spawnBusyUntil = 0;
                    if (status == 5 && q[4] == 0 && q[5])
                    {
                        r.ped = Entity{ q[5], q[6] };
                        Adopt(r);
                    }
                    else
                    {
                        Log("VI-MP: the game refused %s's ped (status %u, error %llx), trying again in 10 s", r.name.c_str(), status, q[4]);
                        r.retryAt = now + 10000;
                    }
                    return;
                }
            }
            if (now - r.taskSince > 20000)
            {
                // A task still running is never unpinned (that corrupts the script heap): it stays pinned.
                Log("VI-MP: %s's ped is not made after 20 s, asking again in 10 s", r.name.c_str());
                r.strong = 0;
                r.retryAt = now + 10000;
                g_spawnBusyUntil = 0;
            }
            return;
        }
        if (now < r.retryAt || now < g_spawnBusyUntil)
            return;
        if (!invoke<bool>(N(HAS_MODEL_LOADED), r.model))
        {
            if (now >= r.modelAskedAt + 3000)
            {
                invokeVoid(N(REQUEST_MODEL), r.model);
                r.modelAskedAt = now;
            }
            return;
        }
        const UINT32 token = PedTaskToken();
        if (!token)
        {
            Log("VI-MP: no ped task token in the running script yet, %s waits", r.name.c_str());
            r.retryAt = now + 2000;
            return;
        }
        // {model, position, heading, 1, 0, 1, 0, 0, -15793149, 1, 0, 0, token}: the cells the title's
        // own scripts pass (VISE's reading).
        nativeInit(N(VI_CREATE_PED_ASYNC));
        nativePush64(r.model);
        nativePush(Vector3{ s.x, s.y, s.z + 0.2f, 0 });
        nativePush(s.heading);
        nativePush64(1);
        nativePush64(0);
        nativePush64(1);
        nativePush64(0);
        nativePush64(0);
        nativePush64(static_cast<UINT32>(-15793149));
        nativePush64(1);
        nativePush64(0);
        nativePush64(0);
        nativePush64(token);
        const UINT64 task = *nativeCall();
        if (task < 0x10000 || !Readable(task, 0x40))
        {
            Log("VI-MP: the game refused to make %s's ped (task %llx), trying again in 10 s", r.name.c_str(), task);
            r.retryAt = now + 10000;
            return;
        }
        memset(r.holder, 0, sizeof(r.holder));
        if (!PinCall(kRvaTaskPin, r.holder, reinterpret_cast<void*>(task)) || !static_cast<UINT32>(r.holder[0]))
        {
            Log("VI-MP: the spawn task could not be kept; drawing is turned off for safety");
            g_spawnOk = 0;
            return;
        }
        r.strong = static_cast<UINT32>(r.holder[0]);
        r.taskSince = now;
        g_spawnBusyUntil = now + 20000;
    }

    // --- Walking (vimp's foot logic, GPL-3.0, adapted) ------------------------------------------------
    // The copy walks, runs or sprints with the game's own animations toward a point a little ahead of
    // its player (TASK_GO_STRAIGHT_TO_COORD, asked again every 150 ms or when the gait changes); one gait
    // faster when more than 1 m behind, slower when ahead; teleported only when it is too far off
    // (3 m, plus some slack for runners) or stuck off the spot of a standing player for 2 s.
    constexpr float kStop = 0.4f, kWalkMax = 2.5f, kRunMax = 6.0f, kLookAhead = 0.6f, kSnap = 3.0f;

    void GoTo(const Entity& ped, float x, float y, float z, float blend)
    {
        // The ped, then the 80-byte block: target Vector3, move blend and timeout (-1), an int flag (0)
        // and the arrival distance (0.25), the final heading (40000.0 = none), the rest zero.
        auto bits = [](float f) { UINT32 u; memcpy(&u, &f, 4); return static_cast<UINT64>(u); };
        nativeInit(N(TASK_GO_STRAIGHT_TO_COORD));
        nativePush(ped);
        nativePush64(bits(x) | (bits(y) << 32));
        nativePush64(bits(z));
        nativePush64(bits(blend) | (static_cast<UINT64>(0xFFFFFFFFu) << 32));
        nativePush64(bits(0.25f) << 32);
        nativePush64(bits(40000.0f));
        for (int i = 0; i < 5; ++i)
            nativePush64(0);
        nativeCall();
    }

    void Move(Remote& r, const Snapshot& t, const Snapshot& before, ULONGLONG now)
    {
        const Vector3 cur = invoke<Vector3>(N(GET_ENTITY_COORDS), r.ped, false);
        // The player's velocity over the last 100 ms of what is shown.
        const float dt = t.at > before.at ? (t.at - before.at) / 1000.0f : 0.1f;
        const float vx = (t.x - before.x) / dt, vy = (t.y - before.y) / dt;
        const float speed = sqrtf(vx * vx + vy * vy);
        const float dx = t.x - cur.x, dy = t.y - cur.y, dz = t.z - cur.z;
        const float err = sqrtf(dx * dx + dy * dy + dz * dz);
        float behind = 0, side = sqrtf(dx * dx + dy * dy);
        float blend = 0;
        if (speed >= kStop)
        {
            const float ux = vx / speed, uy = vy / speed;
            behind = dx * ux + dy * uy;
            side = fabsf(dx * uy - dy * ux);
            blend = speed > kRunMax ? 3.0f : speed > kWalkMax ? 2.0f : 1.0f;
            if (behind > 1.0f)
                blend = fminf(blend + 1.0f, 3.0f);
            else if (behind < -1.0f)
                blend = fmaxf(blend - 1.0f, 1.0f);
        }
        const float slack = blend > 0 && behind > 0 ? fmaxf(0.0f, fminf(speed * 0.6f, 8.0f - kSnap)) : 0.0f;
        // Standing player, copy off the spot (something in the way) for 2 s: put there.
        if (blend == 0 && err > 0.6f)
        {
            if (!r.offSince)
                r.offSince = now;
        }
        else
            r.offSince = 0;
        if (side > kSnap || err > kSnap + slack || fabsf(dz) > kSnap || (r.offSince && now - r.offSince > 2000))
        {
            Place(r.ped, t);
            r.blend = 0;
            r.offSince = 0;
            r.nextTask = 0;
            return;
        }
        if (blend == r.blend && now < r.nextTask)
            return;
        r.nextTask = now + 150;
        if (blend > 0)
            GoTo(r.ped, t.x + vx * kLookAhead, t.y + vy * kLookAhead, t.z, blend);
        else if (r.blend > 0 || err > 0.6f)
            GoTo(r.ped, t.x, t.y, t.z, 1.0f);   // just stopped: walk to exactly where they stand
        else
            invokeVoid(N(SET_ENTITY_HEADING), r.ped, t.heading);
        r.blend = blend;
    }

    void DrawOthers(bool draw)
    {
        const ULONGLONG now = GetTickCount64();
        const ULONGLONG at = now - static_cast<ULONGLONG>(g_set.delayMs);
        std::lock_guard<std::mutex> l(g_lock);
        for (auto it = g_remotes.begin(); it != g_remotes.end();)
        {
            Remote& r = it->second;
            if (r.gone)
            {
                if (draw)
                    DeletePed(r.ped);
                if (r.strong)
                    g_spawnBusyUntil = 0;   // its task stays pinned; the ped, if made, stays a stray NPC
                it = g_remotes.erase(it);
                continue;
            }
            Snapshot s{};
            if (draw && Sample(r.snaps, at, s))
            {
                if (r.ped.valid() && !Exists(r.ped))
                {
                    Log("VI-MP: %s's ped is gone, making it again", r.name.c_str());
                    r.ped = Entity{};
                }
                if (!r.ped.valid())
                    Spawn(it->first, r, s, now);
                else if (!g_set.walk || !N(TASK_GO_STRAIGHT_TO_COORD))
                    Place(r.ped, s);
                else
                {
                    Snapshot before{};
                    Sample(r.snaps, at - 100, before);
                    Move(r, s, before, now);
                }
            }
            // Old snapshots are dropped, keeping one before the shown time.
            while (r.snaps.size() > 2 && r.snaps[1].at < at)
                r.snaps.pop_front();
            ++it;
        }
    }

    void LogOthers(const Vector3& me)
    {
        std::lock_guard<std::mutex> l(g_lock);
        for (const auto& [id, r] : g_remotes)
            if (!r.gone && !r.snaps.empty())
            {
                const Snapshot& s = r.snaps.back();
                const float d = sqrtf((s.x - me.x) * (s.x - me.x) + (s.y - me.y) * (s.y - me.y) + (s.z - me.z) * (s.z - me.z));
                Log("VI-MP: %s (id %d) at x %.2f y %.2f z %.2f, heading %.1f, speed %.2f, %.1f m from you", r.name.c_str(), id, s.x, s.y, s.z,
                    s.heading, s.speed, d);
                if (r.ped.valid())
                {
                    const Vector3 at = invoke<Vector3>(N(GET_ENTITY_COORDS), r.ped, false);
                    Log("VI-MP:   its ped is at x %.2f y %.2f z %.2f (%s)", at.x, at.y, at.z, Exists(r.ped) ? "exists" : "gone");
                }
                else if (r.strong)
                    Log("VI-MP:   its ped is being made");
            }
    }

#include "vimp_admin.inc"

    void ScriptMain()
    {
        // The natives are known once the core has found the game's native table.
        while (!(N(PLAYER_PED_ID) && N(GET_ENTITY_COORDS)))
        {
            LoadNatives();
            WAIT(1000);
        }
        LoadSettings();
        Log("VI-MP: hook ready (ScriptHookVI %s)", shviVersion());
        keyboardHandlerRegister(admin::OnKey);   // F1 / F2: the admin menu (staff only)

        char server[256] = {}, session[128] = {};
        GetEnvironmentVariableA("VI_MP_SERVER", server, sizeof(server));
        GetEnvironmentVariableA("VI_MP_SESSION", session, sizeof(session));
        const bool online = *server && *session;
        if (online)
        {
            g_server = server;
            g_session = session;
            if (HANDLE t = CreateThread(nullptr, 0, NetThread, nullptr, 0, nullptr))
                CloseHandle(t);
            Log("VI-MP: walking sync on, server %s", g_server.c_str());
        }
        else
            Log("VI-MP: not started from a server's lobby (no VI_MP_SESSION): position log only");

        const bool draw = g_set.drawPeds && CanDraw();
        if (g_set.drawPeds && !draw)
        {
            std::string missing;
            for (NativeId id : { GET_ENTITY_MODEL, REQUEST_MODEL, HAS_MODEL_LOADED, VI_CREATE_PED_ASYNC, DOES_ENTITY_EXIST, DELETE_ENTITY,
                                 SET_ENTITY_COORDS_NO_OFFSET, SET_ENTITY_HEADING })
                if (!N(id))
                    missing += std::string(missing.empty() ? "" : ", ") + g_nat[id].name;
            Log("VI-MP: cannot draw the others, natives not found in this game: %s (only logged)", missing.c_str());
        }

        ULONGLONG nextLog = 0;
        Vector3 last{};
        ULONGLONG lastAt = 0;
        // The player is in the world (a ped placed for 2 s): VI-SP's loading screen (the server's
        // picture, kept over the game's own loading) goes when this event is set.
        HANDLE inWorld = CreateEventW(nullptr, TRUE, FALSE, L"Local\\VI-MP.InWorld");
        ULONGLONG placedSince = 0;
        bool worldSaid = false;
        for (;;)
        {
            const ULONGLONG now = GetTickCount64();
            const Entity ped = invoke<Entity>(N(PLAYER_PED_ID));
            Vector3 p{};
            if (ped.valid())
            {
                p = invoke<Vector3>(N(GET_ENTITY_COORDS), ped, false);
                if (!worldSaid)
                {
                    const bool placed = p.x != 0.0f || p.y != 0.0f || p.z != 0.0f;
                    placedSince = placed ? (placedSince ? placedSince : now) : 0;
                    if (placedSince && now - placedSince >= 2000)
                    {
                        worldSaid = true;
                        if (inWorld)
                            SetEvent(inWorld);
                        Log("VI-MP: in the world (x %.1f y %.1f z %.1f), the loading screen goes", p.x, p.y, p.z);
                    }
                }
                const float heading = N(GET_ENTITY_HEADING) ? invoke<float>(N(GET_ENTITY_HEADING), ped) : 0.0f;
                // Speed from the last two positions (no GET_ENTITY_SPEED hash yet).
                float speed = 0;
                if (lastAt && now > lastAt)
                {
                    const float dx = p.x - last.x, dy = p.y - last.y, dz = p.z - last.z;
                    speed = sqrtf(dx * dx + dy * dy + dz * dz) / ((now - lastAt) / 1000.0f);
                }
                last = p;
                lastAt = now;
                std::lock_guard<std::mutex> l(g_lock);
                g_local = { true, p.x, p.y, p.z, heading, speed, g_local.seq + 1 };
            }
            if (online)
            {
                DrawOthers(draw);
                admin::Tick(ped, p);
            }
            if (now >= nextLog)
            {
                nextLog = now + 5000;
                if (!ped.valid())
                    shviLog("VI-MP: no player ped yet");
                else
                {
                    const int health = N(GET_ENTITY_HEALTH) ? invoke<int>(N(GET_ENTITY_HEALTH), ped) : -1;
                    Log("VI-MP: player at x %.2f y %.2f z %.2f, heading %.1f, health %d", p.x, p.y, p.z, g_local.heading, health);
                    if (online)
                        LogOthers(p);
                }
            }
            WAIT(0);
        }
    }
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
        scriptRegister(inst, ScriptMain);
    else if (reason == DLL_PROCESS_DETACH)
    {
        g_stop = true;
        scriptUnregister(inst);
    }
    return TRUE;
}
