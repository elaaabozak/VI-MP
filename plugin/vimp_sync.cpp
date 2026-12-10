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
// peds of the game made with VI_CREATE_PED_ASYNC (your own character's model unless ped_model= is set
// in mods\VI-MP\VI-MP.ini; draw_peds=0 there turns drawing off). They are also logged every 5 seconds
// (name, position, distance). They walk, run and sprint with the game's own animations (motion=glide
// in VI-MP.ini places them every frame instead). Not yet: cars, jumps, weapons, clothes.
// Part of VI-MP (GPL-3.0-or-later).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "main.h"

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
        { "VI_CREATE_PED_ASYNC",                  0x84FAC91ED5FE7B56ull, 0 },   // (model, Vector3, heading, 10 more slots) -> task
        { "DOES_ENTITY_EXIST",                    0xD1F0E9882BD42914ull, 0 },   // (Entity) -> bool
        { "DELETE_ENTITY",                        0x42E65B68B32C7387ull, 0 },   // (pointer to the 16-byte handle)
        { "SET_ENTITY_COORDS_NO_OFFSET",          0x53E25C7ADC65CCAEull, 0 },   // (Entity, Vector3, 4 more slots)
        { "SET_ENTITY_HEADING",                   0xBA3B9AE430D463F9ull, 0 },   // (Entity, float)
        { "SET_ENTITY_AS_MISSION_ENTITY",         0xF7D1A79123E63D77ull, 0 },   // (Entity, 1, 1)
        { "SET_ENTITY_INVINCIBLE",                0x3BD903475A3C78C9ull, 0 },   // (Entity, bool)
        { "SET_BLOCKING_OF_NON_TEMPORARY_EVENTS", 0x9268240B607556B2ull, 0 },   // (Entity, bool)
        { "SET_PED_KEEP_TASK",                    0xF043FD1068E2C789ull, 0 },   // (Entity, bool)
        { "TASK_GO_STRAIGHT_TO_COORD",            0xB0E190742894A84Bull, 0 },   // (Entity, 80-byte block as 10 slots)
    };
    enum NativeId { PLAYER_PED_ID, GET_ENTITY_COORDS, GET_ENTITY_HEADING, GET_ENTITY_HEALTH, GET_ENTITY_MODEL, REQUEST_MODEL,
                    HAS_MODEL_LOADED, VI_CREATE_PED_ASYNC, DOES_ENTITY_EXIST, DELETE_ENTITY, SET_ENTITY_COORDS_NO_OFFSET,
                    SET_ENTITY_HEADING, SET_ENTITY_AS_MISSION_ENTITY, SET_ENTITY_INVINCIBLE, SET_BLOCKING_OF_NON_TEMPORARY_EVENTS,
                    SET_PED_KEEP_TASK, TASK_GO_STRAIGHT_TO_COORD, kNatives };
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

    // Reads 16 bytes of the game's memory only if they are mapped and readable (no exception).
    bool Read16(UINT64 addr, UINT64 out[2])
    {
        MEMORY_BASIC_INFORMATION mbi{};
        if (addr < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            !(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY)))
            return false;
        if (addr + 16 > reinterpret_cast<UINT64>(mbi.BaseAddress) + mbi.RegionSize)
            return false;
        memcpy(out, reinterpret_cast<const void*>(addr), 16);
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
        // The drawn copy (script fiber only): asked with VI_CREATE_PED_ASYNC, which gives a task; the
        // game writes the new ped's handle at task + 0x28 once it has made it.
        Entity ped{};
        float blend = 0;              // the gait it was last told (0 standing, 1 walk, 2 run, 3 sprint)
        ULONGLONG nextTask = 0, offSince = 0;
        UINT64 task = 0;
        ULONGLONG taskSince = 0, retryAt = 0;
        bool gone = false;
    };

    std::mutex g_lock;
    std::map<int, Remote> g_remotes;   // by player id
    struct Local { bool valid = false; float x = 0, y = 0, z = 0, heading = 0, speed = 0; ULONGLONG seq = 0; } g_local;
    int g_myId = 0;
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
        for (DWORD backoff = 1000; !g_stop; backoff = std::min<DWORD>(backoff * 2, 15000))
        {
            SOCKET s = Connect();
            if (s == INVALID_SOCKET)
            {
                Log("VI-MP: cannot reach %s, retrying in %lu s", g_server.c_str(), backoff / 1000);
                Sleep(backoff);
                continue;
            }
            backoff = 1000;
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
    // Each other player is a ped of the game: made once (VI_CREATE_PED_ASYNC, the way the game's own
    // scripts make one), kept out of the game's hands (mission entity, no reactions, invincible), then
    // moved toward where its player was 100 ms ago (Move below; placed every frame with motion=glide).
    UINT64 g_model = 0;           // the model the copies are made with
    bool g_modelAsked = false;
    ULONGLONG g_spawnBusyUntil = 0;   // one creation at a time

    bool Exists(const Entity& e) { return e.valid() && invoke<bool>(N(DOES_ENTITY_EXIST), e); }

    void DeletePed(Entity& e)
    {
        if (e.valid() && N(DELETE_ENTITY) && Exists(e))
        {
            UINT64 handle[2] = { e.type, e.id };   // DELETE_ENTITY takes the handle by address (and clears it)
            invokeVoid(N(DELETE_ENTITY), reinterpret_cast<UINT64>(handle));
        }
        e = Entity{};
    }

    // The copies' model: ped_model= in VI-MP.ini, else your own character's (always loaded).
    bool ModelReady()
    {
        if (!g_model)
        {
            g_model = g_set.pedModel;
            if (!g_model)
            {
                const Entity me = invoke<Entity>(N(PLAYER_PED_ID));
                if (me.valid())
                    g_model = invoke<UINT64>(N(GET_ENTITY_MODEL), me);
            }
            if (!g_model)
                return false;
            Log("VI-MP: the other players are drawn with model %016llX", g_model);
        }
        if (invoke<bool>(N(HAS_MODEL_LOADED), g_model))
            return true;
        if (!g_modelAsked)
        {
            invokeVoid(N(REQUEST_MODEL), g_model, 0ull);
            g_modelAsked = true;
        }
        return false;
    }

    void Place(const Entity& e, const Snapshot& s)
    {
        // The tail as the title's scripts pass it to the SET_ENTITY_COORDS family.
        invokeVoid(N(SET_ENTITY_COORDS_NO_OFFSET), e, Vector3{ s.x, s.y, s.z, 0 }, false, false, 0, -1.0f);
        invokeVoid(N(SET_ENTITY_HEADING), e, s.heading);
    }

    void Adopt(Remote& r)
    {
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

    // One step of making the copy: ask, then wait for the game to fill the task.
    void Spawn(Remote& r, const Snapshot& s, ULONGLONG now)
    {
        if (r.task)
        {
            UINT64 h[2] = {};
            if (Read16(r.task + 0x28, h) && (h[0] | h[1]))
            {
                r.ped = Entity{ h[0], h[1] };
                r.task = 0;
                g_spawnBusyUntil = 0;
                Adopt(r);
            }
            else if (now - r.taskSince > 15000)
            {
                Log("VI-MP: the game did not make %s's ped (15 s), trying again in 10 s", r.name.c_str());
                r.task = 0;
                r.retryAt = now + 10000;
                g_spawnBusyUntil = 0;
            }
            return;
        }
        if (now < r.retryAt || now < g_spawnBusyUntil || !ModelReady())
            return;
        // VI_CREATE_PED_ASYNC: model, position, heading, then 10 slots left at 0 (as the scripts' simple
        // calls leave them). It answers with the request's task.
        nativeInit(N(VI_CREATE_PED_ASYNC));
        nativePush64(g_model);
        nativePush(Vector3{ s.x, s.y, s.z, 0 });
        nativePush(s.heading);
        for (int i = 0; i < 10; ++i)
            nativePush64(0);
        const UINT64 task = *nativeCall();
        if (task < 0x10000)
        {
            Log("VI-MP: the game refused to make %s's ped, trying again in 10 s", r.name.c_str());
            r.retryAt = now + 10000;
            return;
        }
        r.task = task;
        r.taskSince = now;
        g_spawnBusyUntil = now + 15000;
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
                if (r.task)
                    g_spawnBusyUntil = 0;   // its ped, if the game still makes it, stays a stray NPC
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
                    Spawn(r, s, now);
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
            }
    }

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
        for (;;)
        {
            const ULONGLONG now = GetTickCount64();
            const Entity ped = invoke<Entity>(N(PLAYER_PED_ID));
            Vector3 p{};
            if (ped.valid())
            {
                p = invoke<Vector3>(N(GET_ENTITY_COORDS), ped, false);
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
                DrawOthers(draw);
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
