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
// Smooth sync (2026-12-12): newer clients add to POS their own clock, velocity, vehicle rotation and flags
// (the server relays up to 16 numbers; older clients read the first 8). The others are drawn 200 ms in the
// past on a curve through those states; the network's lock is never held while the game's natives run.
// Others are kept in a small buffer and shown 200 ms in the past, interpolated (vimp's design), as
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
#include <atomic>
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
        // Vehicles (nanoeray's ScriptHookVI trainer and VINet, both MIT: see THIRD-PARTY.txt).
        // 1BAF6545A8D34CFD is _GET_LAST_VEHICLE_PED_WAS_USING (gta6-hash-database): it stays set after the
        // player gets out, so it is used only with IS_PED_IN_VEHICLE (seated in it right now).
        { "_GET_LAST_VEHICLE_PED_WAS_USING",      0x1BAF6545A8D34CFDull, 0 },   // (Entity ped) -> Entity vehicle
        { "TASK_WARP_PED_INTO_VEHICLE",           0xEE3A097B6582F6EBull, 0 },   // (Entity ped, Entity vehicle, int seat), -1 driver
        // 6C024422F1CAC1EA (used here before) is SET_ENTITY_ANGULAR_VELOCITY: the remote cars were spun, not moved.
        { "SET_ENTITY_VELOCITY",                  0x91692E90E3664484ull, 0 },   // (Entity, Vector3)
        { "GET_CLOSEST_VEHICLE",                  0xC9BAE7E4AD0BA2FCull, 0 },   // (Vector3, float radius, u32 model, int flags) -> Entity
        // The world rules (VISE's native index, MIT): no passers-by or traffic, no story.
        { "SET_PED_DENSITY_MULTIPLIER_THIS_FRAME",            0x20E10293D13ADD21ull, 0 },   // (float)
        { "SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME",   0x5E3FC76785AA9EBCull, 0 },   // (float, float)
        { "SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME",        0x03D84ECC9F9C8B14ull, 0 },   // (float)
        { "SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", 0x6F1E15F3E06E2BBBull, 0 },   // (float)
        { "SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", 0xC729E2B501205689ull, 0 },   // (float)
        { "SET_MISSION_FLAG",                     0x37A6A63FE57FA549ull, 0 },   // (bool): a mission is on, no other starts
        { "SET_MAX_WANTED_LEVEL",                 0x11DC91E6D75B42D3ull, 0 },   // (int)
        { "SCRIPT_THREAD_ITERATOR_RESET",         0x232797B2C6C7D147ull, 0 },   // ()
        { "SCRIPT_THREAD_ITERATOR_GET_NEXT_THREAD_ID", 0x817C8283C31C04E9ull, 0 },   // () -> int, 0 at the end
        { "GET_NAME_OF_SCRIPT_WITH_THIS_ID",      0xCA4D7C2F8DB34762ull, 0 },   // (int) -> const char*
        { "GET_ID_OF_THIS_THREAD",                0x9410969FAAADA3CBull, 0 },   // () -> int
        { "TERMINATE_THREAD",                     0xBF15E5AD7812AD51ull, 0 },   // (int)
        // Fights between players (VISE's native index, MIT).
        { "SET_ENTITY_HEALTH",                    0x742054EA53D89812ull, 0 },   // (Entity, int, int killer = 0)
        { "GET_ENTITY_MAX_HEALTH",                0x92E8F3C3EA28A89Full, 0 },   // (Entity) -> int
        { "IS_ENTITY_DEAD",                       0x18AFB44582A4E077ull, 0 },   // (Entity) -> bool
        { "RESURRECT_PED",                        0x74639FCA8E43717Cull, 0 },   // (Entity)
        { "SET_PED_MONEY",                        0x797B3E4A563769F1ull, 0 },   // (Entity, int)
        { "HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY",    0xEEBC537984918413ull, 0 },   // (Entity, Entity, bool) -> bool
        { "CLEAR_ENTITY_LAST_DAMAGE_ENTITY",      0xB23102F044E65382ull, 0 },   // (Entity)
        // Finding a vehicle just made (VISE's cookbook, MIT: the entities near a point into an item set).
        { "CREATE_ITEMSET",                       0xCCDFF9A55E50E9F7ull, 0 },   // (bool) -> itemset
        { "DESTROY_ITEMSET",                      0xEFAB646D8ED43960ull, 0 },   // (itemset)
        { "GET_ITEMSET_SIZE",                     0x539FE756AA0D1C8Aull, 0 },   // (itemset) -> int
        { "GET_INDEXED_ITEM_IN_ITEMSET",          0xF05489EDD8A5D1D3ull, 0 },   // (int index, itemset) -> item
        { "_GET_ENTITIES_NEAR_POINT",             0xF9ACE1E1A64A83B4ull, 0 },   // (Vector3, float radius, itemset, int type: 2 vehicles) -> int
        { "_GET_VEHICLE_FROM_INDEXED_ITEM",       0xE8C8E64C1A873751ull, 0 },   // (item) -> Entity
        // The player handed to another ped (the game's switch between its playable characters; nanoeray's
        // trainer, MIT): (player index, ped, 0, 1, 1).
        { "_CHANGE_PLAYER_TO_PED",                0x0AB768C90340657Cull, 0 },
        { "_GET_PED_FROM_INDEXED_ITEM",           0xBF98232BC004EAACull, 0 },   // (item) -> Entity
        { "GET_ENTITY_POPULATION_TYPE",           0x492847A4521D779Dull, 0 },   // (Entity) -> int
        // The map's icons (VISE's 1.0.2.1 map notes, MIT): the radar's blips by category, hidden.
        { "_GET_RADAR_BLIPS_BY_CATEGORY",         0x85C1827BF34DD7A0ull, 0 },   // (8 arrays: categories 0-6, 12)
        { "DOES_BLIP_EXIST",                      0xBF7F4C4E327D05E8ull, 0 },   // (i32) -> bool
        { "SET_BLIP_SCALE",                       0x84D05DA82C78BBE9ull, 0 },   // (i32, float) -> bool
        { "IS_ENTITY_A_MISSION_ENTITY",           0xB24B442EEC7E6F09ull, 0 },   // (Entity) -> bool
        { "_RESET_GAMEPLAY_CAM_HEADING_AND_PITCH", 0x95941094E5DD8264ull, 0 },  // () : the camera behind the player
        // No traffic at all (VISE's 1.0.2.1 population notes, MIT): the per-frame multipliers alone are capped
        // by persistent caps, and the game keeps filling the roads; these set the caps and sweep.
        { "_SET_VEHICLE_DENSITY_MULTIPLIER_CAP",  0x5500241FDEFFE663ull, 0 },   // (float): random and parked caps
        { "_SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_CAP", 0xE0650B81A99AC517ull, 0 },   // (float)
        { "_SET_VEHICLE_DENSITY_MULTIPLIER_ON_ROADS_THIS_FRAME", 0x48E24B3273B0167Dull, 0 },   // (float)
        { "SET_VEHICLE_POPULATION_BUDGET",        0x9A7EE6A1D6661AD0ull, 0 },   // (int 0..2)
        { "_CLEAR_AMBIENT_VEHICLE_POPULATION",    0xDDC1721536129101ull, 0 },   // () : the game's own sweep
        { "_SET_WANDERING_PED_DENSITY_MULTIPLIER_THIS_FRAME", 0x1DF591DA54F2AAC0ull, 0 },   // (float)
        { "_SET_MAX_AMBIENT_PED_DENSITY_MULTIPLIER", 0x370CEFE995818886ull, 0 },   // (float 0..1)
        { "SET_CREATE_RANDOM_COPS",               0xFDB2AC92EFD1974Dull, 0 },   // (bool)
        { "SET_RANDOM_TRAINS",                    0x817D5675EEA93911ull, 0 },   // (bool)
        { "SET_RANDOM_BOATS",                     0xB1C924780BB2BB92ull, 0 },   // (bool)
        { "DISABLE_VEHICLE_DISTANTLIGHTS",        0x2E0E737BE23808C2ull, 0 },   // (bool): the far-away traffic lights
        // Stop the population where it is made, not after (VISE's index, MIT; GTA V's own signatures):
        { "_INSERT_POP_MULTIPLIER_SPHERE",        0x2E89A454BD6A8373ull, 0 },   // (Vector3, radius, ped mult, vehicle mult, bool, bool) -> int
        { "SET_ALL_VEHICLE_GENERATORS_ACTIVE_IN_AREA", 0x62AF3F33444ECB04ull, 0 },   // (Vector3 min, Vector3 max, bool, bool)
        { "_SET_WANTED_SUPPRESSED",               0xBD98CF676638B3A1ull, 0 },   // (bool): the law's flag, no police response
        { "DELETE_VEHICLE",                       0x73B58F071DF56F62ull, 0 },   // (pointer to the 16-byte handle)
        { "FREEZE_ENTITY_POSITION",               0x294E68AB82610485ull, 0 },   // (Entity, bool)
        { "SET_ENTITY_COLLISION",                 0xF6BAC47309907DF6ull, 0 },   // (Entity, bool, bool)
        // Seating (VISE's index, MIT): the entry above is TASK_WARP_PED_INTO_VEHICLE (a task, which the
        // copy's own walking task replaced: the driver was seen walking beside the car).
        { "SET_PED_INTO_VEHICLE",                 0x61E3F9C208A4F29Dull, 0 },   // (Ped, Vehicle, int seat), -1 driver
        { "IS_PED_IN_VEHICLE",                    0xD86446245C11B5F8ull, 0 },   // (Ped, Vehicle, bool) -> bool
        // Smooth sync (gta6-hash-database / gta6.gg signatures): velocity and full rotation of what is followed.
        { "SET_ENTITY_ANGULAR_VELOCITY",          0x6C024422F1CAC1EAull, 0 },   // (Entity, Vector3)
        { "GET_ENTITY_VELOCITY",                  0x27306B56B7FA2D4Eull, 0 },   // (Entity, int 0) -> Vector3
        { "GET_ENTITY_ROTATION",                  0x3CD34B701F635079ull, 0 },   // (Entity, int order) -> Vector3 pitch, roll, yaw
        { "SET_ENTITY_ROTATION",                  0x0121BBE16337CEB2ull, 0 },   // (Entity, Vector3, int order, bool)
        { "IS_PED_JUMPING",                       0xFF5F4068312543A6ull, 0 },   // (Ped) -> bool
        { "SET_POLICE_IGNORE_PLAYER",             0x3CDC5451252F7504ull, 0 },   // (Ped, bool)
        { "GET_BLIP_FROM_ENTITY",                 0x4292902F92D3BE57ull, 0 },   // (Entity) -> Blip
        { "REMOVE_BLIP",                          0xB8555AB50D3C3625ull, 0 },   // (Blip*)
        { "GET_VEHICLE_PED_IS_IN",                0xE5D157829F6B52FEull, 0 },   // (Ped, bool include last) -> Entity
        { "IS_PED_SITTING_IN_ANY_VEHICLE",        0x124601077D955A79ull, 0 },   // (Ped) -> bool
        // The phone (its functions crash the game online): put away as soon as it is out. The game's own scripts
        // call these with these arguments (ScriptHookVI trace).
        { "_GET_MOBILE_PHONE_STATE_FOR_PED",      0xA0567FFC02A30D36ull, 0 },   // (Ped) -> int, -1 when no phone is out
        { "IS_PED_RUNNING_MOBILE_PHONE_TASK",     0x7D0DA88AD501AD08ull, 0 },   // (Ped, 0) -> bool
        { "_DESTROY_MOBILE_PHONE_FOR_PED",        0x90BBF18029130F9Dull, 0 },   // (Ped, int 1, 0)
        { "DISABLE_CONTROL_ACTION",               0xF863094301664992ull, 0 },   // (int pad 0, Hash input, bool), each frame
        { "GET_PED_MONEY",                        0x45784518C096EBA4ull, 0 },   // (Ped) -> int
        // The game's own peds far away (beyond the search below): cleared by area, like the old games' call.
        { "CLEAR_AREA_OF_PEDS",                   0x13EF4B1E67AE2185ull, 0 },   // (Vector3, float radius, int flags)
        // A whole kind of map icon on or off: the game's scripts call it with (f4c36362, 1) and (dcabf580, 0) (trace).
        { "_SET_BLIP_TYPE_ENABLED",               0xF2E464A4CC623307ull, 0 },   // (Hash type, bool)
        // The respawn: the arrival point's ground loaded before the player is let go (fell under the map).
        { "REQUEST_COLLISION_AT_COORD",           0x9D5FCC36F5C8DF0Eull, 0 },   // (Vector3)
        { "HAS_COLLISION_LOADED_AROUND_ENTITY",   0xAD4630A3414E9FF6ull, 0 },   // (Entity) -> bool
    };
    enum NativeId { PLAYER_PED_ID, GET_ENTITY_COORDS, GET_ENTITY_HEADING, GET_ENTITY_HEALTH, GET_ENTITY_MODEL, REQUEST_MODEL,
                    HAS_MODEL_LOADED, VI_CREATE_PED_ASYNC, DOES_ENTITY_EXIST, DELETE_ENTITY, SET_ENTITY_COORDS_NO_OFFSET,
                    SET_ENTITY_HEADING, SET_ENTITY_AS_MISSION_ENTITY, SET_ENTITY_INVINCIBLE, SET_BLOCKING_OF_NON_TEMPORARY_EVENTS,
                    SET_PED_KEEP_TASK, TASK_GO_STRAIGHT_TO_COORD, SET_ENTITY_VISIBLE, SET_ENTITY_VISIBLE_REAL, RESET_ENTITY_ALPHA,
                    GET_VEHICLE_PED_IS_IN, SET_PED_INTO_VEHICLE, SET_ENTITY_VELOCITY, GET_CLOSEST_VEHICLE,
                    SET_PED_DENSITY, SET_SCENARIO_PED_DENSITY, SET_VEHICLE_DENSITY, SET_RANDOM_VEHICLE_DENSITY, SET_PARKED_VEHICLE_DENSITY,
                    SET_MISSION_FLAG, SET_MAX_WANTED_LEVEL, THREAD_ITERATOR_RESET, THREAD_ITERATOR_NEXT, NAME_OF_SCRIPT, ID_OF_THIS_THREAD,
                    TERMINATE_THREAD, SET_ENTITY_HEALTH, GET_ENTITY_MAX_HEALTH, IS_ENTITY_DEAD, RESURRECT_PED, SET_PED_MONEY, HAS_DAMAGED_BY, CLEAR_LAST_DAMAGE,
                    CREATE_ITEMSET, DESTROY_ITEMSET, GET_ITEMSET_SIZE, GET_INDEXED_ITEM_IN_ITEMSET, GET_ENTITIES_NEAR_POINT,
                    GET_VEHICLE_FROM_INDEXED_ITEM, CHANGE_PLAYER_TO_PED, GET_PED_FROM_INDEXED_ITEM,
                    GET_ENTITY_POPULATION_TYPE, GET_RADAR_BLIPS, DOES_BLIP_EXIST, SET_BLIP_SCALE, IS_MISSION_ENTITY, RESET_CAM,
                    VEH_DENSITY_CAP, PARKED_DENSITY_CAP, VEH_DENSITY_ON_ROADS, VEH_POP_BUDGET, CLEAR_AMBIENT_VEHICLES,
                    WANDERING_PED_DENSITY, MAX_AMBIENT_PED_DENSITY, SET_CREATE_RANDOM_COPS, SET_RANDOM_TRAINS, SET_RANDOM_BOATS,
                    DISABLE_DISTANT_LIGHTS, INSERT_POP_SPHERE, GENERATORS_IN_AREA, WANTED_SUPPRESSED, DELETE_VEHICLE, FREEZE_ENTITY, SET_ENTITY_COLLISION, SEAT_PED, IS_PED_IN_VEHICLE,
                    SET_ENTITY_ANGULAR_VELOCITY, GET_ENTITY_VELOCITY, GET_ENTITY_ROTATION, SET_ENTITY_ROTATION, IS_PED_JUMPING,
                    SET_POLICE_IGNORE_PLAYER, GET_BLIP_FROM_ENTITY, REMOVE_BLIP, VEHICLE_PED_IS_IN, IS_PED_SITTING_IN_ANY_VEHICLE,
                    PHONE_STATE, PHONE_TASK, DESTROY_PHONE, DISABLE_CONTROL_ACTION, GET_PED_MONEY, CLEAR_AREA_OF_PEDS, SET_BLIP_TYPE_ENABLED, REQUEST_COLLISION, COLLISION_LOADED, kNatives };
    static_assert(sizeof(g_nat) / sizeof(g_nat[0]) == kNatives, "one hash per NativeId");

    bool g_defaultOutfitRefused = false;   // the model's default outfit refused once: the random look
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
        int delayMs = 200;                // interp_delay_ms=: how far in the past the others are shown
        bool walk = true;                 // motion=glide: placed every frame instead of walking
        bool carRotation = true;          // vehicle_rotation=0: remote vehicles follow the heading only (no pitch/roll)
        bool hideBlips = true;            // hide_blips=0: the game's map icons are left alone
        bool blockPhone = true;           // block_phone=0: the phone can be used online (its functions crash the game)
        std::vector<UINT32> blipTypesOff;  // blip_types_off= (hex, comma separated): map icon types turned off
        float clearRadius = 1000.0f;      // clear_radius= (m): how far around the player the game's own peds and cars go
    } g_set;

    // --- Clock -------------------------------------------------------------------------------------
    // Milliseconds from the performance counter (GetTickCount64 moves in 15.6 ms steps: the others
    // were sampled at uneven times, seen as small jerks), started at GetTickCount64's value so the
    // timers shared with the admin menu still compare.
    struct Clock { LARGE_INTEGER freq{}, start{}; ULONGLONG base = 0; };
    Clock MakeClock()
    {
        Clock c;
        QueryPerformanceFrequency(&c.freq);
        QueryPerformanceCounter(&c.start);
        c.base = GetTickCount64();
        return c;
    }
    ULONGLONG NowMs()
    {
        static const Clock c = MakeClock();   // thread-safe once (network thread and script fiber)
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        return c.base + static_cast<ULONGLONG>((q.QuadPart - c.start.QuadPart) * 1000 / c.freq.QuadPart);
    }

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
            WritePrivateProfileStringW(L"VI-MP", L"interp_delay_ms", L"200", ini.c_str());
            WritePrivateProfileStringW(L"VI-MP", L"motion", L"walk", ini.c_str());
        }
        wchar_t motion[16] = {};
        GetPrivateProfileStringW(L"VI-MP", L"motion", L"walk", motion, 16, ini.c_str());
        g_set.walk = _wcsicmp(motion, L"glide") != 0;
        // The newer keys, written once with their defaults so they can be found in the file.
        if (GetPrivateProfileIntW(L"VI-MP", L"vehicle_rotation", -1, ini.c_str()) == -1)
            WritePrivateProfileStringW(L"VI-MP", L"vehicle_rotation", L"1", ini.c_str());
        if (GetPrivateProfileIntW(L"VI-MP", L"hide_blips", -1, ini.c_str()) == -1)
            WritePrivateProfileStringW(L"VI-MP", L"hide_blips", L"1", ini.c_str());
        g_set.carRotation = GetPrivateProfileIntW(L"VI-MP", L"vehicle_rotation", 1, ini.c_str()) != 0;
        g_set.hideBlips = GetPrivateProfileIntW(L"VI-MP", L"hide_blips", 1, ini.c_str()) != 0;
        if (GetPrivateProfileIntW(L"VI-MP", L"block_phone", -1, ini.c_str()) == -1)
            WritePrivateProfileStringW(L"VI-MP", L"block_phone", L"1", ini.c_str());
        g_set.blockPhone = GetPrivateProfileIntW(L"VI-MP", L"block_phone", 1, ini.c_str()) != 0;
        wchar_t types[512] = {};
        if (!GetPrivateProfileStringW(L"VI-MP", L"blip_types_off", L"", types, 512, ini.c_str()))
        {
            wcscpy_s(types, L"f4c36362,dcabf580");
            WritePrivateProfileStringW(L"VI-MP", L"blip_types_off", types, ini.c_str());
        }
        for (wchar_t* at = types; *at;)
        {
            wchar_t* end = nullptr;
            const unsigned long v = wcstoul(at, &end, 16);
            if (end == at)
                break;
            if (v)
                g_set.blipTypesOff.push_back(static_cast<UINT32>(v));
            at = *end ? end + 1 : end;
        }
        if (GetPrivateProfileIntW(L"VI-MP", L"clear_radius", -1, ini.c_str()) == -1)
            WritePrivateProfileStringW(L"VI-MP", L"clear_radius", L"1000", ini.c_str());
        g_set.clearRadius = static_cast<float>(GetPrivateProfileIntW(L"VI-MP", L"clear_radius", 1000, ini.c_str()));
        if (g_set.clearRadius < 100.0f || g_set.clearRadius > 3000.0f)
            g_set.clearRadius = 1000.0f;
        g_set.drawPeds = GetPrivateProfileIntW(L"VI-MP", L"draw_peds", 1, ini.c_str()) != 0;
        g_set.delayMs = static_cast<int>(GetPrivateProfileIntW(L"VI-MP", L"interp_delay_ms", 200, ini.c_str()));
        if (g_set.delayMs < 0 || g_set.delayMs > 1000)
            g_set.delayMs = 200;
        if (g_set.delayMs == 100)   // the old default, too short online (jerky): the new one, kept in the file
        {
            g_set.delayMs = 200;
            WritePrivateProfileStringW(L"VI-MP", L"interp_delay_ms", L"200", ini.c_str());
        }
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
    // POS fields: x y z heading speed vehicle health owner, then (newer clients) the sender's clock in ms,
    // velocity vx vy vz, rotation rx ry rz (in a vehicle) and flags. Older clients send the first 8 only;
    // the server relays up to 16 numeric fields, so both work together.
    enum : int { kFlagSeated = 1, kFlagJumping = 2, kFlagRotation = 4 };
    struct Snapshot
    {
        ULONGLONG at; float x, y, z, heading, speed; UINT64 vehicle = 0; int health = 1; int owner = 0;   // owner: in that player's vehicle
        float vx = 0, vy = 0, vz = 0, rx = 0, ry = 0, rz = 0;
        bool hasVel = false;
        int flags = 0;
    };
    // What the network thread keeps per other player (under g_lock): the received states, on our clock.
    struct NetRemote
    {
        std::string name;
        std::deque<Snapshot> snaps;   // time order, a second or so
        bool gone = false;
        bool clockKnown = false;
        double clockOffset = 0;       // our clock minus theirs, as low as seen (the fastest packet), drifting up slowly
    };
    // The drawn copy of a player (script fiber only, never under g_lock: the game's natives run on it).
    struct Remote
    {
        std::string name;
        // The drawn copy (script fiber only): asked with _CREATE_PED_OUTFIT_VARIANT, whose task is kept
        // (pinned: strong handle) until the game has made the ped.
        Entity ped{};
        UINT64 model = 0, holder[4]{};
        UINT32 strong = 0;
        ULONGLONG modelAskedAt = 0;
        float blend = 0;              // the gait it was last told (0 standing, 1 walk, 2 run, 3 sprint)
        ULONGLONG nextTask = 0, offSince = 0;
        ULONGLONG taskAt = 0, dzSince = 0, headingAt = 0;
        float taskX = 0, taskY = 0, taskDirX = 0, taskDirY = 0;   // the walk task last given: its target and direction
        bool catchUp = false;
        int velBad = 0;               // frames its vehicle did not move as told (Follow)
        ULONGLONG taskSince = 0, retryAt = 0;
        // Its vehicle (script fiber only): made with the game's vehicle request, found right after, the
        // copy put in the driver's seat, then moved like the player's.
        Entity car{};
        UINT64 carModel = 0;
        ULONGLONG carAskedAt = 0;
        bool carSubmitted = false;
        bool carLost = false;   // asked once and not found: not asked again until they change vehicle
        Entity carBefore[16]{};  // the vehicles of that model already there when it was asked (not it)
        int carBeforeCount = 0;
        float carX = 0, carY = 0, carZ = 0;
        int copyHealth = 0;   // the copy's health as made: anything less was done here (a hit to send)
        bool dead = false;    // shown dead (the player's health at 0), until they are back
        Entity seatedIn{};    // the vehicle the copy was seated in as a passenger
        float seatDz = 0.6f;  // the driver above the vehicle's origin (measured once seated): the position
                              // sent is the driver's, so the vehicle goes this much lower (it floated)
        ULONGLONG seatTryAt = 0, notSeatedSince = 0;
    };

    std::mutex g_lock;
    std::map<int, NetRemote> g_remotes;   // by player id, under g_lock (network side)
    std::map<int, Remote> g_draw;         // by player id, script fiber only (the copies in the game)
    struct Local
    {
        bool valid = false; float x = 0, y = 0, z = 0, heading = 0, speed = 0; ULONGLONG seq = 0; UINT64 vehicle = 0; int health = 1; int owner = 0;
        ULONGLONG at = 0; float vx = 0, vy = 0, vz = 0, rx = 0, ry = 0, rz = 0; int flags = 0;
    } g_local;
    std::deque<std::pair<int, int>> g_hurt;   // HURT from the server: (attacker, damage), for the fiber
    std::deque<std::string> g_hits;           // HIT to send: our shots on the others' copies
    struct WorldCar { int owner; UINT64 model; float x, y, z, heading; };
    std::deque<WorldCar> g_vehIn;             // VEH from the server: vehicles another player made, to make here too
    struct Parked { Entity car; UINT64 model; };   // vehicles the others left (script fiber)
    std::vector<Parked> g_parked;
    Entity g_myCar{}, g_myLastCar{};   // the vehicle this player sits in, and the last one (kept by the world clean-up)
    std::vector<UINT64> g_ownModels;      // this player's own peds' models (never removed near the player)
    std::vector<Entity> g_keepEntities;   // never removed by the world clean-up (admin vehicles, the story ped, our own)
    struct AdminSpawn { float x, y, z; ULONGLONG at; };
    std::vector<AdminSpawn> g_adminSpawns;   // where an admin vehicle was asked: the vehicle found there is kept
    bool SameEntity(const Entity& a, const Entity& b) { return a.valid() && a.type == b.type && a.id == b.id; }   // the vehicle this player sits in (script fiber), never taken for another's
    int g_myId = 0;
    // The admin menu (vimp_admin.inc): this player's role on the server (ROLE: 1 moderator, 2 admin),
    // the server's answers to show (ADMINMSG) and the menu's commands to send (ADMIN). Under g_lock.
    int g_serverRole = 0;
    std::deque<std::string> g_adminIn, g_adminOut;
    volatile bool g_stop = false;
    // The server's world (WORLD): where players arrive and the model every player is drawn with.
    struct WorldInfo
    {
        bool known = false, spawn = false;
        float x = 0, y = 0, z = 0, heading = 0;
        UINT64 model = 0;
        bool ambient = false, story = false;   // the server's world rules (older servers: both off)
        std::vector<std::string> block;        // more scripts to stop, by name
    } g_world;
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
            const ULONGLONG recv = NowMs();
            auto num = [&](size_t i) { return i < f.size() ? static_cast<float>(atof(f[i].c_str())) : 0.0f; };
            Snapshot s{ recv, num(3), num(4), num(5), num(6), num(7), f.size() >= 9 ? _strtoui64(f[8].c_str(), nullptr, 10) : 0,
                        f.size() >= 10 ? atoi(f[9].c_str()) : 1, f.size() >= 11 ? atoi(f[10].c_str()) : 0 };
            const bool timed = f.size() >= 19;   // a newer client: its own clock, velocity, rotation, flags
            ULONGLONG sent = 0;
            if (timed)
            {
                sent = _strtoui64(f[11].c_str(), nullptr, 10);
                s.vx = num(12), s.vy = num(13), s.vz = num(14);
                s.rx = num(15), s.ry = num(16), s.rz = num(17);
                s.flags = atoi(f[18].c_str());
                s.hasVel = true;
            }
            std::lock_guard<std::mutex> l(g_lock);
            NetRemote& r = g_remotes[id];
            if (r.snaps.empty())
                Log("VI-MP: %s is in the game (id %d)", f[2].c_str(), id);
            if (r.name != f[2])
                r.name = f[2];
            r.gone = false;
            if (timed && sent)
            {
                // The time it was taken, on our clock: their clock plus the smallest delay seen (the network's
                // jitter and the server's batching no longer bend the timeline; the 200 ms buffer absorbs them).
                const double sample = static_cast<double>(recv) - static_cast<double>(sent);
                if (!r.clockKnown || fabs(sample - r.clockOffset) > 3000.0)
                    r.clockOffset = sample, r.clockKnown = true;   // first state, or their game restarted
                else if (sample < r.clockOffset)
                    r.clockOffset = sample;
                else
                    r.clockOffset += (sample - r.clockOffset) * 0.002;   // follows a slow clock drift
                s.at = static_cast<ULONGLONG>(static_cast<double>(sent) + r.clockOffset);
            }
            if (!r.snaps.empty() && s.at <= r.snaps.back().at)
            {
                if (r.snaps.back().at - s.at > 1000)
                    r.snaps.clear();   // far older than what we have: a new timeline
                else
                    s.at = r.snaps.back().at + 1;
            }
            r.snaps.push_back(s);
            while (r.snaps.size() > 40)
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
        else if (f[0] == "WORLD" && f.size() >= 6)
        {
            // WORLD <x> <y> <z> <heading> <model key, hex or 0>: the arrival point (none: x y z all 0).
            std::lock_guard<std::mutex> l(g_lock);
            g_world.x = static_cast<float>(atof(f[1].c_str()));
            g_world.y = static_cast<float>(atof(f[2].c_str()));
            g_world.z = static_cast<float>(atof(f[3].c_str()));
            g_world.heading = static_cast<float>(atof(f[4].c_str()));
            g_world.spawn = g_world.x != 0.0f || g_world.y != 0.0f || g_world.z != 0.0f;
            g_world.model = _strtoui64(f[5].c_str(), nullptr, 16);
            g_world.ambient = f.size() >= 7 && f[6] == "1";
            g_world.story = f.size() >= 8 && f[7] == "1";
            g_world.block.clear();
            if (f.size() >= 9)
            {
                std::string name;
                for (const char ch : f[8] + ",")
                    if (ch == ',')
                    {
                        while (!name.empty() && name.back() == ' ')
                            name.pop_back();
                        if (!name.empty())
                            g_world.block.push_back(name);
                        name.clear();
                    }
                    else if (ch != ' ' || !name.empty())
                        name += static_cast<char>(tolower(static_cast<unsigned char>(ch)));
            }
            if (g_world.model)
                g_set.pedModel = g_world.model;   // everyone is drawn with the server's model
            g_world.known = true;
            Log("VI-MP: the server's world: arrival %.1f %.1f %.1f, model %016llX", g_world.x, g_world.y, g_world.z, g_world.model);
        }
        else if (f[0] == "VEH" && f.size() >= 7)
        {
            // VEH <owner id> <model> <x> <y> <z> <heading>: a vehicle another player made (admin menu).
            WorldCar c{ atoi(f[1].c_str()), _strtoui64(f[2].c_str(), nullptr, 10), static_cast<float>(atof(f[3].c_str())),
                        static_cast<float>(atof(f[4].c_str())), static_cast<float>(atof(f[5].c_str())), static_cast<float>(atof(f[6].c_str())) };
            std::lock_guard<std::mutex> l(g_lock);
            if (c.model && c.owner != g_myId && g_vehIn.size() < 64)
                g_vehIn.push_back(c);
        }
        else if (f[0] == "HURT" && f.size() >= 3)
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_hurt.push_back({ atoi(f[1].c_str()), atoi(f[2].c_str()) });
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

    // Connection lost (after having been in): a box over the game, "waiting for the server", with the
    // seconds left before the game closes; gone when the server is back.
    std::atomic<ULONGLONG> g_lostSince{ 0 };

    LRESULT CALLBACK LostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_TIMER)
        {
            const ULONGLONG since = g_lostSince.load();
            HWND game = nullptr;
            EnumWindows([](HWND h, LPARAM out) -> BOOL
            {
                DWORD pid = 0;
                GetWindowThreadProcessId(h, &pid);
                wchar_t cls[64] = {};
                GetClassNameW(h, cls, 64);
                if (pid == GetCurrentProcessId() && IsWindowVisible(h) && !GetWindow(h, GW_OWNER) && wcscmp(cls, L"VI-MP lost") != 0 &&
                    wcscmp(cls, L"VI-MP admin") != 0)
                {
                    *reinterpret_cast<HWND*>(out) = h;
                    return FALSE;
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&game));
            RECT gr{};
            if (!since || !game || !GetWindowRect(game, &gr))
            {
                if (IsWindowVisible(hwnd))
                    ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            const int w = 520, h = 120;
            SetWindowPos(hwnd, HWND_TOPMOST, (gr.left + gr.right - w) / 2, gr.top + (gr.bottom - gr.top) / 3, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (msg == WM_PAINT)
        {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT c;
            GetClientRect(hwnd, &c);
            HBRUSH bg = CreateSolidBrush(RGB(40, 16, 52));
            FillRect(dc, &c, bg);
            DeleteObject(bg);
            HBRUSH pink = CreateSolidBrush(RGB(233, 30, 140));
            RECT bar{ 0, 0, c.right, 3 };
            FillRect(dc, &bar, pink);
            DeleteObject(pink);
            SetBkMode(dc, TRANSPARENT);
            const ULONGLONG since = g_lostSince.load();
            const int left = since ? std::max(0, 15 - static_cast<int>((GetTickCount64() - since) / 1000)) : 15;
            HFONT big = CreateFontW(-24, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Bahnschrift SemiBold Condensed");
            HFONT small = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            HGDIOBJ old = SelectObject(dc, big);
            SetTextColor(dc, RGB(255, 255, 255));
            RECT t{ 20, 14, c.right - 20, 50 };
            DrawTextW(dc, L"CONNECTION LOST  \x2022  CONNEXION PERDUE", -1, &t, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
            SelectObject(dc, small);
            SetTextColor(dc, RGB(255, 190, 225));
            wchar_t line[200];
            swprintf_s(line, L"Waiting for the server: the game closes in %d s.\nEn attente du serveur : le jeu se ferme dans %d s.", left, left);
            RECT r{ 20, 54, c.right - 20, c.bottom - 10 };
            DrawTextW(dc, line, -1, &r, DT_LEFT);
            SelectObject(dc, old);
            DeleteObject(big);
            DeleteObject(small);
            EndPaint(hwnd, &ps);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    DWORD WINAPI LostThread(LPVOID)
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = LostProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"VI-MP lost";
        RegisterClassW(&wc);
        HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, wc.lpszClassName, L"VI-MP", WS_POPUP,
                                    0, 0, 520, 120, nullptr, nullptr, wc.hInstance, nullptr);
        SetTimer(hwnd, 1, 250, nullptr);
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0)
            DispatchMessageW(&m);
        return 0;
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
                    // (The box counted down; the game closes now.)
                    Log("VI-MP: the server %s is gone, the game closes", g_server.c_str());
                    g_stop = true;
                    TerminateProcess(GetCurrentProcess(), 0);
                }
                Log("VI-MP: cannot reach %s, retrying in %lu s", g_server.c_str(), backoff / 1000);
                Sleep(backoff);
                continue;
            }
            backoff = 1000;
            lostAt = 0;
            g_lostSince = 0;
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
                const ULONGLONG now = NowMs();
                if (now >= nextSend)
                {
                    nextSend = (nextSend && now - nextSend < 100) ? nextSend + 50 : now + 50;   // 20 Hz, evenly spaced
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
                    std::deque<std::string> hits;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        hits.swap(g_hits);
                    }
                    for (const std::string& line : hits)
                        alive = alive && SendLine(s, line);
                    if (me.valid && me.seq != sentSeq)
                    {
                        sentSeq = me.seq;
                        // A number the server refuses (nan, inf) would drop the whole line: sent as 0.
                        auto ok = [](float v) { return isfinite(v) ? v : 0.0f; };
                        char line[320];
                        sprintf_s(line, "POS\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%llu\t%d\t%d\t%llu\t%.3f\t%.3f\t%.3f\t%.2f\t%.2f\t%.2f\t%d",
                                  ok(me.x), ok(me.y), ok(me.z), ok(me.heading), ok(me.speed), me.vehicle, me.health, me.owner, me.at, ok(me.vx), ok(me.vy),
                                  ok(me.vz), ok(me.rx), ok(me.ry), ok(me.rz), me.flags);
                        alive = SendLine(s, line);
                    }
                }
            }
            closesocket(s);
            if (!g_stop)
            {
                Log("VI-MP: connection to %s lost, reconnecting", g_server.c_str());
                lostAt = GetTickCount64();
                g_lostSince = lostAt;
                static bool boxStarted = false;
                if (!boxStarted)
                {
                    boxStarted = true;
                    if (HANDLE t = CreateThread(nullptr, 0, LostThread, nullptr, 0, nullptr))
                        CloseHandle(t);
                }
                std::lock_guard<std::mutex> l(g_lock);
                for (auto& [id, r] : g_remotes)
                    r.gone = true;
            }
        }
        return 0;
    }

    // --- Interpolation: the state 'delay' ms in the past ---------------------------------------------
    // Headings are radians in this game (GET_ENTITY_HEADING): the shortest way round, over 2 pi. The old
    // degree formula turned the long way when the heading went past 0 / 2 pi: the copies spun round.
    constexpr float kTwoPi = 6.28318531f;
    float AngleDiff(float a, float b, float period)   // b - a, the shortest way, in (-period/2, period/2]
    {
        float d = fmodf(b - a, period);
        if (d > period * 0.5f)
            d -= period;
        else if (d <= -period * 0.5f)
            d += period;
        return d;
    }
    float LerpAngle(float a, float b, float t) { return a + AngleDiff(a, b, kTwoPi) * t; }

    // GET_ENTITY_ROTATION's unit is not documented: degrees as soon as a value past 2 pi is seen.
    std::atomic<bool> g_rotDegrees{ false };
    float RotPeriod() { return g_rotDegrees.load() ? 360.0f : kTwoPi; }
    void SeeRotation(float x, float y, float z)
    {
        if (fabsf(x) > 6.5f || fabsf(y) > 6.5f || fabsf(z) > 6.5f)
            g_rotDegrees = true;
    }

    // A snapshot's velocity: sent by newer clients, else from the one before it.
    void VelocityOf(const std::deque<Snapshot>& snaps, size_t i, float& vx, float& vy, float& vz)
    {
        const Snapshot& b = snaps[i];
        if (b.hasVel)
        {
            vx = b.vx, vy = b.vy, vz = b.vz;
            return;
        }
        vx = vy = vz = 0;
        if (i == 0)
            return;
        const Snapshot& a = snaps[i - 1];
        const float dt = b.at > a.at ? (b.at - a.at) / 1000.0f : 0.0f;
        if (dt > 0.0f && dt < 1.5f)
            vx = (b.x - a.x) / dt, vy = (b.y - a.y) / dt, vz = (b.z - a.z) / dt;
    }

    // The state at time 'at' (our clock): between the two snapshots around it (a cubic curve through both
    // positions and velocities when the velocities are known, a straight line otherwise); past the newest
    // one (a late packet), carried on along its velocity for 250 ms, then held.
    bool Sample(const std::deque<Snapshot>& snaps, ULONGLONG at, Snapshot& out)
    {
        if (snaps.empty())
            return false;
        if (at <= snaps.front().at)
        {
            out = snaps.front();
            VelocityOf(snaps, 0, out.vx, out.vy, out.vz);
            return true;
        }
        for (size_t i = 1; i < snaps.size(); ++i)
            if (snaps[i].at >= at)
            {
                const Snapshot& a = snaps[i - 1];
                const Snapshot& b = snaps[i];
                const float span = b.at > a.at ? static_cast<float>(b.at - a.at) : 0.0f;
                const float t = span > 0.0f ? static_cast<float>(at - a.at) / span : 1.0f;
                float avx, avy, avz, bvx, bvy, bvz;
                VelocityOf(snaps, i - 1, avx, avy, avz);
                VelocityOf(snaps, i, bvx, bvy, bvz);
                out = b;
                out.at = at;
                const float dt = span / 1000.0f;
                if (a.hasVel && b.hasVel && dt > 0.0f && dt <= 0.3f)
                {
                    // Hermite: passes through both states with their velocities (no corner every 50 ms).
                    const float t2 = t * t, t3 = t2 * t;
                    const float h00 = 2 * t3 - 3 * t2 + 1, h10 = t3 - 2 * t2 + t, h01 = -2 * t3 + 3 * t2, h11 = t3 - t2;
                    out.x = h00 * a.x + h10 * dt * avx + h01 * b.x + h11 * dt * bvx;
                    out.y = h00 * a.y + h10 * dt * avy + h01 * b.y + h11 * dt * bvy;
                    out.z = h00 * a.z + h10 * dt * avz + h01 * b.z + h11 * dt * bvz;
                }
                else
                {
                    out.x = a.x + (b.x - a.x) * t;
                    out.y = a.y + (b.y - a.y) * t;
                    out.z = a.z + (b.z - a.z) * t;
                }
                out.vx = avx + (bvx - avx) * t;
                out.vy = avy + (bvy - avy) * t;
                out.vz = avz + (bvz - avz) * t;
                out.heading = LerpAngle(a.heading, b.heading, t);
                out.speed = a.speed + (b.speed - a.speed) * t;
                if ((a.flags & kFlagRotation) && (b.flags & kFlagRotation))
                {
                    const float period = RotPeriod();
                    out.rx = a.rx + AngleDiff(a.rx, b.rx, period) * t;
                    out.ry = a.ry + AngleDiff(a.ry, b.ry, period) * t;
                    out.rz = a.rz + AngleDiff(a.rz, b.rz, period) * t;
                }
                return true;
            }
        out = snaps.back();
        VelocityOf(snaps, snaps.size() - 1, out.vx, out.vy, out.vz);
        const float ahead = static_cast<float>(std::min<ULONGLONG>(at - out.at, 250)) / 1000.0f;
        out.x += out.vx * ahead;
        out.y += out.vy * ahead;
        out.z += out.vz * ahead;
        out.at = at;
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
        // Not invincible: shots on the copy are measured (Fight) and sent to the player, its health put back.
        r.copyHealth = N(GET_ENTITY_HEALTH) ? invoke<int>(N(GET_ENTITY_HEALTH), r.ped) : 0;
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
        // The outfit: the model's default one (variant flag 0, outfit 0, 0: VISE's ped-spawning notes), so
        // the character looks the same for everyone, every time. The title's own cells (variant 1, outfit
        // 0, -15793149) gave a random everyday look per spawn; kept as the fallback if the game refuses.
        const bool fixedLook = !g_defaultOutfitRefused;
        nativePush64(fixedLook ? 0 : 1);
        nativePush64(0);
        nativePush64(1);
        nativePush64(0);
        nativePush64(0);
        nativePush64(fixedLook ? 0 : static_cast<UINT32>(-15793149));
        nativePush64(1);
        nativePush64(0);
        nativePush64(0);
        nativePush64(token);
        const UINT64 task = *nativeCall();
        if (task < 0x10000 || !Readable(task, 0x40))
        {
            Log("VI-MP: the game refused to make %s's ped (task %llx), trying again in 10 s", r.name.c_str(), task);
            if (fixedLook)
            {
                g_defaultOutfitRefused = true;
                Log("VI-MP: the default outfit was refused, back to the game's own (random) look");
                r.retryAt = now + 1000;
                return;
            }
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

    // --- Walking -------------------------------------------------------------------------------------
    // The copy walks, runs or sprints with the game's own animations (TASK_GO_STRAIGHT_TO_COORD) toward a
    // point 0.8 s ahead of where its player is shown. The task is given again only when it is needed: the
    // gait changes, the direction turns by more than 20 degrees, the copy gets near the point given, or
    // every 2.5 s; giving it every 150 ms restarted the walk animation (seen as a walk in a loop). The gait
    // has margins so it does not flicker at a boundary; one gait faster while more than 1.5 m behind.
    // Small errors are left to the walk itself; 2.5 m behind while moving: pulled along a few cm a frame;
    // put in place at once only when 12 m off, 2.5 m above or below for 0.4 s, or stuck 3 s off a standing
    // player's spot.
    constexpr float kFast = 8.5f;   // m/s: faster than any run (in a vehicle): placed every frame, not walked
    constexpr float kLead = 0.8f, kSnapFar = 12.0f, kSnapDz = 2.5f;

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

    float GaitFor(float speed, float was)
    {
        // Walk up to 2.6 m/s (back to walk under 2.2), run up to 5.6 (back under 5.0), sprint beyond.
        const float walkMax = was >= 2.0f ? 2.2f : 2.6f;
        const float runMax = was >= 3.0f ? 5.0f : 5.6f;
        return speed > runMax ? 3.0f : speed > walkMax ? 2.0f : 1.0f;
    }

    void Move(Remote& r, const Snapshot& t, ULONGLONG now)
    {
        const Vector3 cur = invoke<Vector3>(N(GET_ENTITY_COORDS), r.ped, false);
        const float vx = t.vx, vy = t.vy;
        const float speed = sqrtf(vx * vx + vy * vy);
        const float dx = t.x - cur.x, dy = t.y - cur.y, dz = t.z - cur.z;
        const float horiz = sqrtf(dx * dx + dy * dy);
        // Standing or moving, with a margin (0.7 m/s to start, 0.35 to stop).
        const bool moving = r.blend > 0 ? speed >= 0.35f : speed >= 0.7f;
        float blend = 0, behind = 0;
        if (moving)
        {
            const float base = GaitFor(speed, r.catchUp ? r.blend - 1.0f : r.blend);
            const float ux = vx / speed, uy = vy / speed;
            behind = dx * ux + dy * uy;
            r.catchUp = r.catchUp ? behind > 0.5f : behind > 1.5f;
            blend = base;
            if (r.catchUp)
                blend = fminf(base + 1.0f, 3.0f);
            else if (behind < -1.2f)
                blend = fmaxf(base - 1.0f, 1.0f);
        }
        else
            r.catchUp = false;
        // Off by a lot: put there.
        r.dzSince = fabsf(dz) > kSnapDz ? (r.dzSince ? r.dzSince : now) : 0;
        r.offSince = (blend == 0 && horiz > 0.6f) ? (r.offSince ? r.offSince : now) : 0;
        if (horiz > kSnapFar || (r.dzSince && now - r.dzSince > 400) || (r.offSince && now - r.offSince > 3000))
        {
            Place(r.ped, t);
            r.blend = 0;
            r.offSince = r.dzSince = 0;
            r.taskAt = 0;
            r.catchUp = false;
            return;
        }
        // Far behind a moving player (a sprint cannot catch up): pulled along, at most 6 cm a frame.
        if (blend > 0 && horiz > 2.5f)
        {
            const float step = fminf(horiz - 2.0f, 0.06f) / horiz;
            invokeVoid(N(SET_ENTITY_COORDS_NO_OFFSET), r.ped, Vector3{ cur.x + dx * step, cur.y + dy * step, cur.z, 0 }, false, false, 0, -1.0f);
        }
        if (blend > 0)
        {
            const float ax = t.x + vx * kLead, ay = t.y + vy * kLead;
            float dirX = ax - cur.x, dirY = ay - cur.y;
            const float len = sqrtf(dirX * dirX + dirY * dirY);
            if (len > 0.01f)
                dirX /= len, dirY /= len;
            const bool settled = r.taskAt && now - r.taskAt > 250;
            const float nearGiven = sqrtf((r.taskX - cur.x) * (r.taskX - cur.x) + (r.taskY - cur.y) * (r.taskY - cur.y));
            const bool need = blend != r.blend || !r.taskAt ||
                              (settled && len > 1.0f && dirX * r.taskDirX + dirY * r.taskDirY < 0.94f) ||   // turned > 20 degrees
                              (settled && nearGiven < 1.5f) ||                                               // about to arrive and stop
                              now - r.taskAt > 2500;
            if (need)
            {
                GoTo(r.ped, ax, ay, t.z, blend);
                r.taskAt = now;
                r.taskX = ax, r.taskY = ay, r.taskDirX = dirX, r.taskDirY = dirY;
            }
        }
        else if (r.blend > 0 || (horiz > 0.6f && (!r.taskAt || now - r.taskAt > 1000)))
        {
            GoTo(r.ped, t.x, t.y, t.z, 1.0f);   // just stopped, or a little off: walks to exactly where they stand
            r.taskAt = now;
            r.taskX = t.x, r.taskY = t.y, r.taskDirX = r.taskDirY = 0;
        }
        else if (horiz <= 0.6f && now - r.headingAt > 500 && N(GET_ENTITY_HEADING) &&
                 fabsf(AngleDiff(invoke<float>(N(GET_ENTITY_HEADING), r.ped), t.heading, kTwoPi)) > 0.3f)
        {
            invokeVoid(N(SET_ENTITY_HEADING), r.ped, t.heading);   // standing: turned to face the same way
            r.headingAt = now;
        }
        r.blend = blend;
    }

    bool CarStep(int id, Remote& r, const Snapshot& s, ULONGLONG now);

    // The server's character for this player too (not Lucia or Jason): a ped of that model is made where
    // the player stands (as the others' copies are), the player is handed to it and the story character's
    // ped hidden. Again if the game gives the story character back (a respawn); five tries at most.
    bool g_ownModelDone = false;   // this player is the server's character (or will not be)

    void OwnModel(const Entity& ped, const Vector3& p, float heading, ULONGLONG now)
    {
        static Remote self;
        static int tries = 0;
        static ULONGLONG nextCheck = 0;
        UINT64 want;
        {
            std::lock_guard<std::mutex> l(g_lock);
            want = g_world.model;
        }
        static bool storyNoted = false;
        if (!storyNoted && N(GET_ENTITY_MODEL))
        {
            storyNoted = true;
            g_ownModels.push_back(invoke<UINT64>(N(GET_ENTITY_MODEL), ped));   // the story character this player started as
        }
        if (!want || !N(CHANGE_PLAYER_TO_PED) || !N(GET_ENTITY_MODEL) || tries >= 5)
        {
            g_ownModelDone = true;
            return;
        }
        if (!self.ped.valid() && !self.strong)
        {
            if (now < nextCheck)
                return;
            nextCheck = now + 2000;
            if (invoke<UINT64>(N(GET_ENTITY_MODEL), ped) == want)
            {
                g_ownModelDone = true;
                return;
            }
        }
        self.name = "this player";
        self.model = want;
        if (!self.ped.valid())
        {
            Spawn(0, self, Snapshot{ now, p.x, p.y, p.z, heading, 0 }, now);
            if (self.ped.valid())
                g_keepEntities.push_back(self.ped);
            return;
        }
        ++tries;
        Entity made = self.ped;
        self.ped = Entity{};
        g_keepEntities.push_back(made);   // never taken for a passer-by by the clean-up
        g_keepEntities.push_back(ped);    // the story character's ped (hidden, kept)
        g_ownModels.push_back(want);
        g_ownModels.push_back(invoke<UINT64>(N(GET_ENTITY_MODEL), ped));
        const bool ok = (invoke<int>(N(CHANGE_PLAYER_TO_PED), 0, made, 0, 1, 1) & 0xFF) != 0;
        Log("VI-MP: this player is now model %016llX (%s, try %d)", want, ok ? "switched" : "the game refused", tries);
        if (ok)
        {
            // The story character's ped stays (deleting the game's own character can break its scripts),
            // hidden where it stood.
            if (N(SET_ENTITY_VISIBLE))
                invokeVoid(N(SET_ENTITY_VISIBLE), ped, false);
            if (N(SET_ENTITY_INVINCIBLE))
                invokeVoid(N(SET_ENTITY_INVINCIBLE), made, false);
            // The camera put behind the new character (it stayed where the old one looked until the player moved).
            if (N(RESET_CAM))
                invokeVoid(N(RESET_CAM));
        }
        else
            DeletePed(made);
    }

    // Fights (script fiber, g_lock taken only to queue a hit): the copy shows the player's death (health 0: it falls and stays) and comes
    // back with them. A drop of the copy's health was done in this game: sent to the player (HIT), and
    // the copy's health put back, the player's own game deciding. True while shown dead.
    bool Fight(int id, Remote& r, const Snapshot& s)
    {
        if (!N(SET_ENTITY_HEALTH) || !N(GET_ENTITY_HEALTH))
            return false;
        if (s.health <= 0)
        {
            if (!r.dead)
            {
                r.dead = true;
                invokeVoid(N(SET_ENTITY_HEALTH), r.ped, 0, 0);
                Log("VI-MP: %s is dead", r.name.c_str());
            }
            return true;
        }
        if (r.dead)
        {
            r.dead = false;   // back: a new copy where they respawned
            DeletePed(r.ped);
            r.car = Entity{};
            return true;
        }
        const int hp = invoke<int>(N(GET_ENTITY_HEALTH), r.ped);
        if (r.copyHealth > 0 && hp < r.copyHealth)
        {
            // Only what this player did (the copy also loses health on its own: falls, being placed);
            // without the check, a hit of 1 now and then killed the other player in the end.
            Entity me{};
            if (N(PLAYER_PED_ID))
                me = invoke<Entity>(N(PLAYER_PED_ID));
            const bool byMe = N(HAS_DAMAGED_BY) && me.valid() && invoke<bool>(N(HAS_DAMAGED_BY), r.ped, me, true);
            if (N(CLEAR_LAST_DAMAGE))
                invokeVoid(N(CLEAR_LAST_DAMAGE), r.ped);
            const int damage = r.copyHealth - hp;
            if (byMe && damage >= 2)
            {
                std::lock_guard<std::mutex> l(g_lock);
                g_hits.push_back("HIT\t" + std::to_string(id) + "\t" + std::to_string(damage));
            }
            if (hp <= 0 || (N(IS_ENTITY_DEAD) && invoke<bool>(N(IS_ENTITY_DEAD), r.ped)))
            {
                DeletePed(r.ped);   // dead here: made again, the player's game says if they died
                r.car = Entity{};
                return true;
            }
            invokeVoid(N(SET_ENTITY_HEALTH), r.ped, r.copyHealth, 0);
            const int back = invoke<int>(N(GET_ENTITY_HEALTH), r.ped);
            if (back < r.copyHealth && back > 0)
                r.copyHealth = back;   // the health could not be put back: the same loss not counted again
        }
        return false;
    }

    // This player's side (script fiber): the others' hits taken, the health sent; dead 8 s with no
    // respawn from the game: back on their feet at the server's arrival point (or where they fell).
    int LocalFight(const Entity& ped, ULONGLONG now)
    {
        static ULONGLONG deadSince = 0;
        if (!N(GET_ENTITY_HEALTH) || !N(SET_ENTITY_HEALTH))
            return 1;
        std::deque<std::pair<int, int>> hurt;
        WorldInfo w;
        {
            std::lock_guard<std::mutex> l(g_lock);
            hurt.swap(g_hurt);
            w = g_world;
        }
        int hp = invoke<int>(N(GET_ENTITY_HEALTH), ped);
        for (const auto& [attacker, damage] : hurt)
            if (hp > 0)
            {
                hp = hp > damage ? hp - damage : 0;
                invokeVoid(N(SET_ENTITY_HEALTH), ped, hp, 0);
                Log("VI-MP: hit by player %d (%d), health %d", attacker, damage, hp);
            }
        const bool dead = hp <= 0 || (N(IS_ENTITY_DEAD) && invoke<bool>(N(IS_ENTITY_DEAD), ped));
        // Death: the game's own respawn is let happen (it moves the player, often far away); once alive
        // again, the player is put at the server's arrival point (in the tests the game put them elsewhere
        // while the others saw them at the arrival point). The game not respawning within 15 s: brought
        // back here.
        // The game's respawn goes on after the player is alive (it fades and moves them to its own place a
        // moment later): for 12 s, a player more than 30 m from the arrival point is put back there (every
        // 0.5 s, 8 times at most). Only once it is quiet does the player stay where they walk.
        static bool wasDead = false, frozen = false;
        static ULONGLONG holdUntil = 0, nextHold = 0;
        static int holds = 0;
        if (!dead)
        {
            deadSince = 0;
            if (wasDead)
            {
                wasDead = false;
                holdUntil = now + 12000;
                nextHold = now;
                holds = 0;
                Log("VI-MP: alive again, put at the server's arrival point");
            }
            // Held still at the arrival point until the ground there is loaded (else the player fell under the map
            // until the game's own fall check put them back).
            if (frozen && (!holdUntil || now >= holdUntil || (N(COLLISION_LOADED) && invoke<bool>(N(COLLISION_LOADED), ped))))
            {
                frozen = false;
                if (N(FREEZE_ENTITY))
                    invokeVoid(N(FREEZE_ENTITY), ped, false);
            }
            if (w.spawn && holdUntil && now < holdUntil && now >= nextHold && holds < 20)
            {
                nextHold = now + 500;
                const Vector3 at = invoke<Vector3>(N(GET_ENTITY_COORDS), ped, false);
                const float d2 = (at.x - w.x) * (at.x - w.x) + (at.y - w.y) * (at.y - w.y) + (at.z - w.z) * (at.z - w.z);
                const bool fell = at.z < w.z - 5.0f && (at.x - w.x) * (at.x - w.x) + (at.y - w.y) * (at.y - w.y) < 30.0f * 30.0f;
                if (d2 > 30.0f * 30.0f || fell || holds == 0)
                {
                    ++holds;
                    if (N(REQUEST_COLLISION))
                        invokeVoid(N(REQUEST_COLLISION), Vector3{ w.x, w.y, w.z, 0 });
                    invokeVoid(N(SET_ENTITY_COORDS_NO_OFFSET), ped, Vector3{ w.x, w.y, w.z + 0.5f, 0 }, false, false, 0, -1.0f);
                    if (N(SET_ENTITY_HEADING))
                        invokeVoid(N(SET_ENTITY_HEADING), ped, w.heading);
                    if (N(RESET_CAM))
                        invokeVoid(N(RESET_CAM));
                    if (N(FREEZE_ENTITY) && N(COLLISION_LOADED) && !invoke<bool>(N(COLLISION_LOADED), ped))
                    {
                        invokeVoid(N(FREEZE_ENTITY), ped, true);
                        frozen = true;
                    }
                    if (holds > 1)
                        Log(fell ? "VI-MP: the respawned player fell under the map: put back at the arrival point"
                                 : "VI-MP: the game moved the respawned player (%.0f m away): put back at the arrival point", sqrtf(d2));
                }
            }
            else if (now >= holdUntil)
                holdUntil = 0;
            return hp > 0 ? hp : 1;
        }
        wasDead = true;
        if (!deadSince)
            deadSince = now;
        else if (now - deadSince > 15000 && N(RESURRECT_PED))
        {
            deadSince = 0;
            invokeVoid(N(RESURRECT_PED), ped);
            const int full = N(GET_ENTITY_MAX_HEALTH) ? invoke<int>(N(GET_ENTITY_MAX_HEALTH), ped) : 200;
            invokeVoid(N(SET_ENTITY_HEALTH), ped, full > 0 ? full : 200, 0);
            Log("VI-MP: no respawn from the game after 15 s: brought back");
        }
        return 0;
    }

    // The story's scripts stopped when story = off: missions and what they put on the map. Names known
    // from the title's scripts, plus the server's block_scripts. Lower case; a trailing * matches a prefix.
    const char* const kStoryScripts[] = {
        "mission_triggerer*", "missiontrigger*", "mission_launcher*", "flow_controller*", "main_flow*", "story_*",
        "random_event*", "randomevent*", "re_*", "blip_controller*", "ambient_blips*", "map_blips*", "launcher_*",
    };

    // A script's name from GET_NAME_OF_SCRIPT_WITH_THIS_ID: a text pointer in GTA V, maybe a name hash in
    // this title (the first try read one as a pointer and stopped the plugin). Read under a guard: a
    // readable printable text is the name, anything else is shown as its hash ("0x33CD097C").
    bool ReadScriptName(UINT64 value, char* out, size_t size)
    {
        // Checked first without touching it (a fault, even caught, shows as an error in the debug log):
        // a hash is no address; an address must be committed, readable memory.
        if (value < 0x100000000ull)
            return false;
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(value), &mi, sizeof(mi)) || mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            !(mi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
            return false;
        __try
        {
            const char* p = reinterpret_cast<const char*>(value);
            size_t i = 0;
            for (; i + 1 < size && p[i]; ++i)
            {
                const unsigned char ch = static_cast<unsigned char>(p[i]);
                if (ch < 32 || ch > 126)
                    return false;
                out[i] = p[i];
            }
            out[i] = 0;
            return i > 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool NameMatches(const std::string& name, const std::string& pattern)
    {
        if (!pattern.empty() && pattern.back() == '*')
            return name.compare(0, pattern.size() - 1, pattern, 0, pattern.size() - 1) == 0;
        return name == pattern;
    }

    int EntitiesNearGuarded(float x, float y, float z, float radius, int type, Entity* out, int max);
    bool StopPopulationGuarded(bool sphere, int* sphereId);
    bool ClearAreaOfPedsGuarded(float x, float y, float z, float radius);

    // ambient_peds = off: the game's own passers-by and traffic, parked cars included, removed around the
    // player twice a second (the densities at 0 do not stop all of them: they came back as the player
    // moved). Never the player, the others' copies, their vehicles or a vehicle someone sits in. Which
    // population types the game uses is logged once in a while (to tune it).
    std::vector<Entity> g_hiddenAmbient;   // the game's own that DELETE_ENTITY would not take, hidden instead
    std::vector<Entity> g_hiddenMission;   // scripts' own peds (story off), hidden in place, never deleted

    void HideAmbient(const Entity& e, bool sink)
    {
        if (N(SET_ENTITY_VISIBLE))
            invokeVoid(N(SET_ENTITY_VISIBLE), e, false);
        if (N(SET_ENTITY_VISIBLE_REAL))
            invokeVoid(N(SET_ENTITY_VISIBLE_REAL), e, false, false);
        if (N(SET_ENTITY_COLLISION))
            invokeVoid(N(SET_ENTITY_COLLISION), e, false, false);
        if (sink)
        {
            const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), e, false);
            invokeVoid(N(SET_ENTITY_COORDS_NO_OFFSET), e, Vector3{ c.x, c.y, c.z - 500.0f, 0 }, false, false, 0, -1.0f);
        }
    }

    // A hidden one the player got into: shown again and no longer looked after (it was hidden again with the
    // player inside: the player went invisible and the car vanished).
    void UnhideAmbient(const Entity& e)
    {
        if (N(FREEZE_ENTITY))
            invokeVoid(N(FREEZE_ENTITY), e, false);
        if (N(SET_ENTITY_COLLISION))
            invokeVoid(N(SET_ENTITY_COLLISION), e, true, true);
        if (N(SET_ENTITY_VISIBLE))
            invokeVoid(N(SET_ENTITY_VISIBLE), e, true);
        if (N(SET_ENTITY_VISIBLE_REAL))
            invokeVoid(N(SET_ENTITY_VISIBLE_REAL), e, true, false);
    }

    // The hidden ones, every 2 s: gone ones dropped, the rest hidden again (and sunk again if back above).
    void KeepHidden(ULONGLONG now, float playerZ)
    {
        // The player's vehicle is never one of them (checked every call, not only every 2 s).
        for (std::vector<Entity>* list : { &g_hiddenAmbient, &g_hiddenMission })
            list->erase(std::remove_if(list->begin(), list->end(),
                                       [](const Entity& e) {
                                           const bool mine = (g_myCar.valid() && SameEntity(e, g_myCar)) || (g_myLastCar.valid() && SameEntity(e, g_myLastCar));
                                           if (mine)
                                               UnhideAmbient(e);
                                           return mine;
                                       }),
                        list->end());
        static ULONGLONG next = 0;
        if (now < next)
            return;
        next = now + 2000;
        g_hiddenAmbient.erase(std::remove_if(g_hiddenAmbient.begin(), g_hiddenAmbient.end(), [](const Entity& e) { return !Exists(e); }),
                              g_hiddenAmbient.end());
        g_hiddenMission.erase(std::remove_if(g_hiddenMission.begin(), g_hiddenMission.end(), [](const Entity& e) { return !Exists(e); }),
                              g_hiddenMission.end());
        for (const Entity& e : g_hiddenMission)
            HideAmbient(e, false);
        for (const Entity& e : g_hiddenAmbient)
        {
            const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), e, false);
            HideAmbient(e, c.z > playerZ - 200.0f);
        }
    }

    void ClearAmbient(ULONGLONG now, bool story)
    {
        static ULONGLONG next = 0, nextLog = 0;
        static bool broken = false;
        if (broken || now < next || !N(CREATE_ITEMSET) || !N(GET_ENTITIES_NEAR_POINT) || !N(GET_ENTITY_POPULATION_TYPE) || !N(PLAYER_PED_ID))
            return;
        // Not before the player is settled as the server's character, plus 5 s: removing the game's
        // entities in the same frame as the arrival crashed the game (54 at once).
        static ULONGLONG settledAt = 0;
        if (!g_ownModelDone)
            return;
        if (!settledAt)
            settledAt = now;
        if (now - settledAt < 5000)
            return;
        next = now + 150;
        int budget = 16;   // a few per pass, never a wave; passes every 150 ms (500 ms with 8 could not keep up:
                           // the game's traffic is population type 6, which its density settings do not stop)
        const Entity me = invoke<Entity>(N(PLAYER_PED_ID));
        if (!me.valid())
            return;
        const Vector3 p = invoke<Vector3>(N(GET_ENTITY_COORDS), me, false);
        KeepHidden(now, p.z);
        // Every 3 s, the game's own peds cleared by area, far beyond the search (players' copies are mission
        // entities: not touched). Under a guard: a fault turns it off.
        static ULONGLONG nextArea = 0;
        static bool areaBroken = false, areaLogged = false;
        if (!areaBroken && N(CLEAR_AREA_OF_PEDS) && now >= nextArea)
        {
            nextArea = now + 3000;
            if (!ClearAreaOfPedsGuarded(p.x, p.y, p.z, g_set.clearRadius * 3.0f))
            {
                areaBroken = true;
                Log("VI-MP: world: clearing far peds by area faulted, off until restart");
            }
            else if (!areaLogged)
            {
                areaLogged = true;
                Log("VI-MP: world: far peds cleared by area every 3 s (%.0f m)", g_set.clearRadius * 3.0f);
            }
        }
        std::vector<Entity> keep{ me, g_myCar, g_myLastCar };
        keep.insert(keep.end(), g_keepEntities.begin(), g_keepEntities.end());
        g_adminSpawns.erase(std::remove_if(g_adminSpawns.begin(), g_adminSpawns.end(), [&](const AdminSpawn& a) { return now - a.at > 15000; }),
                            g_adminSpawns.end());
        for (const auto& [id, r] : g_draw)
        {
            keep.push_back(r.ped);
            keep.push_back(r.car);
        }
        for (const Parked& pk : g_parked)
            keep.push_back(pk.car);
        int byType[16]{}, removed = 0, hiddenNow = 0;
        for (int type : { 2, 1 })
        {
            static Entity found[512];
            memset(found, 0, sizeof(found));
            const int n = EntitiesNearGuarded(p.x, p.y, p.z, g_set.clearRadius, type, found, 512);
            if (n < 0)
            {
                broken = true;
                Log("VI-MP: world: the search near the player faulted, ambient removal off until restart");
                return;
            }
            for (int i = 0; i < n; ++i)
            {
                bool known = false;
                for (const Entity& k : keep)
                    known = known || SameEntity(k, found[i]);
                for (const Entity& k : g_hiddenAmbient)
                    known = known || SameEntity(k, found[i]);
                for (const Entity& k : g_hiddenMission)
                    known = known || SameEntity(k, found[i]);
                if (known)
                    continue;
                // A vehicle an admin just asked for (/car): kept from now on.
                if (type == 2 && !g_adminSpawns.empty())
                {
                    const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), found[i], false);
                    bool asked = false;
                    for (const AdminSpawn& a : g_adminSpawns)
                        asked = asked || (c.x - a.x) * (c.x - a.x) + (c.y - a.y) * (c.y - a.y) < 64.0f;
                    if (asked)
                    {
                        g_keepEntities.push_back(found[i]);
                        continue;
                    }
                }
                const int pop = invoke<int>(N(GET_ENTITY_POPULATION_TYPE), found[i]);
                ++byType[pop >= 0 && pop < 16 ? pop : 15];
                // Everything of the game's own: passers-by, scenario peds, traffic, parked cars, police
                // (only the players, their vehicles and admin vehicles stay). Never a script's own entity
                // (a mission entity: the game's scripts hold it), a few per pass.
                // Near the player (10 m), a ped of this player's own models (the server's character, the hidden
                // story character) is never touched, whatever handle the game gives it back (the player vanished
                // when one went). Before, every ped within 10 m was left: passers-by stayed beside the player.
                if (type == 1)
                {
                    const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), found[i], false);
                    if ((c.x - p.x) * (c.x - p.x) + (c.y - p.y) * (c.y - p.y) + (c.z - p.z) * (c.z - p.z) < 100.0f)
                    {
                        const UINT64 m = N(GET_ENTITY_MODEL) ? invoke<UINT64>(N(GET_ENTITY_MODEL), found[i]) : 0;
                        bool own = !m;
                        for (const UINT64 k : g_ownModels)
                            own = own || k == m;
                        if (own)
                            continue;
                    }
                }
                // A script's own entity (mission entity: police patrols, story characters) is not deleted (its
                // script holds it), but with the story off it is hidden where it stands: invisible, no
                // collision, frozen (looked after every 2 s).
                if (N(IS_MISSION_ENTITY) && invoke<bool>(N(IS_MISSION_ENTITY), found[i]))
                {
                    // Vehicles too: the scripts' scenario traffic (motorbikes, tractors, police cars) is theirs.
                    if (!story && g_hiddenMission.size() < 2048)
                    {
                        HideAmbient(found[i], false);
                        if (N(FREEZE_ENTITY))
                            invokeVoid(N(FREEZE_ENTITY), found[i], true);
                        g_hiddenMission.push_back(found[i]);
                        ++hiddenNow;
                    }
                    continue;
                }
                if (budget-- > 0)
                {
                    // The game deletes only what a script owns: taken first as this script's entity. The 2,704
                    // "removed" in 30 s with as many still around showed DELETE_ENTITY alone did nothing.
                    Entity e = found[i];
                    if (N(SET_ENTITY_AS_MISSION_ENTITY))
                        invokeVoid(N(SET_ENTITY_AS_MISSION_ENTITY), e, true, true);
                    if (type == 2 && N(DELETE_VEHICLE))
                    {
                        alignas(16) UINT64 handle[2] = { e.type, e.id };
                        invokeVoid(N(DELETE_VEHICLE), reinterpret_cast<UINT64>(handle));
                    }
                    if (Exists(found[i]))
                        DeletePed(e);   // DELETE_ENTITY: any entity
                    if (!Exists(found[i]))
                        ++removed;
                    else
                    {
                        // Still there: hidden, frozen and put under the map; looked after below (the game moved
                        // some back into view: police cars were still seen).
                        HideAmbient(found[i], true);
                        g_hiddenAmbient.push_back(found[i]);
                        if (g_hiddenAmbient.size() > 4096)
                            g_hiddenAmbient.erase(g_hiddenAmbient.begin(), g_hiddenAmbient.begin() + 1024);
                        ++hiddenNow;
                    }
                }
            }
        }
        static int removedTotal = 0, hiddenTotal = 0;
        removedTotal += removed;
        hiddenTotal += hiddenNow;
        if (now >= nextLog)
        {
            nextLog = now + 30000;
            Log("VI-MP: world: %d of the game's own removed near the player in 30 s, %d hidden (could not be removed), %d still around (population types 0..7: %d %d %d %d %d %d %d %d)",
                removedTotal, hiddenTotal, byType[0] + byType[1] + byType[2] + byType[3] + byType[4] + byType[5] + byType[6] + byType[7],
                byType[0], byType[1], byType[2], byType[3], byType[4], byType[5], byType[6], byType[7]);
            removedTotal = 0;
            hiddenTotal = 0;
        }
    }

    // story = off: the icons the game puts on the map and the minimap (shops, missions, activities...),
    // read from the radar's lists and shrunk to nothing. Under a guard: the lists' layout is VISE's reading
    // (script arrays: the count, then the blips). Counts logged once in a while.
    UINT64 g_blipLists[8][257];
    bool HideBlipsGuarded(int* seen, int* hidden)
    {
        __try
        {
            for (auto& list : g_blipLists)
            {
                memset(list, 0, sizeof(list));
                list[0] = 256;
            }
            nativeInit(N(GET_RADAR_BLIPS));
            for (auto& list : g_blipLists)
                nativePush64(reinterpret_cast<UINT64>(list));
            nativeCall();
            for (auto& list : g_blipLists)
            {
                const int n = static_cast<int>(list[0] > 256 ? 256 : list[0]);
                *seen += n;
                for (int i = 1; i <= n; ++i)
                {
                    const int blip = static_cast<int>(list[i]);
                    if (blip && invoke<bool>(N(DOES_BLIP_EXIST), blip))
                    {
                        invoke<bool>(N(SET_BLIP_SCALE), blip, 0.0f);
                        ++*hidden;
                    }
                }
            }
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    [[maybe_unused]] void HideBlips(ULONGLONG now)
    {
        static ULONGLONG next = 0, nextLog = 0;
        static bool broken = false;
        if (broken || now < next || !N(GET_RADAR_BLIPS) || !N(DOES_BLIP_EXIST) || !N(SET_BLIP_SCALE))
            return;
        next = now + 2000;
        int seen = 0, hidden = 0;
        if (!HideBlipsGuarded(&seen, &hidden))
        {
            broken = true;
            Log("VI-MP: map icons: reading the radar's lists faulted, off until restart");
            return;
        }
        if (now >= nextLog)
        {
            nextLog = now + 30000;
            Log("VI-MP: map icons: %d listed, %d hidden", seen, hidden);
        }
    }

    // story = off: the game's map icons (missions, shops, activities...) shrunk to nothing. Blip handles in
    // this game are (slot << 8) | generation (seen in the scripts' calls: 0x25002, 0x2AE01, 0x2AF01): every
    // slot up to 4095 with generations 1 to 4 is tried with DOES_BLIP_EXIST, 400 a frame (a full pass in
    // about a second), then a 2 s pause. Under a guard: a fault turns it off. hide_blips=0 in VI-MP.ini
    // leaves the map alone.
    // Generations 1 to 32: the trace shows live handles with generation 10 (0x2850a); 1 to 4 found none.
    constexpr UINT32 kBlipGens = 32;
    bool BlipStepGuarded(UINT32& cursor, int budget, int* found)
    {
        __try
        {
            for (int i = 0; i < budget && cursor < 4096u * kBlipGens; ++i, ++cursor)
            {
                const int handle = static_cast<int>(((cursor / kBlipGens) << 8) | ((cursor % kBlipGens) + 1));
                if (invoke<bool>(N(DOES_BLIP_EXIST), handle))
                {
                    invokeVoid(N(SET_BLIP_SCALE), handle, 0.0f);
                    ++*found;
                }
            }
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    // Whole kinds of map icons turned off (blip_types_off= in VI-MP.ini, hex, comma separated), every 5 s.
    bool BlipTypesOffGuarded(const std::vector<UINT32>& types)
    {
        __try
        {
            for (size_t i = 0; i < types.size(); ++i)
                invokeVoid(N(SET_BLIP_TYPE_ENABLED), static_cast<int>(types[i]), false);   // a hash: pushed as int (no UINT32 overload)
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    void BlipTypesOff(ULONGLONG now)
    {
        static ULONGLONG next = 0;
        static bool broken = false, logged = false;
        if (broken || !N(SET_BLIP_TYPE_ENABLED) || g_set.blipTypesOff.empty() || now < next)
            return;
        next = now + 5000;
        if (!BlipTypesOffGuarded(g_set.blipTypesOff))
        {
            broken = true;
            Log("VI-MP: map icons: turning off icon types faulted, off until restart");
        }
        else if (!logged)
        {
            logged = true;
            Log("VI-MP: map icons: %d icon types turned off", static_cast<int>(g_set.blipTypesOff.size()));
        }
    }

    void SweepBlips(ULONGLONG now)
    {
        if (g_set.hideBlips)
            BlipTypesOff(now);
        static UINT32 cursor = 0;
        static ULONGLONG pauseUntil = 0, nextLog = 0;
        static int found = 0, lastPass = -1;
        static bool broken = false;
        if (broken || !g_set.hideBlips || !N(DOES_BLIP_EXIST) || !N(SET_BLIP_SCALE) || now < pauseUntil)
            return;
        if (!BlipStepGuarded(cursor, 2000, &found))
        {
            broken = true;
            Log("VI-MP: map icons: the sweep faulted, off until restart");
            return;
        }
        if (cursor >= 4096u * kBlipGens)
        {
            if (found != lastPass || now >= nextLog)
            {
                Log("VI-MP: map icons: %d hidden", found);
                nextLog = now + 60000;
            }
            lastPass = found;
            cursor = 0;
            found = 0;
            pauseUntil = now + 2000;
        }
    }

    // The phone, online: put away the moment it is out (opening it is allowed by the game, but its apps
    // crash the game in multiplayer). block_phone=0 in VI-MP.ini allows it.
    void BlockPhone(const Entity& ped, ULONGLONG now)
    {
        static ULONGLONG next = 0, nextLog = 0;
        if (!g_set.blockPhone || !ped.valid())
            return;
        // The phone's button (INPUT_PHONE = joaat("input_phone"), the form the game's scripts pass) does nothing:
        // the phone never comes out. If it comes out anyway (another way in), it is put away at once.
        if (N(DISABLE_CONTROL_ACTION))
            invokeVoid(N(DISABLE_CONTROL_ACTION), 0, static_cast<UINT64>(0x4CF871D0u), true);
        if (!N(DESTROY_PHONE) || now < next)
            return;
        const bool out = (N(PHONE_STATE) && invoke<int>(N(PHONE_STATE), ped) != -1) ||
                         (N(PHONE_TASK) && invoke<bool>(N(PHONE_TASK), ped, 0));
        if (!out)
            return;
        next = now + 300;
        invokeVoid(N(DESTROY_PHONE), ped, 1, 0);
        if (now >= nextLog)
        {
            nextLog = now + 30000;
            Log("VI-MP: the phone is not available online: put away");
        }
    }

    // Every frame in the world, online. Passers-by and traffic: none unless the server allows them (all that
    // remains are the players and their vehicles, the same for everyone). The story: no mission can start
    // (the mission flag held), no police, and its scripts stopped (once a second, listed once in the log).
    void WorldRules(ULONGLONG now)
    {
        WorldInfo w;
        {
            std::lock_guard<std::mutex> l(g_lock);
            w = g_world;
        }
        if (!w.known)
            return;
        if (!w.ambient)
        {
            for (NativeId id : { SET_PED_DENSITY, SET_VEHICLE_DENSITY, SET_RANDOM_VEHICLE_DENSITY, SET_PARKED_VEHICLE_DENSITY })
                if (N(id))
                    invokeVoid(N(id), 0.0f);
            if (N(SET_SCENARIO_PED_DENSITY))
                invokeVoid(N(SET_SCENARIO_PED_DENSITY), 0.0f, 0.0f);
            for (NativeId id : { VEH_DENSITY_ON_ROADS, WANDERING_PED_DENSITY })
                if (N(id))
                    invokeVoid(N(id), 0.0f);
            // Once a second: the persistent caps (the per-frame multipliers are read under them), no cops,
            // trains or boats, no far-away traffic; every 5 s, once the player is settled, the game's own
            // sweep of the traffic (what the removal below cannot keep up with).
            static ULONGLONG nextCaps = 0, nextSweepCars = 0;
            if (now >= nextCaps)
            {
                nextCaps = now + 1000;
                for (NativeId id : { VEH_DENSITY_CAP, PARKED_DENSITY_CAP, MAX_AMBIENT_PED_DENSITY })
                    if (N(id))
                        invokeVoid(N(id), 0.0f);
                if (N(VEH_POP_BUDGET))
                    invokeVoid(N(VEH_POP_BUDGET), 0);
                for (NativeId id : { SET_CREATE_RANDOM_COPS, SET_RANDOM_TRAINS, SET_RANDOM_BOATS })
                    if (N(id))
                        invokeVoid(N(id), false);
                if (N(DISABLE_DISTANT_LIGHTS))
                    invokeVoid(N(DISABLE_DISTANT_LIGHTS), true);
                if (N(WANTED_SUPPRESSED))
                    invokeVoid(N(WANTED_SUPPRESSED), true);
                static bool popBroken = false, sphereDone = false;
                static int sphereId = -1;
                if (!popBroken && g_ownModelDone)
                {
                    if (!StopPopulationGuarded(!sphereDone, &sphereId))
                    {
                        popBroken = true;
                        Log("VI-MP: world: stopping the population faulted, off until restart");
                    }
                    else if (!sphereDone)
                    {
                        sphereDone = true;
                        Log("VI-MP: world: population stopped on the whole map (sphere %d, vehicle generators off)", sphereId);
                    }
                }
            }
            if (g_ownModelDone && now >= nextSweepCars && N(CLEAR_AMBIENT_VEHICLES))
            {
                if (!nextSweepCars)
                    nextSweepCars = now + 5000;   // not in the arrival's frame
                else
                {
                    nextSweepCars = now + 5000;
                    invokeVoid(N(CLEAR_AMBIENT_VEHICLES));
                }
            }
            ClearAmbient(now, w.story);
        }
        if (!w.story)
            SweepBlips(now);
        static ULONGLONG nextSweep = 0;
        static bool listed = false;
        if (now < nextSweep)
            return;
        nextSweep = now + 1000;
        if (!w.story)
        {
            if (N(SET_MISSION_FLAG))
                invokeVoid(N(SET_MISSION_FLAG), true);
            if (N(SET_MAX_WANTED_LEVEL))
                invokeVoid(N(SET_MAX_WANTED_LEVEL), 0);
            // No police after the player either (wanted level suppressed above; this makes them ignore the player).
            if (N(SET_POLICE_IGNORE_PLAYER) && N(PLAYER_PED_ID))
                invokeVoid(N(SET_POLICE_IGNORE_PLAYER), invoke<Entity>(N(PLAYER_PED_ID)), true);
            // HideBlips(now): off. The game crashed right after the first pass (the radar's lists are not
            // laid out as read); kept for when their layout is known.
            // No money in multiplayer: the player carries none.
            // Only when the player has some: setting it every second showed the money on screen each time.
            if (N(SET_PED_MONEY) && N(PLAYER_PED_ID))
            {
                const Entity me = invoke<Entity>(N(PLAYER_PED_ID));
                if (!N(GET_PED_MONEY) || invoke<int>(N(GET_PED_MONEY), me) != 0)
                    invokeVoid(N(SET_PED_MONEY), me, 0);
            }
        }
        if ((w.story && w.block.empty()) || !N(THREAD_ITERATOR_RESET) || !N(THREAD_ITERATOR_NEXT) || !N(NAME_OF_SCRIPT))
            return;
        const int self = N(ID_OF_THIS_THREAD) ? invoke<int>(N(ID_OF_THIS_THREAD)) : 0;
        invokeVoid(N(THREAD_ITERATOR_RESET));
        std::string all;
        for (int guard = 0; guard < 2048; ++guard)
        {
            const int id = invoke<int>(N(THREAD_ITERATOR_NEXT));
            if (!id)
                break;
            if (id == self)
                continue;
            const UINT64 value = invoke<UINT64>(N(NAME_OF_SCRIPT), id);
            char text[96] = {};
            if (!value)
                continue;
            if (!ReadScriptName(value, text, sizeof(text)))
                sprintf_s(text, "0x%08X", static_cast<UINT32>(value));
            std::string name(text);
            for (char& ch : name)
                ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
            if (!listed)
                all += name + " ";
            bool stop = false;
            if (!w.story)
                for (const char* p : kStoryScripts)
                    stop = stop || NameMatches(name, p);
            for (const std::string& p : w.block)
                stop = stop || NameMatches(name, p);
            if (stop && N(TERMINATE_THREAD))
            {
                invokeVoid(N(TERMINATE_THREAD), id);
                Log("VI-MP: game script stopped (server rules): %s", name.c_str());
            }
        }
        if (!listed)
        {
            listed = true;
            Log("VI-MP: game scripts running: %s", all.c_str());
        }
    }
    void Park(Remote& r);

    // The others, every frame. Under g_lock only the copy of what the network received (their states,
    // sampled 'delay' ms in the past); the game's natives run after it is released, so the network
    // thread never waits for the game (it waited the whole loop before: late states, then jumps).
    void DrawOthers(bool draw)
    {
        const ULONGLONG now = NowMs();
        const ULONGLONG at = now - static_cast<ULONGLONG>(g_set.delayMs);
        struct Frame { int id; std::string name; bool gone, has; Snapshot s; };
        std::vector<Frame> frames;
        {
            std::lock_guard<std::mutex> l(g_lock);
            frames.reserve(g_remotes.size());
            for (auto it = g_remotes.begin(); it != g_remotes.end();)
            {
                NetRemote& n = it->second;
                Frame f{ it->first, n.name, n.gone, false, Snapshot{} };
                if (!n.gone)
                    f.has = Sample(n.snaps, at, f.s);
                // Old states dropped, keeping a few before the shown time (velocity of older clients).
                while (n.snaps.size() > 3 && n.snaps[1].at + 150 < at)
                    n.snaps.pop_front();
                frames.push_back(std::move(f));
                it = n.gone ? g_remotes.erase(it) : std::next(it);
            }
        }
        for (Frame& f : frames)
        {
            Remote& r = g_draw[f.id];
            if (r.name != f.name)
                r.name = f.name;
            if (f.gone)
            {
                if (draw)
                {
                    Park(r);   // their vehicle stays where they left it (/clear removes it)
                    DeletePed(r.ped);
                }
                if (r.strong)
                    g_spawnBusyUntil = 0;   // its task stays pinned; the ped, if made, stays a stray NPC
                g_draw.erase(f.id);
                continue;
            }
            if (!draw || !f.has)
                continue;
            const Snapshot& s = f.s;
            if (r.ped.valid() && !Exists(r.ped))
            {
                Log("VI-MP: %s's ped is gone, making it again", r.name.c_str());
                r.ped = Entity{};
                r.seatedIn = Entity{};
            }
            if (!r.ped.valid())
                Spawn(f.id, r, s, now);
            else if (Fight(f.id, r, s))
                ;   // dead: lies where they fell
            else if (s.owner)
            {
                // In another player's vehicle (or ours): seated in it here, the vehicle moves them.
                Entity carHere{};
                if (s.owner == g_myId)
                    carHere = g_myLastCar;
                else if (const auto o = g_draw.find(s.owner); o != g_draw.end())
                    carHere = o->second.car;
                if (carHere.valid() && !SameEntity(r.seatedIn, carHere) && N(SET_PED_INTO_VEHICLE))
                {
                    invokeVoid(N(SEAT_PED) ? N(SEAT_PED) : N(SET_PED_INTO_VEHICLE), r.ped, carHere, 0);   // the front passenger seat
                    r.seatedIn = carHere;
                    Log("VI-MP: %s rides with player %d", r.name.c_str(), s.owner);
                }
                else if (!carHere.valid())
                    Place(r.ped, s);
            }
            else if ((r.seatedIn = Entity{}, CarStep(f.id, r, s, now)))
                ;   // driving: the vehicle follows, the copy sits in it
            else if (!g_set.walk || !N(TASK_GO_STRAIGHT_TO_COORD) || (s.speed > kFast && !s.vehicle))
                Place(r.ped, s);   // gliding: faster than running or motion=glide
            else if (s.vehicle)
                Place(r.ped, s);   // in a vehicle not drawn (yet): carried along
            else
                Move(r, s, now);
        }
    }

    namespace admin { bool SubmitVehicleAt(UINT64 model, float x, float y, float z, float heading); }

    // A remote player's vehicle: made when they get in one (the game's vehicle request at their place),
    // found right after (the closest vehicle there that is no one else's), the copy put in the driver's
    // seat; then placed with their position, heading and velocity every frame. True while they drive.
    // Vehicles the others got out of: they stay in the world, stopped where they were left, until
    // /clear (around this player) or the player gets back into one of the same model close by.

    void Park(Remote& r)
    {
        if (r.car.valid() && Exists(r.car))
        {
            if (N(SET_ENTITY_VELOCITY))
                invokeVoid(N(SET_ENTITY_VELOCITY), r.car, Vector3{ 0, 0, 0, 0 });
            g_parked.push_back({ r.car, r.carModel });
        }
        r.car = Entity{};
        r.carModel = 0;
        r.carSubmitted = false;
    }

    // /clear: the parked vehicles within the radius go. Returns how many.
    int ClearParked(const Vector3& p, float radius)
    {
        int n = 0;
        for (auto it = g_parked.begin(); it != g_parked.end();)
        {
            bool near_ = !Exists(it->car);
            if (!near_)
            {
                const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), it->car, false);
                near_ = (c.x - p.x) * (c.x - p.x) + (c.y - p.y) * (c.y - p.y) + (c.z - p.z) * (c.z - p.z) < radius * radius;
                if (near_)
                    DeletePed(it->car), ++n;
            }
            it = near_ ? g_parked.erase(it) : it + 1;
        }
        return n;
    }

    // A parked vehicle of that model within a few metres (the player getting back into it), taken back.
    Entity Unpark(UINT64 model, const Snapshot& s)
    {
        for (auto it = g_parked.begin(); it != g_parked.end(); ++it)
            if (it->model == model && Exists(it->car))
            {
                const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), it->car, false);
                if ((c.x - s.x) * (c.x - s.x) + (c.y - s.y) * (c.y - s.y) < 36.0f)
                {
                    const Entity e = it->car;
                    g_parked.erase(it);
                    return e;
                }
            }
        return Entity{};
    }

    // The vehicles of a model within the radius (the item set the game fills), at most max. -1 when
    // the game's code faulted (the search is then not used again).
    // Every entity of a kind (1 peds, 2 vehicles) within the radius; -1 when the game's code faulted.
    // The whole map: a population sphere at 0 for passers-by and traffic (once), and the vehicle generators
    // (parked cars, the ones placed along the streets) switched off. Under a guard: both are GTA V's
    // signatures, not checked against this build.
    bool StopPopulationGuarded(bool sphere, int* sphereId)
    {
        __try
        {
            if (sphere && N(INSERT_POP_SPHERE))
                *sphereId = invoke<int>(N(INSERT_POP_SPHERE), Vector3{ 0, 0, 0, 0 }, 30000.0f, 0.0f, 0.0f, false, false);
            if (N(GENERATORS_IN_AREA))
                invokeVoid(N(GENERATORS_IN_AREA), Vector3{ -30000, -30000, -2000, 0 }, Vector3{ 30000, 30000, 5000, 0 }, false, false);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool ClearAreaOfPedsGuarded(float x, float y, float z, float radius)
    {
        __try
        {
            invokeVoid(N(CLEAR_AREA_OF_PEDS), Vector3{ x, y, z, 0 }, radius, 1);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    int EntitiesNearGuarded(float x, float y, float z, float radius, int type, Entity* out, int max)
    {
        __try
        {
            const UINT64 set = invoke<UINT64>(N(CREATE_ITEMSET), true);
            if (!set)
                return -1;
            invoke<int>(N(GET_ENTITIES_NEAR_POINT), Vector3{ x, y, z, 0 }, radius, set, type);
            const int size = invoke<int>(N(GET_ITEMSET_SIZE), set);
            int n = 0;
            for (int i = 0; i < size && i < 512 && n < max; ++i)
            {
                const UINT64 item = invoke<UINT64>(N(GET_INDEXED_ITEM_IN_ITEMSET), i, set);
                const Entity v = invoke<Entity>(N(type == 1 ? GET_PED_FROM_INDEXED_ITEM : GET_VEHICLE_FROM_INDEXED_ITEM), item);
                if (v.valid())
                    out[n++] = v;
            }
            if (N(DESTROY_ITEMSET))
                invokeVoid(N(DESTROY_ITEMSET), set);
            return n;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -1;
        }
    }

    int VehiclesNearGuarded(float x, float y, float z, float radius, UINT64 model, Entity* out, int max)
    {
        __try
        {
            const UINT64 set = invoke<UINT64>(N(CREATE_ITEMSET), true);
            if (!set)
                return -1;
            invoke<int>(N(GET_ENTITIES_NEAR_POINT), Vector3{ x, y, z, 0 }, radius, set, 2);
            const int size = invoke<int>(N(GET_ITEMSET_SIZE), set);
            int n = 0;
            for (int i = 0; i < size && i < 256 && n < max; ++i)
            {
                const UINT64 item = invoke<UINT64>(N(GET_INDEXED_ITEM_IN_ITEMSET), i, set);
                const Entity v = invoke<Entity>(N(GET_VEHICLE_FROM_INDEXED_ITEM), item);
                if (v.valid() && invoke<UINT64>(N(GET_ENTITY_MODEL), v) == model)
                    out[n++] = v;
            }
            if (N(DESTROY_ITEMSET))
                invokeVoid(N(DESTROY_ITEMSET), set);
            return n;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -1;
        }
    }

    int VehiclesNear(float x, float y, float z, float radius, UINT64 model, Entity* out, int max)
    {
        static bool broken = false;
        if (broken)
            return -1;
        const int n = VehiclesNearGuarded(x, y, z, radius, model, out, max);
        if (n < 0)
        {
            broken = true;
            Log("VI-MP: vehicles: the search near a point faulted in the game, vehicle sync off until restart");
        }
        return n;
    }

    // The others' vehicles follow where their player is shown with the game's physics: given the player's
    // velocity plus a pull toward the right place (4 per second of the gap), turned to the shown rotation
    // (or heading), no spin of its own. Put in place at once only when 8 m off (a respawn, a teleport).
    // Placing it every frame, as before, fought the physics (the wheels and the driver shook).
    // Which native moves a vehicle: the hash databases say SET_ENTITY_VELOCITY is 91692E90E3664484 and
    // 6C024422F1CAC1EA is the angular one; nanoeray's trainer uses 6C024422F1CAC1EA as the velocity. So it is
    // checked in game: a vehicle told to move that does not (GET_ENTITY_VELOCITY) for a second moves to the
    // next way; the last way is placing it every frame (as before).
    int g_velMode = 0;   // 0: 91692E90E3664484, 1: 6C024422F1CAC1EA, 2: placed every frame
    UINT64 VelocityNative()
    {
        if (g_velMode == 0 && N(SET_ENTITY_VELOCITY))
            return N(SET_ENTITY_VELOCITY);
        if (g_velMode <= 1 && N(SET_ENTITY_ANGULAR_VELOCITY))
            return N(SET_ENTITY_ANGULAR_VELOCITY);
        return 0;
    }

    void Follow(Remote& r, const Snapshot& s)
    {
        const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), r.car, false);
        const float tx = s.x, ty = s.y, tz = s.z - r.seatDz;   // the driver's place, the vehicle's origin lower
        const float ex = tx - c.x, ey = ty - c.y, ez = tz - c.z;
        const float err = sqrtf(ex * ex + ey * ey + ez * ez);
        const bool rot = g_set.carRotation && (s.flags & kFlagRotation) && N(SET_ENTITY_ROTATION);
        const UINT64 setVelocity = VelocityNative();
        if (err > 8.0f || !setVelocity)
        {
            Snapshot low = s;
            low.z = tz;
            Place(r.car, low);
        }
        else
        {
            constexpr float kPull = 4.0f;
            float vx = s.vx + ex * kPull, vy = s.vy + ey * kPull, vz = s.vz + ez * kPull;
            const float speed = sqrtf(s.vx * s.vx + s.vy * s.vy + s.vz * s.vz);
            if (speed < 0.2f && err < 0.15f)
                vx = vy = vz = 0;   // stopped: stays still
            invokeVoid(setVelocity, r.car, Vector3{ vx, vy, vz, 0 });
            // Did it take? Told more than 3 m/s, moving less than a third of it, for 45 frames: the next way.
            const float told = sqrtf(vx * vx + vy * vy + vz * vz);
            if (N(GET_ENTITY_VELOCITY) && told > 3.0f)
            {
                const Vector3 v = invoke<Vector3>(N(GET_ENTITY_VELOCITY), r.car, 0);
                const float moving = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
                r.velBad = (isfinite(moving) && moving < told / 3.0f) ? r.velBad + 1 : 0;
                if (r.velBad > 45)
                {
                    r.velBad = 0;
                    ++g_velMode;
                    Log("VI-MP: vehicles: the velocity native did not move %s's vehicle, trying the next way (%d)", r.name.c_str(), g_velMode);
                }
            }
        }
        if (rot)
            invokeVoid(N(SET_ENTITY_ROTATION), r.car, Vector3{ s.rx, s.ry, s.rz, 0 }, 2, true);
        else
            invokeVoid(N(SET_ENTITY_HEADING), r.car, s.heading);
    }

    bool CarStep(int id, Remote& r, const Snapshot& s, ULONGLONG now)
    {
        // Off until a working way to find the made vehicle is known: in the tests the vehicle was made but
        // never found, and was asked again and again (the street filled, explosions at the arrival point).
        // The driver is shown at their place meanwhile (gliding when fast).
        // Found now through the entities near the place (item set), not GET_CLOSEST_VEHICLE (never found
        // it). One ask per vehicle in any case.
        const bool canCars = N(SET_PED_INTO_VEHICLE) && N(CREATE_ITEMSET) && N(GET_ENTITIES_NEAR_POINT) && N(GET_ITEMSET_SIZE) &&
                             N(GET_INDEXED_ITEM_IN_ITEMSET) && N(GET_VEHICLE_FROM_INDEXED_ITEM) && N(REQUEST_MODEL) && N(HAS_MODEL_LOADED);
        if (!s.vehicle || !canCars)
        {
            if (r.car.valid() || r.carModel)
            {
                Park(r);   // stays there, stopped
                if (r.ped.valid())
                    Place(r.ped, s);   // out of it, where they stand
            }
            return false;
        }
        if (r.car.valid() && !Exists(r.car))
            r.car = Entity{};
        if (r.carModel != s.vehicle)
        {
            Park(r);
            r.carLost = false;
            r.carModel = s.vehicle;
            r.carSubmitted = false;
            r.carAskedAt = now;
            invokeVoid(N(REQUEST_MODEL), s.vehicle, false);
        }
        if (!r.car.valid() && !r.carSubmitted)
        {
            r.car = Unpark(s.vehicle, s);   // back into the one they left
            if (r.car.valid() && r.ped.valid())
                invokeVoid(N(SET_PED_INTO_VEHICLE), r.ped, r.car, -1);
        }
        if (!r.car.valid())
        {
            if (!r.carSubmitted)
            {
                if (!invoke<bool>(N(HAS_MODEL_LOADED), s.vehicle))
                {
                    if (now - r.carAskedAt > 10000)
                        r.carAskedAt = now, invokeVoid(N(REQUEST_MODEL), s.vehicle, false);
                    return false;   // walks along meanwhile
                }
                // What is there before: the one made is the new one.
                r.carBeforeCount = VehiclesNear(s.x, s.y, s.z, 10.0f, s.vehicle, r.carBefore, 16);
                if (r.carBeforeCount < 0)
                {
                    r.carLost = true;   // the search does not work here: not asked (nothing could find it)
                    r.carSubmitted = true;
                    Log("VI-MP: vehicles: the search near a point failed, %s's vehicle is not drawn", r.name.c_str());
                    return false;
                }
                r.carSubmitted = admin::SubmitVehicleAt(s.vehicle, s.x, s.y, s.z, s.heading);
                r.carAskedAt = now;
                if (r.carSubmitted)
                    g_adminSpawns.push_back({ s.x, s.y, s.z, GetTickCount64() });   // the world clean-up keeps what is made there
                r.carX = s.x, r.carY = s.y, r.carZ = s.z;
                Log("VI-MP: %s drives model %016llX: vehicle asked (%s)", r.name.c_str(), s.vehicle, r.carSubmitted ? "ok" : "refused");
                return false;
            }
            // The game makes it in a few frames: the closest vehicle at that place that no one uses.
            Entity found{};
            bool taken = true;
            if (!r.carLost)
            {
                Entity near_[16]{};
                const int n = VehiclesNear(r.carX, r.carY, r.carZ, 10.0f, r.carModel, near_, 16);
                for (int i = 0; i < n && !found.valid(); ++i)
                {
                    const Entity& v = near_[i];
                    bool old = v.type == g_myCar.type && v.id == g_myCar.id;
                    for (int j = 0; j < r.carBeforeCount; ++j)
                        old = old || (v.type == r.carBefore[j].type && v.id == r.carBefore[j].id);
                    for (const auto& [oid, o] : g_draw)
                        old = old || (oid != id && o.car.valid() && o.car.type == v.type && o.car.id == v.id);
                    for (const Parked& pk : g_parked)
                        old = old || (pk.car.type == v.type && pk.car.id == v.id);
                    if (!old)
                        found = v, taken = false;
                }
            }
            if (found.valid() && !taken)
            {
                r.car = found;
                if (N(SET_ENTITY_AS_MISSION_ENTITY))
                    invokeVoid(N(SET_ENTITY_AS_MISSION_ENTITY), r.car, true, true);
                g_keepEntities.push_back(r.car);
                if (r.ped.valid())
                    invokeVoid(N(SEAT_PED) ? N(SEAT_PED) : N(SET_PED_INTO_VEHICLE), r.ped, r.car, -1);
                r.seatTryAt = now + 1000;
                Log("VI-MP: %s's vehicle is made, the copy drives it", r.name.c_str());
            }
            else if (now - r.carAskedAt > 5000 && !r.carLost)
            {
                // Made but not found (or not made): never asked again for this model (each ask makes a
                // real vehicle: asking again filled the street). The copy walks/glides meanwhile.
                r.carLost = true;
                Log("VI-MP: %s's vehicle was not found after it was asked: not drawn (model %016llX)", r.name.c_str(), s.vehicle);
            }
            return r.car.valid();
        }
        // The driver in it: checked each second, seated again if not (both ways the game has).
        if (r.ped.valid() && N(IS_PED_IN_VEHICLE))
        {
            const bool in = invoke<bool>(N(IS_PED_IN_VEHICLE), r.ped, r.car, false);
            if (in)
            {
                r.notSeatedSince = 0;
                const Vector3 pc = invoke<Vector3>(N(GET_ENTITY_COORDS), r.ped, false);
                const Vector3 cc = invoke<Vector3>(N(GET_ENTITY_COORDS), r.car, false);
                const float dz = pc.z - cc.z;
                if (dz > -0.5f && dz < 2.0f)
                    r.seatDz = r.seatDz * 0.9f + dz * 0.1f;
            }
            else
            {
                if (!r.notSeatedSince)
                    r.notSeatedSince = now;
                if (now >= r.seatTryAt)
                {
                    r.seatTryAt = now + 1000;
                    if (N(SEAT_PED))
                        invokeVoid(N(SEAT_PED), r.ped, r.car, -1);
                    else
                        invokeVoid(N(SET_PED_INTO_VEHICLE), r.ped, r.car, -1);
                }
                // Not in after 3 s: the copy is at least carried along (never left behind).
                if (now - r.notSeatedSince > 3000)
                    Place(r.ped, s);
            }
        }
        Follow(r, s);
        return true;
    }

    // Vehicles the others made (VEH): made here too, one at a time, at their place, found right after (the
    // new one of that model there), kept as a parked vehicle: their owner's copy takes it when they drive.
    void WorldCars(ULONGLONG now)
    {
        static WorldCar cur{};
        static bool busy = false, submitted = false;
        static ULONGLONG since = 0;
        static Entity before[16]{};
        static int beforeCount = 0;
        if (!busy)
        {
            std::lock_guard<std::mutex> l(g_lock);
            if (g_vehIn.empty())
                return;
            cur = g_vehIn.front();
            g_vehIn.pop_front();
            busy = true;
            submitted = false;
            since = now;
        }
        if (!SpawnSupported() || !N(REQUEST_MODEL) || !N(HAS_MODEL_LOADED))
        {
            busy = false;
            return;
        }
        if (!submitted)
        {
            if (!invoke<bool>(N(HAS_MODEL_LOADED), cur.model))
            {
                if (now - since > 10000)
                {
                    Log("VI-MP: player %d's vehicle (model %016llX) did not load, skipped", cur.owner, cur.model);
                    busy = false;
                }
                else if ((now - since) % 3000 < 40)
                    invokeVoid(N(REQUEST_MODEL), cur.model, false);
                return;
            }
            beforeCount = VehiclesNear(cur.x, cur.y, cur.z, 10.0f, cur.model, before, 16);
            if (beforeCount < 0)
            {
                busy = false;
                return;
            }
            submitted = admin::SubmitVehicleAt(cur.model, cur.x, cur.y, cur.z, cur.heading);
            if (!submitted)
            {
                Log("VI-MP: the game refused player %d's vehicle", cur.owner);
                busy = false;
                return;
            }
            g_adminSpawns.push_back({ cur.x, cur.y, cur.z, GetTickCount64() });
            since = now;
            return;
        }
        Entity near_[16]{};
        const int n = VehiclesNear(cur.x, cur.y, cur.z, 10.0f, cur.model, near_, 16);
        for (int i = 0; i < n; ++i)
        {
            bool old = false;
            for (int j = 0; j < beforeCount; ++j)
                old = old || SameEntity(before[j], near_[i]);
            for (const Parked& pk : g_parked)
                old = old || SameEntity(pk.car, near_[i]);
            if (old)
                continue;
            if (N(SET_ENTITY_AS_MISSION_ENTITY))
                invokeVoid(N(SET_ENTITY_AS_MISSION_ENTITY), near_[i], true, true);
            g_keepEntities.push_back(near_[i]);
            g_parked.push_back({ near_[i], cur.model });
            Log("VI-MP: player %d's vehicle is here too (model %016llX)", cur.owner, cur.model);
            busy = false;
            return;
        }
        if (now - since > 5000)
        {
            Log("VI-MP: player %d's vehicle was asked but not found", cur.owner);
            busy = false;
        }
    }

    void LogOthers(const Vector3& me)
    {
        struct Last { int id; Snapshot s; };
        std::vector<Last> last;
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (const auto& [id, n] : g_remotes)
                if (!n.gone && !n.snaps.empty())
                    last.push_back({ id, n.snaps.back() });
        }
        for (const Last& e : last)
            {
                const int id = e.id;
                const Snapshot& s = e.s;
                const auto found = g_draw.find(id);
                if (found == g_draw.end())
                    continue;
                const Remote& r = found->second;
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

int ClearParked(const Vector3& p, float radius);
#include "vimp_lists.inc"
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
        ULONGLONG worldAt = 0;
        bool coverGone = false;
        ULONGLONG placedSince = 0;
        bool worldSaid = false;
        for (;;)
        {
            const ULONGLONG now = NowMs();
            const Entity ped = invoke<Entity>(N(PLAYER_PED_ID));
            Vector3 p{};
            if (ped.valid())
            {
                p = invoke<Vector3>(N(GET_ENTITY_COORDS), ped, false);
                if (!worldSaid)
                {
                    const bool placed = p.x != 0.0f || p.y != 0.0f || p.z != 0.0f;
                    placedSince = placed ? (placedSince ? placedSince : now) : 0;
                    WorldInfo world;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        world = g_world;
                    }
                    // The server's arrival point: the player is put there under the loading screen, then the
                    // world gets 3 s to come in around them before the screen goes.
                    static bool moved = false;
                    if (online && placedSince && now - placedSince >= 2000 && world.spawn && !moved && N(SET_ENTITY_COORDS_NO_OFFSET))
                    {
                        moved = true;
                        invokeVoid(N(SET_ENTITY_COORDS_NO_OFFSET), ped, Vector3{ world.x, world.y, world.z, 0 }, false, false, 0, -1.0f);
                        if (N(SET_ENTITY_HEADING))
                            invokeVoid(N(SET_ENTITY_HEADING), ped, world.heading);
                        placedSince = now + 1000;
                        Log("VI-MP: put at the server's arrival point (%.1f %.1f %.1f)", world.x, world.y, world.z);
                    }
                    // (Waits up to 6 s for the server's world, then goes on without it.)
                    const bool ready = !online || world.known || (placedSince && now - placedSince >= 6000);
                    if (ready && placedSince && now >= placedSince && now - placedSince >= 2000 && (!world.spawn || moved || !online))
                    {
                        worldSaid = true;
                        worldAt = now;
                        Log("VI-MP: in the world (x %.1f y %.1f z %.1f), the character next", p.x, p.y, p.z);
                    }
                }
                if (online && worldSaid)
                    OwnModel(ped, p, N(GET_ENTITY_HEADING) ? invoke<float>(N(GET_ENTITY_HEADING), ped) : 0.0f, now);
                // The loading screen goes once the player is the server's character (or it could not be
                // done: 20 s at most), so the story character is never seen.
                if (worldSaid && !coverGone && (g_ownModelDone || !online || now - worldAt > 20000))
                {
                    coverGone = true;
                    if (inWorld)
                        SetEvent(inWorld);
                    Log("VI-MP: the loading screen goes");
                }
                // In a vehicle: the vehicle's model, position and heading are what the others copy.
                // The vehicle the player sits in now. GET_VEHICLE_PED_IS_IN (include last = false) first; else the
                // last vehicle used (what was read here before: it stayed set after getting out, so the others
                // saw a driver walking around in a car), kept only while the player is seated in it.
                UINT64 carModel = 0;
                Entity car{};
                bool carLive = false;   // the vehicle's own position, rotation and velocity can be read
                if (N(GET_ENTITY_MODEL))
                {
                    if (N(VEHICLE_PED_IS_IN))
                        car = invoke<Entity>(N(VEHICLE_PED_IS_IN), ped, false);
                    if (!car.valid() && N(GET_VEHICLE_PED_IS_IN))
                    {
                        car = invoke<Entity>(N(GET_VEHICLE_PED_IS_IN), ped);
                        const bool sitting = N(IS_PED_SITTING_IN_ANY_VEHICLE) && invoke<bool>(N(IS_PED_SITTING_IN_ANY_VEHICLE), ped);
                        const bool inIt = car.valid() && N(IS_PED_IN_VEHICLE) && invoke<bool>(N(IS_PED_IN_VEHICLE), ped, car, false);
                        if (!sitting && !inIt)
                            car = Entity{};
                    }
                    if (car.valid())
                    {
                        carModel = invoke<UINT64>(N(GET_ENTITY_MODEL), car);
                        // The player's own position is sent, not the vehicle's: the vehicle's once stayed where it
                        // was got into (tested). Its rotation and velocity are used only when its position is
                        // live (within 4 m of the player).
                        const Vector3 cp = invoke<Vector3>(N(GET_ENTITY_COORDS), car, false);
                        carLive = (cp.x - p.x) * (cp.x - p.x) + (cp.y - p.y) * (cp.y - p.y) + (cp.z - p.z) * (cp.z - p.z) < 16.0f;
                    }
                }
                g_myCar = car;
                if (car.valid())
                    g_myLastCar = car;
                const Entity facing = carLive ? car : ped;
                const float heading = N(GET_ENTITY_HEADING) ? invoke<float>(N(GET_ENTITY_HEADING), facing) : 0.0f;
                // Speed and velocity from the last positions (smoothed: one frame alone is noisy), used when the
                // game's velocity cannot be read.
                float speed = 0;
                static float velX = 0, velY = 0, velZ = 0;
                if (lastAt && now > lastAt && now - lastAt < 500)
                {
                    const float dt = (now - lastAt) / 1000.0f;
                    const float k = fminf(1.0f, dt * 10.0f);
                    velX += ((p.x - last.x) / dt - velX) * k;
                    velY += ((p.y - last.y) / dt - velY) * k;
                    velZ += ((p.z - last.z) / dt - velZ) * k;
                    speed = sqrtf(velX * velX + velY * velY + velZ * velZ);
                }
                last = p;
                lastAt = now;
                const int myHealth = online ? LocalFight(ped, now) : 1;
                // In another player's vehicle (their copy here): whose, so their game seats our copy in it.
                int owner = 0;
                if (car.valid())
                    for (const auto& [oid, o] : g_draw)
                        if (SameEntity(o.car, car))
                            owner = oid;
                // Velocity (the others draw a smooth curve through it) and, in a vehicle, its full rotation.
                float vx = 0, vy = 0, vz = 0;
                bool velOk = false;
                if (N(GET_ENTITY_VELOCITY) && (carLive || !car.valid()))   // seated in a vehicle we cannot read: from positions
                {
                    const Vector3 v = invoke<Vector3>(N(GET_ENTITY_VELOCITY), facing, 0);
                    velOk = isfinite(v.x) && isfinite(v.y) && isfinite(v.z) && fabsf(v.x) < 150.0f && fabsf(v.y) < 150.0f && fabsf(v.z) < 150.0f;
                    if (velOk)
                        vx = v.x, vy = v.y, vz = v.z;
                }
                if (!velOk)
                    vx = velX, vy = velY, vz = velZ;
                int flags = 0;
                float rx = 0, ry = 0, rz = 0;
                if (car.valid())
                {
                    flags |= kFlagSeated;
                    if (carLive && N(GET_ENTITY_ROTATION))
                    {
                        const Vector3 r = invoke<Vector3>(N(GET_ENTITY_ROTATION), car, 2);
                        if (isfinite(r.x) && isfinite(r.y) && isfinite(r.z))
                        {
                            rx = r.x, ry = r.y, rz = r.z;
                            SeeRotation(rx, ry, rz);
                            flags |= kFlagRotation;
                        }
                    }
                }
                else if (N(IS_PED_JUMPING) && invoke<bool>(N(IS_PED_JUMPING), ped))
                    flags |= kFlagJumping;
                std::lock_guard<std::mutex> l(g_lock);
                // Sent only once in the world (loading screen gone): before, the player is still being
                // placed (the others saw them across the map, then falling under it).
                Local next{ coverGone || !online, p.x, p.y, p.z, heading, speed, g_local.seq + 1, owner ? 0 : carModel, myHealth, owner };
                next.at = NowMs();
                next.vx = vx, next.vy = vy, next.vz = vz;
                next.rx = rx, next.ry = ry, next.rz = rz;
                next.flags = flags;
                g_local = next;
            }
            if (online)
            {
                DrawOthers(draw);
                if (draw && worldSaid)
                    WorldCars(now);
                if (worldSaid)
                {
                    WorldRules(now);
                    BlockPhone(ped, now);
                }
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
