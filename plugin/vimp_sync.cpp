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
extern "C"
{
#include "lua.h"       // the client scripts (vimp_lua.inc): Lua 5.4, vi-mp/server/lua
#include "lauxlib.h"
#include "lualib.h"
}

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
        // Parked vehicles put down on the ground once the ground is there (Kerosene's natives.h, MIT): they were
        // made before the world around them had loaded and stayed in the air.
        { "PLACE_ENTITY_ON_GROUND_PROPERLY",      0x6188D2D66A786EC4ull, 0 },   // (Entity, bool) -> bool
        // The special ability ("concentration", both sticks: slow motion for everyone around): off online.
        { "IS_SPECIAL_ABILITY_ACTIVE",            0x82569A0F4E9DDC34ull, 0 },   // (Ped, int) -> bool
        { "_SPECIAL_ABILITY_SET_DISABLED",        0x10FE878A519C8447ull, 0 },   // (Ped, int, bool)
        { "VI_RESET_PLAYER_SPECIAL_ABILITY",      0x5C6F8422C801AE63ull, 0 },   // (Ped, int)
        { "SET_TIME_SCALE",                       0xAF7AB7A9697D509Full, 0 },   // (float)
        { "_GET_SCRIPT_TIME_SCALE",               0xAC6FA54338A21472ull, 0 },   // () -> float (trace: 1.0, then 0.1 in concentration)
        // The copies keep their pace between walk tasks (gta6-hash-database; GTA V's signatures): each new task
        // started the walk again from standing (seen with the test bots: "as if it restarted from 0 each time").
        { "SET_PED_DESIRED_MOVE_BLEND_RATIO",     0x8E96ED3AE167D537ull, 0 },   // (Ped, float)
        { "SET_PED_MIN_MOVE_BLEND_RATIO",         0x966C42A658E1B4E8ull, 0 },   // (Ped, float), each frame
        { "_CLEAR_PED_MIN_MOVE_BLEND_RATIO",      0xE15FC0E50D632A34ull, 0 },   // (Ped)
        // A copy hit here must not fall or freeze on its own (its player's game decides): it stood frozen in a hit
        // reaction, then was snapped back to its player's place (Kerosene's natives.h signatures).
        { "SET_PED_CAN_RAGDOLL",                  0xA95AB1D54ED7C88Full, 0 },   // (Ped, bool)
        { "SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT", 0x16F545DA2066C11Aull, 0 }, // (Ped, bool)
        { "GET_PED_RELATIONSHIP_GROUP_HASH",      0x9D26A0FB82422FB7ull, 0 },   // (Ped) -> Hash
        { "SET_PED_RELATIONSHIP_GROUP_HASH",      0x7D62226D37F58B53ull, 0 },   // (Ped, Hash)
        { "SET_PED_FLEE_ATTRIBUTES",              0x837128368F5D2EECull, 0 },   // (Ped, int, bool)
        { "TASK_JUMP",                            0xFB1F984EF51BF79Eull, 0 },   // (Ped, bool 0): as ReVIved-MP plays its players' jumps
        { "TASK_CLIMB",                           0xBCAEED0E7626033Dull, 0 },   // (Ped, bool 0)
        { "IS_PED_CLIMBING",                      0xB74019DCAC1734B0ull, 0 },   // (Ped) -> bool
        // The time of day, the same for every player (the server's TIME line; OnlyMoisties' native db).
        { "GET_CLOCK_HOURS",                      0x3D4E6E6637D30DF7ull, 0 },   // () -> int
        { "GET_CLOCK_MINUTES",                    0x47DC2440B1E9DDCEull, 0 },   // () -> int
        { "SET_CLOCK_TIME",                       0x04D21127C5AD3A60ull, 0 },   // (int h, int m, int s, bool event)
        // Weapons, aim and shots of the others (4PlayersCoop's native table; ReVIved-MP's way to show shots).
        { "GET_CURRENT_PED_WEAPON",               0x465FE2ABC5781BB4ull, 0 },   // (Ped, Hash* out, int, bool) -> bool
        { "SET_CURRENT_PED_WEAPON",               0xAB6883F352096D4Dull, 0 },   // (Ped, Hash, bool equipNow, int, bool, bool, int)
        { "IS_AIM_CAM_ACTIVE",                    0x46F61F889670BA90ull, 0 },   // () -> bool
        { "IS_PED_SHOOTING",                      0x32F80E5ECB9E97D7ull, 0 },   // (Ped) -> bool
        { "GET_GAMEPLAY_CAM_ROT",                 0xA7D6A859FDAD2D4Aull, 0 },   // (int order) -> Vector3 (pitch, roll, yaw)
        { "SHOOT_SINGLE_BULLET_IGNORE_ENTITY",    0xF485D0741C588BD1ull, 0 },   // (from, to, dmg, bool, Hash, owner, audible, speed, invisible, ignore, ignore)
        // The aim pose, crouching and cover (ReVIved-MP's arguments for this build).
        { "TASK_GO_TO_COORD_WHILE_AIMING_AT_COORD", 0xC7A4753FEECEA54Cull, 0 }, // (Ped, goal, aimAt, float gait, float 0.5, int 0, int 0, Hash 0, Entity none)
        { "IS_PED_DUCKING",                       0x4A3A181499F79EF6ull, 0 },   // (Ped) -> bool
        { "TASK_DUCK",                            0x679453DC5EB4A040ull, 0 },   // (Ped, int ms)
        { "IS_PED_AIMING_FROM_COVER",             0x95CCFF1AC6674ED8ull, 0 },   // (Ped) -> bool
        { "IS_PED_GOING_INTO_COVER",              0xC81A652A609A243Aull, 0 },   // (Ped) -> bool
        // The weapon spec in hand (the game's weapon HUD calls it, 08:37 trace: 298D4E30 =
        // weaponspec_autorifle_carbine_default): the same hash the inventory request takes.
        { "_GET_PED_HELD_WEAPON_SPEC",            0x5EBD4F93250CD485ull, 0 },   // (Ped) -> Hash
        { "IS_PED_ARMED",                         0xF5C1568E3496F097ull, 0 },   // (Ped, int kinds) -> bool
        // Falls: the player's own ragdoll is played on the copies (ReVIved-MP knocks its copies out the same way).
        { "IS_PED_RAGDOLL",                       0xA7E3A4AAB81B1688ull, 0 },   // (Ped) -> bool
        { "TASK_KNOCKED_OUT",                     0xF5B6A5D706FBD80Full, 0 },   // (Ped, int ms, bool 0)
        // The game's interactions (vending machines, shops, objects): a use already started is stopped.
        { "IS_PED_RUNNING_TASK_ITEM_INTERACTION", 0x0742F4121381B7F0ull, 0 },   // (Ped, bool) -> bool
        { "CLEAR_PED_TASKS",                      0xE9500D321E10C3EDull, 0 },   // (Ped, bool, bool)
        // The world's damage with server_health: the character's health is a deep reserve, put back each frame.
        { "SET_ENTITY_MAX_HEALTH",                0x7A68274AE9918309ull, 0 },   // (Entity, int)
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
                    PHONE_STATE, PHONE_TASK, DESTROY_PHONE, DISABLE_CONTROL_ACTION, GET_PED_MONEY, CLEAR_AREA_OF_PEDS, SET_BLIP_TYPE_ENABLED, REQUEST_COLLISION, COLLISION_LOADED,
                    PLACE_ON_GROUND, SPECIAL_ABILITY_ACTIVE, SPECIAL_ABILITY_DISABLED, SPECIAL_ABILITY_RESET, SET_TIME_SCALE, GET_TIME_SCALE,
                    DESIRED_MOVE_BLEND, MIN_MOVE_BLEND, CLEAR_MIN_MOVE_BLEND,
                    PED_CAN_RAGDOLL, PED_CAN_RAGDOLL_IMPACT, GET_REL_GROUP, SET_REL_GROUP, FLEE_ATTRIBUTES,
                    TASK_JUMP, TASK_CLIMB, IS_PED_CLIMBING, GET_CLOCK_HOURS, GET_CLOCK_MINUTES, SET_CLOCK_TIME,
                    GET_CURRENT_PED_WEAPON, SET_CURRENT_PED_WEAPON, IS_AIM_CAM_ACTIVE, IS_PED_SHOOTING, GET_GAMEPLAY_CAM_ROT, SHOOT_BULLET,
                    AIM_WHILE_GOING, IS_PED_DUCKING, TASK_DUCK, AIMING_FROM_COVER, GOING_INTO_COVER, HELD_WEAPON_SPEC, IS_PED_ARMED,
                    IS_PED_RAGDOLL, TASK_KNOCKED_OUT, ITEM_INTERACTION_RUNNING, CLEAR_PED_TASKS, SET_ENTITY_MAX_HEALTH, kNatives };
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
        bool hideMoney = true;            // hide_money=0: the game's money counter left alone
        bool noSlowMotion = true;         // no_slow_motion=0: the special ability (concentration, both sticks) allowed online
        bool blockBlipNatives = true;     // block_blip_natives=0: the game's scripts may still put icons on the map (story off)
        std::vector<std::string> hideHudParts{ "hud" };   // hide_hud_parts= (names, comma separated; empty: HUD left on)
        bool noSpeech = true;             // no_speech=0: the game's own characters may talk (and their subtitles show)
        bool syncTime = true;             // sync_time=0: the time of day is left to this game (not the server's)
        bool serverHealth = true;         // server_health=0: the game's own health (falls, cars, NPCs hurt too)
        bool blockScriptStarts = true;    // block_script_starts=0: the game may still start its scripts once in the world (missions...)
        bool worldDamage = true;          // world_damage=0: with server_health, falls, crashes, fire and drowning do not hurt
        bool noInteractions = true;       // no_interactions=0: the game's interactions (vending machines, shops, objects) allowed online
        bool noQuickSelect = true;        // no_quick_select=0: the game's quick-select wheel / "landmarks" mode (hold D-pad down) allowed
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
        for (const wchar_t* key : { L"hide_money", L"no_slow_motion", L"block_blip_natives", L"no_speech", L"sync_time", L"server_health", L"block_script_starts", L"no_interactions", L"world_damage", L"no_quick_select" })
            if (GetPrivateProfileIntW(L"VI-MP", key, -1, ini.c_str()) == -1)
                WritePrivateProfileStringW(L"VI-MP", key, L"1", ini.c_str());
        g_set.hideMoney = GetPrivateProfileIntW(L"VI-MP", L"hide_money", 1, ini.c_str()) != 0;
        g_set.noSlowMotion = GetPrivateProfileIntW(L"VI-MP", L"no_slow_motion", 1, ini.c_str()) != 0;
        g_set.blockBlipNatives = GetPrivateProfileIntW(L"VI-MP", L"block_blip_natives", 1, ini.c_str()) != 0;
        g_set.noSpeech = GetPrivateProfileIntW(L"VI-MP", L"no_speech", 1, ini.c_str()) != 0;
        g_set.syncTime = GetPrivateProfileIntW(L"VI-MP", L"sync_time", 1, ini.c_str()) != 0;
        g_set.serverHealth = GetPrivateProfileIntW(L"VI-MP", L"server_health", 1, ini.c_str()) != 0;
        g_set.blockScriptStarts = GetPrivateProfileIntW(L"VI-MP", L"block_script_starts", 1, ini.c_str()) != 0;
        g_set.noInteractions = GetPrivateProfileIntW(L"VI-MP", L"no_interactions", 1, ini.c_str()) != 0;
        g_set.worldDamage = GetPrivateProfileIntW(L"VI-MP", L"world_damage", 1, ini.c_str()) != 0;
        g_set.noQuickSelect = GetPrivateProfileIntW(L"VI-MP", L"no_quick_select", 1, ini.c_str()) != 0;
        {
            wchar_t parts[256] = {};
            GetPrivateProfileStringW(L"VI-MP", L"hide_hud_parts", L"\x01", parts, 256, ini.c_str());
            if (parts[0] == 1)   // not in the file yet (empty: the HUD left on)
            {
                WritePrivateProfileStringW(L"VI-MP", L"hide_hud_parts", L"hud", ini.c_str());
                wcscpy_s(parts, L"hud");
            }
            g_set.hideHudParts.clear();
            std::string cur;
            for (const wchar_t* c = parts;; ++c)
            {
                if (*c == L',' || *c == 0)
                {
                    while (!cur.empty() && cur.back() == ' ')
                        cur.pop_back();
                    if (!cur.empty())
                        g_set.hideHudParts.push_back(cur);
                    cur.clear();
                    if (!*c)
                        break;
                }
                else if (!(*c == L' ' && cur.empty()) && *c < 128)
                    cur += static_cast<char>(*c);
            }
        }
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
    enum : int { kFlagSeated = 1, kFlagJumping = 2, kFlagRotation = 4, kFlagFreeHeight = 8, kFlagClimbing = 16, kFlagAiming = 32, kFlagCrouched = 64, kFlagRagdoll = 128 };   // 64: crouched or in cover   // 8: height not known (test bots): the copy keeps to the ground
    struct Snapshot
    {
        ULONGLONG at; float x, y, z, heading, speed; UINT64 vehicle = 0; int health = 1; int owner = 0;   // owner: in that player's vehicle
        float vx = 0, vy = 0, vz = 0, rx = 0, ry = 0, rz = 0;
        bool hasVel = false;
        int flags = 0;
        UINT32 weapon = 0;                 // the weapon in hand (0: none known)
        float aimYaw = 0, aimPitch = 0;    // where the camera looks (radians, like headings), while aiming or shooting
        UINT32 shots = 0;                  // shots fired so far (a counter: a rise is new shots)
        bool hasWeapon = false;            // a client that sends the four fields above
    };
    // What the network thread keeps per other player (under g_lock): the received states, on our clock.
    struct NetRemote
    {
        std::string name;
        std::deque<Snapshot> snaps;   // time order, a second or so
        bool gone = false;
        bool clockKnown = false;
        double clockOffset = 0;       // our clock minus theirs, as low as seen (the fastest packet), drifting up slowly
        ULONGLONG lastRecv = 0;       // when their last state came in (our clock)
        float gapMs = 0;              // the longest wait between two of their states lately (decays): a bad connection
                                      // gets a longer delay, so the copy always has a state ahead of it to go to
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
        ULONGLONG nextTask = 0, offSince = 0, farSince = 0;
        ULONGLONG taskAt = 0, dzSince = 0, headingAt = 0;
        float taskX = 0, taskY = 0, taskDirX = 0, taskDirY = 0;   // the walk task last given: its target and direction
        bool catchUp = false;
        float gait = 0;               // the gait of the last task (1 walk, 2 run, 3 sprint); the pace in between is set each frame
        int velBad = 0;               // frames its vehicle did not move as told (Follow)
        ULONGLONG taskSince = 0, retryAt = 0;
        // Its vehicle (script fiber only): made with the game's vehicle request, found right after, the
        // copy put in the driver's seat, then moved like the player's.
        Entity car{};
        UINT64 carModel = 0;
        ULONGLONG carAskedAt = 0;
        bool carSubmitted = false;
        bool carLost = false;   // asked once and not found: not asked again until they change vehicle
        int carRemakes = 0;     // made again after the game removed it (burnt): 3 times per vehicle at most
        Entity carBefore[16]{};  // the vehicles of that model already there when it was asked (not it)
        int carBeforeCount = 0;
        float carX = 0, carY = 0, carZ = 0;
        int copyHealth = 0;   // the copy's health as made: anything less was done here (a hit to send)
        UINT32 weaponShown = 0, weaponWant = 0;   // the weapon the copy was given / its player holds
        int weaponTries = 0;
        ULONGLONG weaponAt = 0, aimUntil = 0;
        float aimHeading = 0;
        UINT32 shotsSeen = 0;
        bool shotsKnown = false;
        ULONGLONG aimTaskAt = 0, duckAt = 0, koAt = 0;   // koAt: the copy last knocked down (its player's ragdoll)
        bool ragdoll = false;   // the aim pose task / the crouch last given
        float aimAtX = 0, aimAtY = 0, aimAtZ = 0;
        bool dead = false;    // shown dead (the player's health at 0), until they are back
        Entity seatedIn{};    // the vehicle the copy was seated in as a passenger
        float seatDz = 0.6f;  // the driver above the vehicle's origin (measured once seated): the position
                              // sent is the driver's, so the vehicle goes this much lower (it floated)
        ULONGLONG seatTryAt = 0, notSeatedSince = 0;
        // Its clothes (Outfits): the player's item list as last received, the one this copy wears, and the
        // game outfit being streamed in for it (0xFFFFFFFF none).
        std::string outfitHave;
        Entity outfitPed{};
        DWORD outfitH = 0xFFFFFFFF;
        UINT64 outfitReq[2]{};
        ULONGLONG outfitStart = 0, outfitNext = 0;
        Entity lookCar{};                 // the vehicle its car's look (paint, parts) was last worked on
        std::string lookDone;             // the look it has (preset + items as received)
        ULONGLONG lookNext = 0;
        int lookTries = 0;
        ULONGLONG dmgNext = 0;            // its car's damage: checked every 0.5 s
        int outfitTries = 0;
        std::string outfitTrying;
        bool wasJump = false, wasClimb = false;   // its player's jump / climb flags last frame
        ULONGLONG actionUntil = 0;                // a jump or climb plays until then (no walk order)
    };

    std::mutex g_lock;
    std::map<int, NetRemote> g_remotes;   // by player id, under g_lock (network side)
    std::map<int, Remote> g_draw;         // by player id, script fiber only (the copies in the game)
    std::map<int, UINT64> g_charIn;          // CHAR from the server: the character each player chose (0: the server's), under g_lock
    std::map<int, std::string> g_outfitIn;   // OUTFIT from the server: each player's clothes (item list), under g_lock
    std::map<int, std::string> g_dmgIn;      // DMG from the server: each player's car damage (12 hex digits), under g_lock
    std::map<int, std::pair<UINT32, std::string>> g_lookIn;   // LOOK from the server: each player's car (preset, item list), under g_lock
    struct Local
    {
        bool valid = false; float x = 0, y = 0, z = 0, heading = 0, speed = 0; ULONGLONG seq = 0; UINT64 vehicle = 0; int health = 1; int owner = 0;
        ULONGLONG at = 0; float vx = 0, vy = 0, vz = 0, rx = 0, ry = 0, rz = 0; int flags = 0;
        UINT32 weapon = 0; float aimYaw = 0, aimPitch = 0; UINT32 shots = 0;
    } g_local;
    // TIME from the server: the time of day (seconds after midnight), its pace (real ms per game minute, 0 =
    // still) and when it came (this clock), under g_lock.
    int g_timeSecs = -1, g_timeMinuteMs = 0;
    ULONGLONG g_timeAt = 0;
    std::deque<std::pair<int, int>> g_hurt;   // HURT from the server: (attacker, damage), for the fiber
    // Where this player comes back after a death, when a resource sets it (SetRespawnPoint): script fiber.
    bool g_respawnSet = false;
    float g_respawnX = 0, g_respawnY = 0, g_respawnZ = 0, g_respawnH = 0;
    void SetRespawnPoint(bool on, float x, float y, float z, float heading)
    {
        g_respawnSet = on && isfinite(x) && isfinite(y) && isfinite(z);
        g_respawnX = x;
        g_respawnY = y;
        g_respawnZ = z;
        g_respawnH = isfinite(heading) ? heading : 0.0f;
    }
    // Online health owned by VI-MP, not the game (server_health=1): this player's ped is invincible to the game
    // (falls, cars, NPCs, explosions do nothing); only the other players' hits (HURT from the server) take it
    // down, 0..100. At 0 the ped is killed for real (the game's death and respawn). Script fiber.
    constexpr int kMaxHealth = 100;
    int g_myHp = kMaxHealth;
    bool g_serverHealthOn = true;     // SetServerHealth (a resource), on top of server_health in VI-MP.ini
    void SetServerHealth(bool on) { g_serverHealthOn = on; }
    bool ServerHealthOn() { return g_set.serverHealth && g_serverHealthOn; }
    // This player's health, 0..100 (with the server's health off: -1, read the ped's instead).
    int OwnHealth() { return ServerHealthOn() ? g_myHp : -1; }
    // Healed or hurt by a resource (0 kills): the value is clamped to 0..100.
    // Told of each hit applied (attacker's server id, damage, health left): vimp_lua.inc, client event 'VI-MP:hurt'.
    void LuaHurt(int attacker, int damage, int hpLeft);
    void SetOwnHealth(int hp) { g_myHp = hp < 0 ? 0 : hp > kMaxHealth ? kMaxHealth : hp; }
    UINT32 g_myWeapon = 0;                    // this player's weapon spec in hand (script fiber): sent with each hit
    int g_lastAttacker = 0;                   // the last player whose hit was applied to this player (script fiber)
    ULONGLONG g_lastAttackerAt = 0;
    // For resources (kill feed): the server id of the last player who hurt this player and when (GetTickCount64);
    // 0 if none yet. Script fiber.
    int LastAttacker(ULONGLONG* at)
    {
        if (at)
            *at = g_lastAttackerAt;
        return g_lastAttacker;
    }
    std::deque<std::string> g_hits;           // HIT to send: our shots on the others' copies
    struct WorldCar { int owner; UINT64 model; float x, y, z, heading; };
    std::deque<WorldCar> g_vehIn;             // VEH from the server: vehicles another player made, to make here too
    struct Parked { Entity car; UINT64 model; bool settled = false; ULONGLONG since = 0; };   // vehicles the others left (script fiber);
                                                                                             // settled: put on the ground once it loaded
    struct VehClear { float x, y, z, radius; };
    std::deque<VehClear> g_vehClearIn;        // VEHCLEAR from the server (a staff /clear elsewhere), under g_lock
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
    // The client scripts (vimp_lua.inc): the server's CSCRIPT / CSTART / CSTOP / CEVENT lines for the fiber,
    // and the scripts' SEVENT lines to send. Under g_lock.
    std::deque<std::vector<std::string>> g_luaIn;
    std::deque<std::string> g_luaOut;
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
            if (f.size() >= 23)
            {
                s.weapon = static_cast<UINT32>(strtoul(f[19].c_str(), nullptr, 10));
                s.aimYaw = num(20), s.aimPitch = num(21);
                s.shots = static_cast<UINT32>(strtoul(f[22].c_str(), nullptr, 10));
                s.hasWeapon = true;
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
            if (r.lastRecv && recv > r.lastRecv)
            {
                const float gap = static_cast<float>(recv - r.lastRecv);
                r.gapMs = gap > r.gapMs ? gap : fmaxf(0.0f, r.gapMs - gap * 0.02f);   // back down over ~10 s of good states
            }
            r.lastRecv = recv;
            r.snaps.push_back(s);
            while (r.snaps.size() > 40)
                r.snaps.pop_front();
        }
        else if (f[0] == "DMG" && f.size() >= 3 && f[2].size() == 12)
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_dmgIn[atoi(f[1].c_str())] = f[2];
        }
        else if (f[0] == "LOOK" && f.size() >= 3)
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_lookIn[atoi(f[1].c_str())] = { static_cast<UINT32>(strtoul(f[2].c_str(), nullptr, 16)), f.size() >= 4 ? f[3].substr(0, 2048) : std::string() };
        }
        else if (f[0] == "TIME" && f.size() >= 2)
        {
            const int secs = atoi(f[1].c_str());
            if (secs >= 0 && secs < 24 * 3600)
            {
                std::lock_guard<std::mutex> l(g_lock);
                g_timeSecs = secs;
                g_timeMinuteMs = f.size() >= 3 ? std::max(0, atoi(f[2].c_str())) : 2000;
                g_timeAt = GetTickCount64();
            }
        }
        else if (f[0] == "CHAR" && f.size() >= 3)
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_charIn[atoi(f[1].c_str())] = _strtoui64(f[2].c_str(), nullptr, 16);
        }
        else if (f[0] == "OUTFIT" && f.size() >= 3)
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_outfitIn[atoi(f[1].c_str())] = f[2].substr(0, 2048);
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
            {
                std::lock_guard<std::mutex> l(g_lock);
                g_luaIn.push_back({ "CRESET" });   // (re)connected: the server sends every client script again
            }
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
            // Our own vehicles too (the game came back with the same player id): WorldCars skips any already here.
            if (c.model && g_vehIn.size() < 128)
                g_vehIn.push_back(c);
        }
        else if (f[0] == "VEHCLEAR" && f.size() >= 5)
        {
            VehClear c{ static_cast<float>(atof(f[1].c_str())), static_cast<float>(atof(f[2].c_str())), static_cast<float>(atof(f[3].c_str())),
                        static_cast<float>(atof(f[4].c_str())) };
            std::lock_guard<std::mutex> l(g_lock);
            if (g_vehClearIn.size() < 32)
                g_vehClearIn.push_back(c);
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
        else if ((f[0] == "CSCRIPT" || f[0] == "CSTART" || f[0] == "CSTOP" || f[0] == "CEVENT") && f.size() >= 2)
        {
            std::lock_guard<std::mutex> l(g_lock);
            if (g_luaIn.size() < 8192)
                g_luaIn.push_back(f);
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
                    if (buffer.size() > 8 * 1024 * 1024)   // a client script's line can be large (CSCRIPT)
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
                    std::deque<std::string> events;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        events.swap(g_luaOut);
                    }
                    for (const std::string& line : events)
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
                        char line[400];
                        sprintf_s(line, "POS\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%llu\t%d\t%d\t%llu\t%.3f\t%.3f\t%.3f\t%.2f\t%.2f\t%.2f\t%d\t%u\t%.3f\t%.3f\t%u",
                                  ok(me.x), ok(me.y), ok(me.z), ok(me.heading), ok(me.speed), me.vehicle, me.health, me.owner, me.at, ok(me.vx), ok(me.vy),
                                  ok(me.vz), ok(me.rx), ok(me.ry), ok(me.rz), me.flags, me.weapon, ok(me.aimYaw), ok(me.aimPitch), me.shots);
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

    bool PlaceOnGroundGuarded(const Entity& e);   // below (SettleParked)
    void Place(const Entity& e, const Snapshot& s)
    {
        // The tail as the title's scripts pass it to the SET_ENTITY_COORDS family.
        invokeVoid(N(SET_ENTITY_COORDS_NO_OFFSET), e, Vector3{ s.x, s.y, s.z, 0 }, false, false, 0, -1.0f);
        invokeVoid(N(SET_ENTITY_HEADING), e, s.heading);
        if ((s.flags & kFlagFreeHeight) && N(PLACE_ON_GROUND))
            PlaceOnGroundGuarded(e);   // a test bot: no real height, put on the ground below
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
        if (N(PED_CAN_RAGDOLL))
            invokeVoid(N(PED_CAN_RAGDOLL), r.ped, false);
        if (N(PED_CAN_RAGDOLL_IMPACT))
            invokeVoid(N(PED_CAN_RAGDOLL_IMPACT), r.ped, false);
        // On the player's side: the game's AI never makes the copy fight back (a copy hit or run over attacked
        // the player) or flee; what it does comes from its player only.
        if (N(GET_REL_GROUP) && N(SET_REL_GROUP) && N(PLAYER_PED_ID))
        {
            const Entity me = invoke<Entity>(N(PLAYER_PED_ID));
            const DWORD group = static_cast<DWORD>(invoke<UINT64>(N(GET_REL_GROUP), me));   // a 32-bit hash
            if (group)
                invokeVoid(N(SET_REL_GROUP), r.ped, group);
        }
        if (N(FLEE_ATTRIBUTES))
            invokeVoid(N(FLEE_ATTRIBUTES), r.ped, 0, false);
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
        {
            // The character the player chose (freeroam menu: female or male), else the server's.
            std::lock_guard<std::mutex> l(g_lock);
            const auto it = g_charIn.find(id);
            if (it != g_charIn.end() && it->second)
                return it->second;
        }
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

    void Move(Remote& r, const Snapshot& sent, ULONGLONG now)
    {
        const Vector3 cur = invoke<Vector3>(N(GET_ENTITY_COORDS), r.ped, false);
        // A test bot on foot has no real height (the one it started at): its copy keeps its own height and walks
        // on the ground (08:24 test: a bot floating in the air, put back at its start height on each snap).
        const bool freeHeight = (sent.flags & kFlagFreeHeight) != 0;
        Snapshot t = sent;
        if (freeHeight)
            t.z = cur.z;
        const float vx = t.vx, vy = t.vy;
        const float speed = sqrtf(vx * vx + vy * vy);
        const float dx = t.x - cur.x, dy = t.y - cur.y, dz = t.z - cur.z;
        const float horiz = sqrtf(dx * dx + dy * dy);
        // Standing or moving, with a margin (0.7 m/s to start, 0.35 to stop).
        const bool moving = r.blend > 0 ? speed >= 0.35f : speed >= 0.7f;
        // The gait (walk, run, sprint) from their speed; behind or ahead of them, only the pace in between changes,
        // every frame, with no new task (a new gait restarted the walk: the copy jerked, its walk looped).
        float blend = 0, behind = 0, base = 0;
        if (moving)
        {
            base = GaitFor(speed, r.gait);
            const float ux = vx / speed, uy = vy / speed;
            behind = dx * ux + dy * uy;
            blend = fminf(fmaxf(base + fminf(fmaxf(behind * 0.35f, -0.4f), 0.9f), 1.0f), 3.0f);
        }
        r.catchUp = false;
        // Off by a lot: put there.
        r.dzSince = fabsf(dz) > kSnapDz ? (r.dzSince ? r.dzSince : now) : 0;
        r.offSince = (blend == 0 && horiz > 0.6f) ? (r.offSince ? r.offSince : now) : 0;
        if (horiz > kSnapFar || (r.dzSince && now - r.dzSince > 400) || (r.offSince && now - r.offSince > 3000))
        {
            Place(r.ped, t);
            r.blend = 0;
            r.gait = 0;
            r.offSince = r.dzSince = 0;
            r.taskAt = 0;
            r.catchUp = false;
            return;
        }
        // Far behind a moving player for over 1.5 s (no pace catches up): put there once. (Pulled a few cm every
        // frame before: the copy shook all the time, 2-3 m behind on a tight turn.)
        r.farSince = (blend > 0 && horiz > 5.0f) ? (r.farSince ? r.farSince : now) : 0;
        if (r.farSince && now - r.farSince > 1500)
        {
            Place(r.ped, t);
            r.farSince = 0;
            r.taskAt = 0;
        }
        if (blend > 0)
        {
            // Toward where they will be (kLead ahead), but the task's target far beyond it along that line: the
            // copy never "arrives" (it slowed down and started again from standing at each new target, 0.8 s
            // ahead). A new task only when the way turns, the gait changes, or every 2.5 s.
            const float px = t.x + vx * kLead, py = t.y + vy * kLead;
            float dirX = px - cur.x, dirY = py - cur.y;
            const float len = sqrtf(dirX * dirX + dirY * dirY);
            if (len > 0.01f)
                dirX /= len, dirY /= len;
            else
                dirX = vx / speed, dirY = vy / speed;
            const float far_ = fmaxf(6.0f, speed * 3.0f);
            const float ax = cur.x + dirX * far_, ay = cur.y + dirY * far_;
            const bool settled = r.taskAt && now - r.taskAt > 250;
            const bool need = base != r.gait || !r.taskAt ||
                              (settled && dirX * r.taskDirX + dirY * r.taskDirY < 0.94f) ||   // turned > 20 degrees
                              now - r.taskAt > 2500;
            if (need)
            {
                GoTo(r.ped, ax, ay, t.z, blend);
                if (N(DESIRED_MOVE_BLEND))
                    invokeVoid(N(DESIRED_MOVE_BLEND), r.ped, blend);   // straight on at that pace, no start from standing
                r.taskAt = now;
                r.taskX = ax, r.taskY = ay, r.taskDirX = dirX, r.taskDirY = dirY;
            }
            if (N(DESIRED_MOVE_BLEND))
                invokeVoid(N(DESIRED_MOVE_BLEND), r.ped, blend);   // the pace, a little faster when behind, slower when ahead
            if (N(MIN_MOVE_BLEND))
                invokeVoid(N(MIN_MOVE_BLEND), r.ped, blend);   // every frame while they move (the game's rule for it)
        }
        else if (r.blend > 0 || (horiz > 0.6f && (!r.taskAt || now - r.taskAt > 1000)))
        {
            if (r.blend > 0 && N(CLEAR_MIN_MOVE_BLEND))
                invokeVoid(N(CLEAR_MIN_MOVE_BLEND), r.ped);   // stopping: the pace is no longer held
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
        r.gait = base;
    }

    bool CarStep(int id, Remote& r, const Snapshot& s, ULONGLONG now);

    // The server's character for this player too (not Lucia or Jason): a ped of that model is made where
    // the player stands (as the others' copies are), the player is handed to it and the story character's
    // ped hidden. Again if the game gives the story character back (a respawn); five tries at most.
    bool g_ownModelDone = false;   // this player is the server's character (or will not be)

    // The character this player chose (RequestOwnCharacter, from a resource's menu): script fiber only.
    constexpr UINT64 kCharFemale = 0x359C45C3DC9C9E9Cull;   // a_f_x_aa_genpop_casual_mixed_mid_00
    constexpr UINT64 kCharMale = 0x6F4A92E77592F563ull;     // a_m_x_aa_genpop_casual_mixed_mid_00
    UINT64 g_charWant = 0;        // 0: the server's character
    bool g_charChosen = false;    // a choice was made this session (sent again after a reconnect, 0 too)
    bool g_charAsked = false;     // a new choice waits for OwnModel

    void SendOwnCharacter()
    {
        static int sentTo = -1;
        static UINT64 sentWant = ~0ull;
        int id;
        {
            std::lock_guard<std::mutex> l(g_lock);
            id = g_myId;
        }
        if (!g_charChosen || !id || (id == sentTo && g_charWant == sentWant))
            return;
        sentTo = id;
        sentWant = g_charWant;
        char line[40];
        snprintf(line, sizeof(line), "CHAR\t%016llX", static_cast<unsigned long long>(g_charWant));
        std::lock_guard<std::mutex> l(g_lock);
        g_adminOut.push_back(line);
    }

    // kind 0: the server's character, 1: female, 2: male. The switch is made by OwnModel (every spawn and
    // respawn), and the others draw this player with it (CHAR, kept by the server for later joiners).
    bool RequestOwnCharacter(int kind)
    {
        if (kind < 0 || kind > 2)
            return false;
        g_charWant = kind == 1 ? kCharFemale : kind == 2 ? kCharMale : 0;
        g_charChosen = true;
        g_charAsked = true;
        SendOwnCharacter();
        Log("VI-MP: character chosen: %s", kind == 1 ? "female" : kind == 2 ? "male" : "the server's");
        return true;
    }

    void OwnModel(const Entity& ped, const Vector3& p, float heading, ULONGLONG now)
    {
        static Remote self;
        static int tries = 0;
        static ULONGLONG nextCheck = 0;
        static Entity lastMade{};
        SendOwnCharacter();
        if (g_charAsked && !self.strong)
        {
            // A new choice: five more tries, checked at once.
            g_charAsked = false;
            if (self.ped.valid())
                DeletePed(self.ped);
            self = Remote{};
            tries = 0;
            nextCheck = 0;
        }
        UINT64 want;
        {
            std::lock_guard<std::mutex> l(g_lock);
            want = g_world.model;
        }
        if (g_charWant)
            want = g_charWant;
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
            // A character made here before (an earlier choice) is not the story's: removed, not kept hidden.
            if (lastMade.valid() && SameEntity(lastMade, ped))
            {
                Entity old = ped;
                DeletePed(old);
            }
            lastMade = made;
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
                g_hits.push_back("HIT\t" + std::to_string(id) + "\t" + std::to_string(damage) + "\t" + std::to_string(g_myWeapon));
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
        if (g_respawnSet)
        {
            // A resource chose where this player comes back (VI-MPSpawn): used instead of the server's arrival point.
            w.x = g_respawnX;
            w.y = g_respawnY;
            w.z = g_respawnZ;
            w.heading = g_respawnH;
            w.spawn = true;
        }
        const bool own = ServerHealthOn();
        static bool wasOwn = false, killed = false, sawDead = false;
        static ULONGLONG nextGuard = 0;
        if (wasOwn && !own && N(SET_ENTITY_INVINCIBLE))
            invokeVoid(N(SET_ENTITY_INVINCIBLE), ped, false);   // turned off: the game's health again
        wasOwn = own;
        if (own)
        {
            for (const auto& [attacker, damage] : hurt)
                if (g_myHp > 0 && damage > 0)
                {
                    g_myHp = g_myHp > damage ? g_myHp - damage : 0;
                    if (attacker)
                        Log("VI-MP: hit by player %d (%d), health %d", attacker, damage, g_myHp);
                    else
                        Log("VI-MP: hurt by the world (fall, crash, fire, water) (%d), health %d", damage, g_myHp);
                    g_lastAttacker = attacker;
                    g_lastAttackerAt = GetTickCount64();
                    LuaHurt(attacker, damage, g_myHp);
                }
            hurt.clear();
            const bool gameDead = N(IS_ENTITY_DEAD) && invoke<bool>(N(IS_ENTITY_DEAD), ped);
            if (killed && gameDead)
                sawDead = true;
            if (killed && sawDead && !gameDead)
            {
                killed = sawDead = false;   // the game respawned the player: full health again
                g_myHp = kMaxHealth;
            }
            // The world's damage (falls, crashes, fire, water): the game still hurts the character, but its health
            // is a deep reserve (kReserve) put back each frame. What it lost is turned into VI-MP points (the
            // game's own full health = 100 points) and sent to the server as a hit from player 0, the world:
            // VI-MPHealth / VI-MPWeapons decide (the 09:15 test: a jump from a car at full speed took nothing).
            static float worldLoss = 0;
            static ULONGLONG worldSentAt = 0;
            static int gameFull = 0;
            constexpr int kReserve = 5000;
            const bool world = g_set.worldDamage && N(SET_ENTITY_MAX_HEALTH);
            if (world && !killed && g_myHp > 0 && !gameDead)
            {
                if (N(SET_ENTITY_INVINCIBLE) && now >= nextGuard)
                {
                    nextGuard = now + 250;
                    invokeVoid(N(SET_ENTITY_INVINCIBLE), ped, false);
                }
                const int max = N(GET_ENTITY_MAX_HEALTH) ? invoke<int>(N(GET_ENTITY_MAX_HEALTH), ped) : 0;
                if (max != kReserve)
                {
                    if (max > 0 && max < kReserve)
                        gameFull = max;   // the game's own full health (a new ped or a respawn sets it again)
                    invokeVoid(N(SET_ENTITY_MAX_HEALTH), ped, kReserve);
                    invokeVoid(N(SET_ENTITY_HEALTH), ped, kReserve, 0);
                }
                else
                {
                    const int now_hp = invoke<int>(N(GET_ENTITY_HEALTH), ped);
                    if (now_hp > 0 && now_hp < kReserve)
                    {
                        worldLoss += static_cast<float>(kReserve - now_hp) * kMaxHealth / static_cast<float>(gameFull > 0 ? gameFull : 200);
                        invokeVoid(N(SET_ENTITY_HEALTH), ped, kReserve, 0);
                    }
                }
                if (worldLoss >= 1.0f && now - worldSentAt >= 200)
                {
                    const int points = static_cast<int>(worldLoss);
                    worldLoss -= static_cast<float>(points);
                    worldSentAt = now;
                    std::lock_guard<std::mutex> l(g_lock);
                    g_hits.push_back("HIT\t" + std::to_string(g_myId) + "\t" + std::to_string(points) + "\t0");
                }
            }
            else if (!killed && g_myHp > 0 && !gameDead && now >= nextGuard)
            {
                // Invincible to the game, its health bar kept full (set again: a respawn or a new ped resets it).
                nextGuard = now + 250;
                if (N(SET_ENTITY_INVINCIBLE))
                    invokeVoid(N(SET_ENTITY_INVINCIBLE), ped, true);
                const int full = N(GET_ENTITY_MAX_HEALTH) ? invoke<int>(N(GET_ENTITY_MAX_HEALTH), ped) : 0;
                if (full > 0 && invoke<int>(N(GET_ENTITY_HEALTH), ped) < full)
                    invokeVoid(N(SET_ENTITY_HEALTH), ped, full, 0);
            }
            if (world && gameDead && !killed && g_myHp > 0)
            {
                Log("VI-MP: killed by the world (the game's own death)");
                LuaHurt(0, g_myHp, 0);
                g_myHp = 0;
                g_lastAttacker = 0;
                killed = sawDead = true;
                worldLoss = 0;
            }
            else if (g_myHp <= 0 && !killed && !gameDead)
            {
                killed = true;
                // Out of health: killed for real, so the game plays the death and its respawn.
                if (N(SET_ENTITY_INVINCIBLE))
                    invokeVoid(N(SET_ENTITY_INVINCIBLE), ped, false);
                invokeVoid(N(SET_ENTITY_HEALTH), ped, 0, 0);
            }
        }
        int hp = own ? (killed ? 0 : g_myHp) : invoke<int>(N(GET_ENTITY_HEALTH), ped);
        for (const auto& [attacker, damage] : hurt)
            if (hp > 0)
            {
                hp = hp > damage ? hp - damage : 0;
                invokeVoid(N(SET_ENTITY_HEALTH), ped, hp, 0);
                Log("VI-MP: hit by player %d (%d), health %d", attacker, damage, hp);
                g_lastAttacker = attacker;
                g_lastAttackerAt = GetTickCount64();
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
            killed = sawDead = false;
            g_myHp = kMaxHealth;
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
    // The world is clean around the player (a whole pass of the removal found nothing left to do): the loading
    // screen stays until then, so the game's passers-by and traffic are never seen at the arrival.
    bool g_worldClean = false;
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
        int byType[16]{}, removed = 0, hiddenNow = 0, left = 0;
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
                if (budget-- <= 0)
                {
                    // Removed next pass; hidden at once so it is never seen meanwhile (cars showed up when the
                    // camera turned: more streamed in than one pass removes).
                    HideAmbient(found[i], false);
                    ++left;
                }
                else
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
        // Clean: a pass with nothing left over (and at least 2 s of passes, the game refills at first).
        static ULONGLONG firstPass = 0;
        if (!firstPass)
            firstPass = now;
        if (!g_worldClean && left == 0 && now - firstPass >= 2000)
        {
            g_worldClean = true;
            Log("VI-MP: world: clean around the player (%.1f s of removal)", (now - firstPass) / 1000.0f);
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
                // 64 bits with the blip tag 2 above: the game's own calls pass 0x200025003 (GET_BLIP_COORDS, 07:03
                // trace); the bare 0x25003 found nothing ("0 hidden" in every log).
                const UINT64 handle = (2ull << 32) | (((cursor / kBlipGens) << 8) | ((cursor % kBlipGens) + 1));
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

    // --- The game's own tables (read only), at their place in game build 1.0.2.1 --------------------------
    // Addresses from VIper's layout (viper-community/viper, GPL-3.0, crates/viper-layout/src/game.rs), each used
    // only after the code that reads it has been found byte for byte at its place: another build reads nothing.
    struct GameSite { UINT32 rva; const UINT8* bytes; size_t n; };
    bool SiteMatchesGuarded(const UINT8* at, const UINT8* bytes, size_t n)
    {
        // The first byte may be ScriptHookVI's survey int3 (a native handler's entry while the survey runs).
        __try { return (at[0] == bytes[0] || at[0] == 0xCC) && memcmp(at + 1, bytes + 1, n - 1) == 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    void ReadBytesGuarded(UINT64 at, UINT8* out, size_t n)
    {
        __try { memcpy(out, reinterpret_cast<const void*>(at), n); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    bool SiteOk(const GameSite& s)
    {
        const UINT64 base = shviGameBase();
        return base && SiteMatchesGuarded(reinterpret_cast<const UINT8*>(base + s.rva), s.bytes, s.n);
    }

    // Every blip type the game's data defines (the pause map's shops, activities, "?"... are blips of these
    // types, made by the game itself, not by its scripts): `movzx edx, word [rip+count]; mov rcx, [rip+table]`
    // in Blip_SetTypeFromData; 40-byte entries sorted by their u32 hash.
    const UINT8 kBlipTypesReadBytes[] = { 0x0f, 0xb7, 0x15, 0x19, 0x34, 0xf4, 0x06, 0x48, 0x8b, 0x0d, 0x0a, 0x34, 0xf4, 0x06 };
    constexpr UINT32 kBlipTypes = 0x0999AA00, kBlipTypeCount = 0x0999AA08, kBlipTypeEntry = 40;
    int ReadBlipTypesGuarded(UINT64 base, std::vector<UINT32>& out)
    {
        __try
        {
            const UINT8* table = *reinterpret_cast<UINT8* const*>(base + kBlipTypes);
            const UINT32 n = *reinterpret_cast<const UINT16*>(base + kBlipTypeCount);
            if (!table || n == 0 || n > 8192)
                return 0;
            for (UINT32 i = 0; i < n; ++i)
                out.push_back(*reinterpret_cast<const UINT32*>(table + i * kBlipTypeEntry));
            return static_cast<int>(n);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -1;
        }
    }

    // --- The game's own "Money" HUD option (Settings > Interface: display.playerStatus.money) ----------------
    // The pause menu's options never go through the scripts: they live in the profile settings the game keeps
    // in memory (and saves to saves-mp\...\SettingsProfileSettings, JSON with joaat keys). The settings are
    // parser-made structures, so the game's own member tables give each field's offset: a member's data starts
    // with its u32 name hash, a zero u32, then the u64 offset in its structure. With those offsets, the live
    // display settings are found in the game's heap by their shape (floats and small values at their places)
    // and money is set to off there, as if the player had turned it off in the menu.
    namespace money
    {
        constexpr UINT32 kSharpen = 0xbfa89537, kSafeframe = 0xf11f9fe5, kUiScaling = 0xafa35783, kPlayerStatus = 0x3588d43d,
                         kNavigation = 0xb8462278, kRadarMode = 0x75953d64, kCompassMode = 0xc7fbada1,
                         kStatusA = 0x9ac36035, kWanted = 0x4b6fbf61, kStatusC = 0x218f6616, kMoney = 0xa49d0765, kVehicleNames = 0x9d7325a4;
        struct Offsets { INT64 sharpen = -1, safeframe = -1, uiScaling = -1, status = -1, nav = -1, radarMode = -1, compassMode = -1, a = -1, wanted = -1, c = -1, money = -1, names = -1; };

        std::mutex g_msgLock;
        std::vector<std::string> g_msgs;
        std::atomic<int> g_state{ 0 };   // 0 idle, 1 running, 2 done (set), 3 gave up
        void Say(const char* fmt, ...)
        {
            char line[512];
            va_list a;
            va_start(a, fmt);
            vsnprintf(line, sizeof(line), fmt, a);
            va_end(a);
            std::lock_guard<std::mutex> l(g_msgLock);
            g_msgs.emplace_back(line);
        }

        bool ImageGuarded(UINT64 base, UINT64& size)
        {
            __try
            {
                const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
                if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                    return false;
                const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
                if (nt->Signature != IMAGE_NT_SIGNATURE)
                    return false;
                size = nt->OptionalHeader.SizeOfImage;
                return size > 0x1000 && size < 0x40000000ull;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        // Member data hits for one hash in a readable range: u32 hash, u32 0, u64 offset (< limit).
        int MemberHitsGuarded(const UINT8* from, size_t n, UINT32 hash, UINT64 limit, INT64* offs, int maxOut)
        {
            int k = 0;
            __try
            {
                for (size_t i = 0; i + 16 <= n && k < maxOut; i += 4)
                {
                    if (*reinterpret_cast<const UINT32*>(from + i) != hash || *reinterpret_cast<const UINT32*>(from + i + 4) != 0)
                        continue;
                    const UINT64 off = *reinterpret_cast<const UINT64*>(from + i + 8);
                    if (off < limit)
                        offs[k++] = static_cast<INT64>(off);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
            return k;
        }

        // One member's offset from the game image's readable sections; -1 when not found or not one value.
        INT64 MemberOffset(UINT64 base, UINT64 size, UINT32 hash, UINT64 limit, const char* name)
        {
            INT64 all[16];
            int n = 0;
            for (UINT64 at = base; at < base + size && n < 16;)
            {
                MEMORY_BASIC_INFORMATION mi{};
                if (!VirtualQuery(reinterpret_cast<void*>(at), &mi, sizeof(mi)))
                    break;
                const UINT64 end = std::min<UINT64>(reinterpret_cast<UINT64>(mi.BaseAddress) + mi.RegionSize, base + size);
                const DWORD p = mi.Protect & 0xff;
                if (mi.State == MEM_COMMIT && (p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_WRITECOPY))
                    n += MemberHitsGuarded(reinterpret_cast<const UINT8*>(at), static_cast<size_t>(end - at), hash, limit, all + n, 16 - n);
                at = end;
            }
            INT64 pick = -1;
            bool same = n > 0;
            for (int i = 0; i < n; ++i)
                if (all[i] != all[0])
                    same = false;
            if (same)
                pick = all[0];
            char list[160] = {};
            for (int i = 0, w = 0; i < n && w < 150; ++i)
                w += snprintf(list + w, sizeof(list) - w, "%s0x%llx", i ? "," : "", static_cast<unsigned long long>(all[i]));
            Say("VI-MP: money option: member %s (%08X): %d place(s) in the game [%s] -> %s", name, hash, n, list, pick >= 0 ? "used" : "not used");
            return pick;
        }

        bool Flt(const UINT8* p, float lo, float hi)
        {
            const float f = *reinterpret_cast<const float*>(p);
            return f >= lo && f <= hi;
        }
        bool Bool(const UINT8* p) { return *p <= 1; }

        // Display settings at d? Every checked field must look right; returns money's byte, or nullptr.
        UINT8* MatchGuarded(UINT8* d, const Offsets& o)
        {
            __try
            {
                const UINT8* s = d + o.status;
                const UINT8* v = d + o.nav;
                if (!Flt(d + o.safeframe, 0.5f, 1.0f) || !Flt(d + o.safeframe + 4, 0.5f, 1.0f) || !Flt(d + o.sharpen, 0.0f, 2.0f))
                    return nullptr;
                if (*reinterpret_cast<const UINT32*>(d + o.sharpen) == 0 && *reinterpret_cast<const UINT32*>(d + o.safeframe) == 0)
                    return nullptr;
                if (*reinterpret_cast<const UINT32*>(d + o.uiScaling) > 8 || *reinterpret_cast<const UINT32*>(v + o.radarMode) > 8 || *reinterpret_cast<const UINT32*>(v + o.compassMode) > 8)
                    return nullptr;
                if (!Bool(s + o.a) || !Bool(s + o.wanted) || !Bool(s + o.c) || !Bool(s + o.names) || !Bool(s + o.money))
                    return nullptr;
                // The five player-status switches are on by default: at least three of the four others on.
                if (s[o.a] + s[o.wanted] + s[o.c] + s[o.names] < 3)
                    return nullptr;
                return d + o.status + o.money;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
        }

        // Scan one heap range for the display settings, anchored on the safeframe vector (two floats).
        int ScanGuarded(UINT8* from, size_t n, const Offsets& o, UINT8** out, int maxOut)
        {
            int k = 0;
            __try
            {
                for (size_t i = 0; i + 8 <= n && k < maxOut; i += 4)
                {
                    const UINT32 x = *reinterpret_cast<const UINT32*>(from + i);
                    if (x != 0x3f800000 || *reinterpret_cast<const UINT32*>(from + i + 4) != 0x3f800000)
                        continue;
                    if (static_cast<INT64>(i) < o.safeframe)
                        continue;
                    UINT8* d = from + i - o.safeframe;
                    if (UINT8* m = MatchGuarded(d, o))
                        out[k++] = m;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
            return k;
        }

        bool SetGuarded(UINT8* m)
        {
            __try { *m = 0; return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        // Diagnostics when the member data is not where expected: where the hash is at all (image and heap),
        // with the bytes around it, so the layout can be read from the log.
        int HashSitesGuarded(const UINT8* from, size_t n, UINT32 hash, const UINT8** out, int maxOut)
        {
            int k = 0;
            __try
            {
                for (size_t i = 16; i + 24 <= n && k < maxOut; i += 4)
                    if (*reinterpret_cast<const UINT32*>(from + i) == hash)
                        out[k++] = from + i;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
            return k;
        }
        void DumpHash(UINT64 base, UINT64 size, UINT32 hash, const char* name)
        {
            const UINT8* hits[10];
            int n = 0, inImage = 0;
            for (UINT64 at = 0x10000; at < 0x7FFFFFFF0000ull && n < 10;)
            {
                MEMORY_BASIC_INFORMATION mi{};
                if (!VirtualQuery(reinterpret_cast<void*>(at), &mi, sizeof(mi)))
                    break;
                const UINT64 rb = reinterpret_cast<UINT64>(mi.BaseAddress), re = rb + mi.RegionSize;
                const DWORD pr = mi.Protect & 0xff;
                const bool image = rb >= base && rb < base + size;
                if (mi.State == MEM_COMMIT && !(mi.Protect & PAGE_GUARD) && mi.RegionSize < 0x100000000ull &&
                    (pr == PAGE_READONLY || pr == PAGE_READWRITE || pr == PAGE_WRITECOPY || pr == PAGE_EXECUTE_READ || pr == PAGE_EXECUTE_READWRITE) &&
                    (image || (mi.Type == MEM_PRIVATE && pr == PAGE_READWRITE)))
                {
                    const int got = HashSitesGuarded(reinterpret_cast<const UINT8*>(rb), static_cast<size_t>(mi.RegionSize), hash, hits + n, (image ? 4 : 10) - n);
                    if (image)
                        inImage += got;
                    n += got;
                }
                at = re;
            }
            Say("VI-MP: money option: %s (%08X) found %d time(s), %d in the game image", name, hash, n, inImage);
            for (int i = 0; i < n; ++i)
            {
                UINT8 b[40] = {};
                ReadBytesGuarded(reinterpret_cast<UINT64>(hits[i]) - 16, b, sizeof(b));
                char hex[130] = {};
                for (int j = 0, w = 0; j < 40; ++j)
                    w += snprintf(hex + w, sizeof(hex) - w, "%02X", b[j]);
                const UINT64 a = reinterpret_cast<UINT64>(hits[i]);
                Say("VI-MP: money option:   %s+%llX: %s", (a >= base && a < base + size) ? "game" : "heap",
                    static_cast<unsigned long long>((a >= base && a < base + size) ? a - base : a), hex);
            }
        }

        DWORD WINAPI Thread(LPVOID)
        {
            const UINT64 base = shviGameBase();
            UINT64 size = 0;
            if (!base || !ImageGuarded(base, size))
            {
                Say("VI-MP: money option: the game image could not be read");
                g_state = 3;
                return 0;
            }
            Offsets o;
            o.sharpen = MemberOffset(base, size, kSharpen, 0x4000, "sharpenIntensity");
            o.safeframe = MemberOffset(base, size, kSafeframe, 0x4000, "safeframePercentage");
            o.uiScaling = MemberOffset(base, size, kUiScaling, 0x4000, "uiScaling");
            o.status = MemberOffset(base, size, kPlayerStatus, 0x4000, "playerStatus");
            o.nav = MemberOffset(base, size, kNavigation, 0x4000, "navigation");
            o.radarMode = MemberOffset(base, size, kRadarMode, 0x400, "radarMode");
            o.compassMode = MemberOffset(base, size, kCompassMode, 0x400, "compassMode");
            o.a = MemberOffset(base, size, kStatusA, 0x100, "playerStatus[0]");
            o.wanted = MemberOffset(base, size, kWanted, 0x100, "wantedStars");
            o.c = MemberOffset(base, size, kStatusC, 0x100, "playerStatus[2]");
            o.money = MemberOffset(base, size, kMoney, 0x100, "money");
            o.names = MemberOffset(base, size, kVehicleNames, 0x100, "vehicleNames");
            const INT64 all[] = { o.sharpen, o.safeframe, o.uiScaling, o.status, o.nav, o.radarMode, o.compassMode, o.a, o.wanted, o.c, o.money, o.names };
            for (const INT64 v : all)
                if (v < 0)
                {
                    Say("VI-MP: money option: not every field's place is known: the game's Money option left alone");
                    DumpHash(base, size, kMoney, "money");
                    DumpHash(base, size, kPlayerStatus, "playerStatus");
                    g_state = 3;
                    return 0;
                }
            // The game's heap: committed, private, read-write memory outside the image. Once found, the copies
            // are kept: Money is put back to off every second (a player turning it on in the menu sees it go
            // off again online; every other option stays theirs). A copy that no longer looks right is dropped,
            // and the heap is searched again when none is left.
            UINT8* found[8];
            int n = 0, misses = 0;
            bool said = false;
            while (!g_stop)
            {
                if (n == 0)
                {
                    const ULONGLONG t0 = GetTickCount64();
                    UINT64 scanned = 0;
                    for (UINT64 at = 0x10000; at < 0x7FFFFFFF0000ull && n < 8;)
                    {
                        MEMORY_BASIC_INFORMATION mi{};
                        if (!VirtualQuery(reinterpret_cast<void*>(at), &mi, sizeof(mi)))
                            break;
                        const UINT64 rb = reinterpret_cast<UINT64>(mi.BaseAddress), re = rb + mi.RegionSize;
                        if (mi.State == MEM_COMMIT && mi.Type == MEM_PRIVATE && (mi.Protect & 0xff) == PAGE_READWRITE && !(mi.Protect & PAGE_GUARD)
                            && (rb >= base + size || re <= base) && mi.RegionSize < 0x100000000ull)
                        {
                            n += ScanGuarded(reinterpret_cast<UINT8*>(rb), static_cast<size_t>(mi.RegionSize), o, found + n, 8 - n);
                            scanned += mi.RegionSize;
                        }
                        at = re;
                    }
                    if (n == 0)
                    {
                        if (++misses == 6)
                        {
                            Say("VI-MP: money option: the display settings were not found: the game's Money option left alone");
                            g_state = 3;
                            return 0;
                        }
                        Sleep(10000);
                        continue;
                    }
                    Say("VI-MP: money option: %d copy(ies) of the display settings found in %llu MB (%llu ms): Money kept off online",
                        n, static_cast<unsigned long long>(scanned >> 20), static_cast<unsigned long long>(GetTickCount64() - t0));
                    g_state = 2;
                    said = false;
                }
                int set = 0;
                for (int i = 0; i < n;)
                {
                    UINT8* d = found[i] - o.status - o.money;
                    if (MatchGuarded(d, o) != found[i])
                    {
                        found[i] = found[--n];
                        continue;
                    }
                    if (*found[i] && SetGuarded(found[i]))
                        ++set;
                    ++i;
                }
                if (set && !said)
                {
                    said = true;   // once a search: the menu may turn it on many times
                    Say("VI-MP: money option: Money was on (game menu or settings): set to off");
                }
                Sleep(n ? 1000 : 30000);
            }
            return 0;
        }

        // On the script fiber: start once the world is up, and pass the thread's lines to the log.
        void Tick(bool worldUp)
        {
            {
                std::vector<std::string> msgs;
                {
                    std::lock_guard<std::mutex> l(g_msgLock);
                    msgs.swap(g_msgs);
                }
                for (const std::string& m : msgs)
                    Log("%s", m.c_str());
            }
            if (!worldUp || !g_set.hideMoney || g_state != 0)
                return;
            g_state = 1;
            if (HANDLE t = CreateThread(nullptr, 0, Thread, nullptr, 0, nullptr))
                CloseHandle(t);
            else
                g_state = 3;
        }
    }

    void BlipTypesOff(ULONGLONG now)
    {
        static ULONGLONG next = 0;
        static bool broken = false, logged = false, tableTried = false;
        // All the game's blip types, once its table is filled (the map is up): the icons the game itself puts
        // on the map go with their types (07:23 screenshot: shops, activities, "?" after all script ways were blocked).
        // Off since 08:15: turning every type off hid nothing of the game's (its icons stayed) but did hide
        // the players' own icons (resources: same types). The game's icons go through the blip pool now.
        if (false && !tableTried && g_set.blockBlipNatives && now >= next)
        {
            static const GameSite site{ 0x02A575E8, kBlipTypesReadBytes, sizeof(kBlipTypesReadBytes) };
            if (!SiteOk(site))
            {
                tableTried = true;
                Log("VI-MP: map icons: the game's blip type table is not where this build keeps it: types not read");
            }
            else
            {
                std::vector<UINT32> types;
                const int n = ReadBlipTypesGuarded(shviGameBase(), types);
                if (n != 0)
                {
                    tableTried = true;
                    for (const UINT32 t : types)
                        if (std::find(g_set.blipTypesOff.begin(), g_set.blipTypesOff.end(), t) == g_set.blipTypesOff.end())
                            g_set.blipTypesOff.push_back(t);
                    logged = false;
                    Log("VI-MP: map icons: %d blip types in the game's table (%s)", n, n > 0 ? "all turned off" : "read faulted");
                }
            }
        }
        if (broken || !N(SET_BLIP_TYPE_ENABLED) || g_set.blipTypesOff.empty() || now < next)
            return;
        // The scripts can no longer turn a type on again (blocked); a few types every 100 ms, the whole list
        // about every 2 s once it is long.
        next = now + (g_set.blipTypesOff.size() > 16 ? 2000 : 100);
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

    // --- The map's own icons, from the game's blip pool -----------------------------------------------------
    // The pause map's shops, activities and "?" are blips the game makes itself (no script, and turning
    // their types off does not take them away: 07:53 test, 1101 types off, icons still there). Every live blip
    // in the pool that sits on a fixed point (the point provider) is removed, the way the game removes one;
    // blips that follow an entity (the player's arrow, cars) are left. Addresses from VIper's layout
    // (viper-community/viper, GPL-3.0, crates/viper-layout/src/game.rs), each checked byte for byte.
    namespace poolblips
    {
        const UINT8 kMgrReadBytes[] = { 0x48, 0x8b, 0x05, 0x89, 0x03, 0xd8, 0x08, 0xc3 };
        const UINT8 kPoolReadBytes[] = { 0x48, 0x8b, 0x0d, 0xbb, 0xa6, 0xfa, 0x06 };
        const UINT8 kFromIdBytes[] = { 0x56, 0x48, 0x83, 0xec, 0x30, 0x48, 0x8d, 0x74, 0x24, 0x28, 0x49, 0x89, 0xf0, 0xe8, 0x0e, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x06, 0x48, 0x83, 0xc4 };
        const UINT8 kRemoveBytes[] = { 0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0x01, 0x48, 0x89, 0xd6, 0xff, 0x50, 0x40, 0x48, 0x85, 0xf6, 0x74, 0x12, 0x0f, 0xb6, 0x86, 0x4a, 0x01 };
        constexpr UINT32 kMgrRead = 0x00C1A840, kMgr = 0x0999ABD0, kPoolRead = 0x00C1C166, kPool = 0x07BC6828, kFromId = 0x00C1A850, kRemove = 0x001F1400,
                         kPointVtable = 0x066E0090;
        constexpr size_t kType = 136, kProvider = 176, kId = 320, kRefs = 329, kRemoving = 330, kApplied = 331, kPoolCapacity = 12, kPoolUsed = 16;

        int g_ok = -1;          // -1 not checked, 0 not this build, 1 ready
        UINT32 g_itemSize = 0;  // the pool's item size, found from its first live blip
        bool g_logged = false;

        bool Plausible(UINT64 p) { return p >= 0x10000 && p < 0x7FFFFFFF0000ull; }
        bool ReadU64Guarded(UINT64 at, UINT64& out)
        {
            __try { out = *reinterpret_cast<const UINT64*>(at); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        // The pool's storage: items pointer at +0 and the item size found by trying the sizes a blip can have
        // (it is at least 332 bytes): a size is right when the game's own Blip_FromId gives back the very
        // slot for the id read in it, for two different slots.
        UINT32 FindItemSizeGuarded(UINT64 base, UINT64 mgr, UINT64 pool)
        {
            __try
            {
                auto fromId = reinterpret_cast<UINT64 (*)(UINT64, UINT32)>(base + kFromId);
                const UINT64 items = *reinterpret_cast<const UINT64*>(pool);
                const UINT32 cap = *reinterpret_cast<const UINT32*>(pool + kPoolCapacity);
                if (!Plausible(items) || cap == 0 || cap > 100000)
                    return 0;
                for (UINT32 size = 336; size <= 1024; size += 8)
                {
                    int hits = 0;
                    for (UINT32 i = 0; i < cap && i < 512 && hits < 2; ++i)
                    {
                        const UINT64 b = items + static_cast<UINT64>(i) * size;
                        const UINT32 id = *reinterpret_cast<const UINT32*>(b + kId);
                        if (id && fromId(mgr, id) == b)
                            ++hits;
                    }
                    if (hits >= 2)
                        return size;
                }
                return 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
        }

        // One pass: every live, applied point blip is removed. Returns how many, or -1 on a fault.
        int RemoveGuarded(UINT64 base, UINT64 mgr, UINT64 pool, int* entityBlips, int* scriptBlips)
        {
            __try
            {
                auto fromId = reinterpret_cast<UINT64 (*)(UINT64, UINT32)>(base + kFromId);
                auto remove = reinterpret_cast<void (*)(UINT64, UINT64)>(base + kRemove);
                const UINT64 items = *reinterpret_cast<const UINT64*>(pool);
                const UINT32 cap = *reinterpret_cast<const UINT32*>(pool + kPoolCapacity);
                const UINT64 pointVt = base + kPointVtable;
                int n = 0;
                for (UINT32 i = 0; i < cap && i < 100000; ++i)
                {
                    const UINT64 b = items + static_cast<UINT64>(i) * g_itemSize;
                    const UINT32 id = *reinterpret_cast<const UINT32*>(b + kId);
                    if (!id || *reinterpret_cast<const UINT8*>(b + kRemoving) || *reinterpret_cast<const UINT8*>(b + kApplied) != 1)
                        continue;
                    if (fromId(mgr, id) != b)
                        continue;
                    // A blip made through the blip natives (held by a script reference): the game's own scripts
                    // cannot make any online (blocked), so it is a mod's or a resource's (players on the map): kept.
                    if (*reinterpret_cast<const UINT8*>(b + kRefs))
                    {
                        ++*scriptBlips;
                        continue;
                    }
                    const UINT64 prov = *reinterpret_cast<const UINT64*>(b + kProvider);
                    if (!Plausible(prov) || *reinterpret_cast<const UINT64*>(prov) != pointVt)
                    {
                        ++*entityBlips;
                        continue;
                    }
                    remove(mgr, b);
                    ++n;
                }
                return n;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
        }

        // On the script fiber, every 2 s once the map is up.
        void Sweep(ULONGLONG now)
        {
            static ULONGLONG next = 0, nextLog = 0;
            static int total = 0;
            if (g_ok == 0 || now < next)
                return;
            next = now + 2000;
            const UINT64 base = shviGameBase();
            if (g_ok < 0)
            {
                const GameSite sites[] = { { kMgrRead, kMgrReadBytes, sizeof(kMgrReadBytes) }, { kPoolRead, kPoolReadBytes, sizeof(kPoolReadBytes) },
                                           { kFromId, kFromIdBytes, sizeof(kFromIdBytes) }, { kRemove, kRemoveBytes, sizeof(kRemoveBytes) } };
                g_ok = 1;
                for (const GameSite& s : sites)
                    if (!SiteOk(s))
                    {
                        g_ok = 0;
                        Log("VI-MP: map icons: the game's blip code at %08X is not the one known: the pool is not read", s.rva);
                        return;
                    }
            }
            UINT64 mgr = 0, pool = 0;
            if (!ReadU64Guarded(base + kMgr, mgr) || !ReadU64Guarded(base + kPool, pool) || !Plausible(mgr) || !Plausible(pool))
            {
                static int waits = 0;
                if (++waits == 15)   // 30 s: say what is there
                    Log("VI-MP: map icons: the blip manager / pool are not there yet (%016llX / %016llX)", mgr, pool);
                return;   // the map is not up yet
            }
            if (!g_itemSize)
            {
                g_itemSize = FindItemSizeGuarded(base, mgr, pool);
                if (!g_itemSize)
                {
                    if (!g_logged)
                    {
                        g_logged = true;
                        UINT64 head[4] = {};
                        for (int i = 0; i < 4; ++i)
                            ReadU64Guarded(pool + i * 8, head[i]);
                        Log("VI-MP: map icons: the blip pool's layout is not the one expected (head %016llX %016llX %016llX %016llX): not read",
                            head[0], head[1], head[2], head[3]);
                    }
                    return;
                }
                Log("VI-MP: map icons: blip pool read (blip size %u)", g_itemSize);
            }
            int entity = 0, scripted = 0;
            const int n = RemoveGuarded(base, mgr, pool, &entity, &scripted);
            if (n < 0)
            {
                g_ok = 0;
                Log("VI-MP: map icons: reading the blip pool faulted: off until restart");
                return;
            }
            total += n;
            if ((n > 0 && now >= nextLog) || !g_logged)
            {
                g_logged = true;
                nextLog = now + 30000;
                Log("VI-MP: map icons: %d of the game's own removed from the map (%d in all), %d that follow a person or vehicle and %d made by mods or resources left",
                    n, total, entity, scripted);
            }
        }
    }

    void SweepBlips(ULONGLONG now)
    {
        if (g_set.hideBlips)
        {
            BlipTypesOff(now);
            poolblips::Sweep(now);
        }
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
        {
            // Both hashes the game's data has for INPUT_PHONE (the hash databases list 4CF871D0 and 25418315).
            invokeVoid(N(DISABLE_CONTROL_ACTION), 0, static_cast<UINT64>(0x4CF871D0u), true);
            invokeVoid(N(DISABLE_CONTROL_ACTION), 0, static_cast<UINT64>(0x25418315u), true);
            // Held, the phone's button opens the phone's camera straight away (08:07 screenshot: viewfinder,
            // "Waink it"); its camera and focus inputs are off too, so the hold does nothing.
            static const UINT32 kPhoneCamera[] = {
                0xDCB85A6Eu, 0xE72B43F4u,   // INPUT_FOCUS_CAM_HOLD, INPUT_FOCUS_CAM
                0x5396C289u, 0x5AC1805Eu,   // INPUT_CELLPHONE_CAMERA_FOCUS_LOCK (both hashes the databases list)
                0x593DB489u, 0xC84DA584u,   // INPUT_CELLPHONE_CAMERA_DOF
                0x6A440BFEu, 0x9332E1FEu,   // INPUT_CELLPHONE_CAMERA_SELFIE
                0xAB65BA6Au, 0xD7E274E7u,   // INPUT_CELLPHONE_CAMERA_EXPRESSION
                0xE18CC57Au, 0xFC007C15u,   // INPUT_CELLPHONE_CAMERA_GRID
                0x8F87BFD6u,                // INPUT_CELLPHONE_ZOOM
            };
            for (const UINT32 h : kPhoneCamera)
                invokeVoid(N(DISABLE_CONTROL_ACTION), 0, static_cast<UINT64>(h), true);
        }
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
        // The story off: once the world is ready (and 10 s more, for what the game starts at the arrival), the
        // game's scripts can no longer start new scripts. Missions, activities, shops and story events are
        // started that way (08:40 trace: a mission, bankfleecavcia, and its hub, acthub, by
        // START_NEW_SCRIPT_WITH_NAME_HASH): their characters talked, hidden, and took the player's weapons.
        // Mods and resources still can. The script listing below sees only one script on this game.
        static ULONGLONG cleanSince = 0;
        static bool startsBlocked = false;
        if (!w.story && g_set.blockScriptStarts && !startsBlocked && g_worldClean)
        {
            if (!cleanSince)
                cleanSince = now;
            else if (now - cleanSince > 10000)
            {
                startsBlocked = true;
                const bool ok = shviBlockNative(0x5ACCC56D14E3983Cull, 1);   // START_NEW_SCRIPT_WITH_NAME_HASH
                Log("VI-MP: missions and the game's other new scripts: %s", ok ? "can no longer start (block_script_starts=0 allows them)" : "could not be blocked");
            }
        }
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
            if (!g_set.hideMoney && N(SET_PED_MONEY) && N(PLAYER_PED_ID))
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
    // --- Clothes: each player's outfit on the others' copies ------------------------------------------------
    // The game dresses a ped from items (each piece of clothing, hair... a hash and a variant) gathered in an
    // outfit. Our player's: captured into a game outfit, its items read, sent when they change (and every
    // 15 s). A copy's: a game outfit built from those items, streamed in, then put on the copy. Natives and
    // the outfit pool's layout as VIper found them for game build 1.0.2.1 (viper-community/viper, GPL-3.0,
    // crates/viper/src/appearance.rs and viper-rt engine.rs); the game code used is checked byte for byte
    // first, else clothes stay off (logged).
    constexpr UINT64 kOutfitCreate = 0xF3C87E2F9F2FF6B1ull;      // () -> u32 outfit (low 16 bits 0xFFFF: none free)
    constexpr UINT64 kOutfitCapturePed = 0xB50C7619AE6B8700ull;  // (Ped, u32 outfit) -> bool
    constexpr UINT64 kOutfitRelease = 0x8D7FC24751107432ull;     // (u32 outfit)
    constexpr UINT64 kOutfitAddItem = 0x702229C7017811F7ull;     // (u32 outfit, u64 hash | variant << 32) -> bool
    constexpr UINT64 kOutfitRequestId = 0xAFA09F8BEEEE7FB7ull;   // (u32 outfit) -> 12-byte request id, two slots
    constexpr UINT64 kOutfitIsLoaded = 0xFCB8DFE9665755DBull;    // (request id, two slots) -> bool
    constexpr UINT64 kPedApplyOutfit = 0x33E80177B03DA5B6ull;    // (Ped, request id, two slots, bool) -> bool

    // Lock_Enter: its prologue only. The rest reads the thread block through gs:[58h], which VI-SP's layer
    // rewrites as it loads the game (08:15 log: the first 8 bytes the same, the rest not), so it never matches.
    const UINT8 kLockEnterBytes[] = { 0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x28 };
    const UINT8 kLockLeaveBytes[] = { 0x48, 0x8b, 0x01, 0xff, 0x49, 0x10, 0x75, 0x2a, 0x49, 0xb8, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0x44, 0x8d, 0x48, 0xff, 0x48, 0x89 };
    const UINT8 kOutfitLookupBytes[] = { 0x0f, 0xb7, 0xc1, 0x3b, 0x05, 0x3b, 0x10, 0x13, 0x05, 0x73, 0x21, 0xc1, 0xe0, 0x07, 0x48, 0x8d, 0x15, 0x2b, 0x10, 0x13, 0x05, 0xc1, 0xe9, 0x10 };
    const UINT8 kOutfitLockReadBytes[] = { 0x48, 0x8d, 0x0d, 0xea, 0x35, 0x12, 0x05, 0xe8, 0x6d, 0x26, 0x89, 0xfd };
    const UINT8 kOutfitRequestBytes[] = { 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0x98, 0x00, 0x00, 0x00, 0x89, 0xce, 0x48, 0x8d, 0x0d, 0xd3, 0xc6, 0x0f, 0x05, 0x4d, 0x89, 0xce };
    constexpr UINT32 kLockEnter = 0x00004B40, kLockLeave = 0x04D9DAB0, kOutfitLookup = 0x02772490, kOutfitLockRead = 0x027724C7,
                     kOutfitRequest = 0x027993D0, kOutfitLock = 0x07895AB8;

    // --- The game's HUD off, the minimap kept ---------------------------------------------------------------
    // The game draws its UI as named movie components in a draw list ("hud", "minimap", ...). Online, the
    // ones named in hide_hud_parts (default "hud") are taken off the list the way the game hides one; the game
    // may put one back when it shows that part again, so it is looked at every 500 ms. Addresses from VIper's
    // layout (viper-community/viper, GPL-3.0), each checked byte for byte.
    namespace hud
    {
        const UINT8 kUnregisterBytes[] = { 0x56, 0x57, 0x48, 0x83, 0xec, 0x28, 0x48, 0x89, 0xce, 0x48, 0x8d, 0x0d, 0x98, 0x9d, 0x4c, 0x06, 0xe8, 0x4b, 0x72, 0xfd, 0xfe, 0x8b, 0x3d, 0xb1 };
        constexpr UINT32 kUnregister = 0x0102D8E0, kDrawListLock = 0x074F7688, kDrawList = 0x074F76A8, kComponentVtable = 0x061B4FA0;
        constexpr size_t kName = 184;

        int g_ok = -1;
        bool g_minimapHidden = false;   // SetMinimapVisible(false) from a resource (VI-MPServer / a config)

        // The draw list under its lock: the components whose name is in `names`; every name seen goes to `seen`.
        int CollectGuarded(UINT64 base, const std::vector<std::string>& names, UINT64* out, int maxOut, std::string& seen)
        {
            auto enter = reinterpret_cast<void (*)(UINT64)>(base + kLockEnter);
            auto leave = reinterpret_cast<void (*)(UINT64)>(base + kLockLeave);
            const UINT64 lock = base + kDrawListLock;
            int k = 0;
            bool entered = false;
            __try
            {
                enter(lock);
                entered = true;
                const UINT64 list = base + kDrawList;
                UINT32 count = *reinterpret_cast<const UINT32*>(list + 4);
                if (count > 256)
                    count = 256;
                const UINT64 items = *reinterpret_cast<const UINT64*>(list + 8);
                for (UINT32 i = 0; items && i < count && k < maxOut; ++i)
                {
                    const UINT64 c = *reinterpret_cast<const UINT64*>(items + 8ull * i);
                    if (!c || *reinterpret_cast<const UINT64*>(c) != base + kComponentVtable)
                        continue;
                    const char* name = *reinterpret_cast<const char* const*>(c + kName);
                    if (!name || !name[0])
                        continue;
                    char buf[48] = {};
                    for (int j = 0; j < 47 && name[j]; ++j)
                        buf[j] = name[j];
                    if (seen.size() < 400)
                    {
                        seen += buf;
                        seen += ' ';
                    }
                    for (const std::string& n : names)
                        if (_stricmp(n.c_str(), buf) == 0)
                            out[k++] = c;
                }
                leave(lock);
                entered = false;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (entered)
                    leave(lock);
                return -1;
            }
            return k;
        }

        bool UnregisterGuarded(UINT64 base, UINT64 c)
        {
            __try { reinterpret_cast<void (*)(UINT64)>(base + kUnregister)(c); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        // On the script fiber, online and in the world.
        void Tick(ULONGLONG now)
        {
            static ULONGLONG next = 0;
            static std::string lastSeen;
            static int hiddenTotal = 0;
            std::vector<std::string> parts = g_set.hideHudParts;
            if (g_minimapHidden)
                parts.push_back("minimap");
            if (g_ok == 0 || parts.empty() || now < next)
                return;
            next = now + 500;
            const UINT64 base = shviGameBase();
            if (g_ok < 0)
            {
                const GameSite sites[] = { { kUnregister, kUnregisterBytes, sizeof(kUnregisterBytes) }, { kLockEnter, kLockEnterBytes, sizeof(kLockEnterBytes) },
                                           { kLockLeave, kLockLeaveBytes, sizeof(kLockLeaveBytes) } };
                g_ok = 1;
                for (const GameSite& s : sites)
                    if (!base || !SiteOk(s))
                    {
                        g_ok = 0;
                        Log("VI-MP: HUD: the game's UI code at %08X is not the one known: the HUD is left on", s.rva);
                        return;
                    }
            }
            UINT64 found[16];
            std::string seen;
            const int n = CollectGuarded(base, parts, found, 16, seen);
            if (n < 0)
            {
                g_ok = 0;
                Log("VI-MP: HUD: reading the game's draw list faulted: the HUD is left on");
                return;
            }
            if (seen != lastSeen)
            {
                lastSeen = seen;
                Log("VI-MP: HUD: the game's UI parts on screen: %s", seen.empty() ? "(none)" : seen.c_str());
            }
            for (int i = 0; i < n; ++i)
                if (UnregisterGuarded(base, found[i]))
                    ++hiddenTotal;
            if (n > 0 && hiddenTotal == n)
                Log("VI-MP: HUD: hidden (%d part(s)); the minimap %s", n, g_minimapHidden ? "too" : "stays");
        }
    }

    // The minimap on or off (a resource: VI-MPServer's config). Off: taken off the draw list like the HUD, every
    // 500 ms. On again: no longer taken off; the game puts it back when it draws it next (not tested yet).
    void SetMinimapVisible(bool on)
    {
        if (hud::g_minimapHidden == !on)
            return;
        hud::g_minimapHidden = !on;
        Log("VI-MP: minimap %s (resource)", on ? "shown" : "hidden");
    }
    bool MinimapVisible() { return !hud::g_minimapHidden; }

    // Map icons made for resources (VI-MPBlips): BLIP_ADD_FOR_COORDS (type hash, position), then its sprite (a
    // BLIP_* hash, e.g. BLIP_ACTIVITY_RACING_CLASS_STREET EBF152EB as the game's scripts use) and its scale. The
    // type hash this game wants is not known for sure: a few blip_style_* names are tried until one gives a blip
    // (logged once). Kept by the icon clean-up (a mod's blip has script refs). Script fiber. 0: failed.
    constexpr UINT64 kBlipAddForCoords = 0x09692FFDAAB262ACull, kSetBlipSprite = 0xF812ADA38B08B2CDull,
                     kSetBlipScale = 0x84D05DA82C78BBE9ull, kRemoveBlip = 0xB8555AB50D3C3625ull;
    UINT32 JoaatLower(const char* s)
    {
        UINT32 h = 0;
        for (; *s; ++s)
        {
            h += static_cast<UINT8>(tolower(static_cast<unsigned char>(*s)));
            h += h << 10;
            h ^= h >> 6;
        }
        h += h << 3;
        h ^= h >> 11;
        h += h << 15;
        return h;
    }
    int g_blipStyle = -1;   // which of kBlipStyles worked (-1 not yet, -2 none did)
    const char* const kBlipStyles[] = { "blip_style_objective", "blip_style_friendly", "blip_style_pickup_object", "blip_style_waypoint" };
    UINT64 MakeBlipGuarded(UINT32 style, const Vector3& at)
    {
        __try { return invoke<UINT64>(kBlipAddForCoords, static_cast<DWORD>(style), at); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    UINT64 MakeBlip(float x, float y, float z, UINT32 sprite, int colour, float scale, const char* name)
    {
        (void)colour;   // no colour native known yet for this game
        (void)name;     // no name native known yet
        if (g_blipStyle == -2)
            return 0;
        const Vector3 at{ x, y, z, 0 };
        UINT64 blip = 0;
        const int n = static_cast<int>(sizeof(kBlipStyles) / sizeof(kBlipStyles[0]));
        for (int i = g_blipStyle >= 0 ? g_blipStyle : 0; i < n && !(blip & 0xFFFFFFFFull); ++i)
        {
            blip = MakeBlipGuarded(JoaatLower(kBlipStyles[i]), at);
            if ((blip & 0xFFFFFFFFull) && g_blipStyle < 0)
            {
                g_blipStyle = i;
                Log("VI-MP: map icons for resources: made with type %s (handle %llX)", kBlipStyles[i], blip);
            }
            if (g_blipStyle >= 0)
                break;
        }
        if (!(blip & 0xFFFFFFFFull))
        {
            if (g_blipStyle < 0)
            {
                g_blipStyle = -2;
                Log("VI-MP: map icons for resources: the game made none (no blip type worked): VI-MPBlips is off");
            }
            return 0;
        }
        if (sprite)
            invokeVoid(kSetBlipSprite, blip, static_cast<DWORD>(sprite), true);
        if (scale > 0.0f && isfinite(scale))
            invoke<bool>(kSetBlipScale, blip, scale);
        return blip;
    }
    void DeleteBlip(UINT64 blip)
    {
        if (!blip)
            return;
        alignas(16) UINT64 handle[2] = { blip, 0 };   // taken by address, as DELETE_ENTITY's
        __try { invokeVoid(kRemoveBlip, reinterpret_cast<UINT64>(handle)); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    constexpr size_t kOutfitItemCount = 76, kOutfitItems = 80;   // in an outfit pool entry: u32 count, then a pointer to [hash, variant] pairs
    constexpr int kOutfitOwnerScript = 6;

    int g_outfitsOk = -1;   // -1 not checked yet, 0 off, 1 on
    bool OutfitsOk()
    {
        if (g_outfitsOk >= 0)
            return g_outfitsOk == 1;
        if (!shviGameBase())
            return false;
        const GameSite sites[] = { { kLockEnter, kLockEnterBytes, sizeof(kLockEnterBytes) }, { kLockLeave, kLockLeaveBytes, sizeof(kLockLeaveBytes) },
                                   { kOutfitLookup, kOutfitLookupBytes, sizeof(kOutfitLookupBytes) }, { kOutfitLockRead, kOutfitLockReadBytes, sizeof(kOutfitLockReadBytes) },
                                   { kOutfitRequest, kOutfitRequestBytes, sizeof(kOutfitRequestBytes) } };
        bool ok = true;
        for (const GameSite& site : sites)
            if (!SiteOk(site))
            {
                ok = false;
                UINT8 got[8] = {};
                ReadBytesGuarded(shviGameBase() + site.rva, got, sizeof(got));
                Log("VI-MP: clothes: the game's code at %08X is %02X %02X %02X %02X %02X %02X %02X %02X, expected %02X %02X %02X %02X",
                    site.rva, got[0], got[1], got[2], got[3], got[4], got[5], got[6], got[7], site.bytes[0], site.bytes[1], site.bytes[2], site.bytes[3]);
            }
        for (const UINT64 h : { kOutfitCreate, kOutfitCapturePed, kOutfitRelease, kOutfitAddItem, kOutfitRequestId, kOutfitIsLoaded, kPedApplyOutfit })
            if (!shviNativeExists(h))
            {
                ok = false;
                Log("VI-MP: clothes: native %016llX not in this game", h);
            }
        g_outfitsOk = ok ? 1 : 0;
        Log("VI-MP: clothes: %s", ok ? "on (each player's outfit is shown on their copy)" : "off (this game build's outfit code is not the one known)");
        return ok;
    }

    // The items of a game outfit, read under the outfit pool's lock as the game reads them.
    bool OutfitItemsGuarded(DWORD h, UINT32* out, int& n)
    {
        const UINT64 base = shviGameBase();
        auto enter = reinterpret_cast<void (*)(UINT64)>(base + kLockEnter);
        auto leave = reinterpret_cast<void (*)(UINT64)>(base + kLockLeave);
        auto lookup = reinterpret_cast<UINT64 (*)(UINT32)>(base + kOutfitLookup);
        const UINT64 lock = base + kOutfitLock;
        n = 0;
        bool locked = false;
        __try
        {
            enter(lock);
            locked = true;
            const UINT64 e = lookup(h);
            if (e)
            {
                UINT32 count = *reinterpret_cast<const UINT32*>(e + kOutfitItemCount);
                const UINT32* items = *reinterpret_cast<UINT32* const*>(e + kOutfitItems);
                if (count > 96)
                    count = 96;
                if (items)
                    for (UINT32 i = 0; i < count; ++i)
                    {
                        out[2 * i] = items[2 * i];
                        out[2 * i + 1] = items[2 * i + 1];
                        ++n;
                    }
            }
            leave(lock);
            return e != 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            if (locked)
                __try { leave(lock); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            return false;
        }
    }

    // Starts streaming a game outfit's items in (the game's own apply path, with empty completion functors).
    bool OutfitRequestGuarded(DWORD h)
    {
        const UINT64 base = shviGameBase();
        auto request = reinterpret_cast<bool (*)(UINT32, int, const UINT64*, const UINT64*)>(base + kOutfitRequest);
        const UINT64 done[4]{}, failed[4]{};
        __try { return request(h, kOutfitOwnerScript, done, failed); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    // What a ped wears, as "hash:variant,..." (hex), sorted; empty if it could not be read.
    std::string CaptureOutfit(const Entity& ped)
    {
        const DWORD h = invoke<DWORD>(kOutfitCreate);
        if ((h & 0xFFFF) == 0xFFFF)
            return {};
        std::string list;
        if (invoke<bool>(kOutfitCapturePed, ped, h))
        {
            static UINT32 items[2 * 96];
            int n = 0;
            if (OutfitItemsGuarded(h, items, n) && n > 0)
            {
                std::vector<std::pair<UINT32, UINT32>> v;
                for (int i = 0; i < n; ++i)
                    v.push_back({ items[2 * i], items[2 * i + 1] });
                std::sort(v.begin(), v.end());
                char one[24];
                for (const auto& [hash, variant] : v)
                {
                    sprintf_s(one, "%s%x:%x", list.empty() ? "" : ",", hash, variant);
                    list += one;
                }
            }
        }
        invokeVoid(kOutfitRelease, h);
        return list;
    }

    // Our player's clothes: read every 3 s, sent when they change and every 15 s (a player who joins later).
    void SendOwnOutfit(const Entity& ped, ULONGLONG now)
    {
        static ULONGLONG next = 0, lastSent = 0;
        static std::string sent;
        static bool logged = false;
        if (now < next || !ped.valid() || !OutfitsOk())
            return;
        next = now + 3000;
        const std::string list = CaptureOutfit(ped);
        if (list.empty())
            return;
        if (list == sent && now - lastSent < 15000)
            return;
        if (!logged || list != sent)
        {
            logged = true;
            Log("VI-MP: clothes: this player's outfit sent (%d items)", static_cast<int>(std::count(list.begin(), list.end(), ',') + 1));
        }
        sent = list;
        lastSent = now;
        std::lock_guard<std::mutex> l(g_lock);
        g_adminOut.push_back("OUTFIT\t" + list);
    }

    void ReleaseOutfit(Remote& r)
    {
        if (r.outfitH != 0xFFFFFFFF)
            invokeVoid(kOutfitRelease, r.outfitH);
        r.outfitH = 0xFFFFFFFF;
    }

    // A copy dressed in its player's clothes: built, streamed in (10 s at most), put on; three tries a list.
    void DressCopy(int id, Remote& r, ULONGLONG now)
    {
        if (!r.ped.valid() || !OutfitsOk())
            return;
        if (r.outfitPed.type != r.ped.type || r.outfitPed.id != r.ped.id)
        {
            ReleaseOutfit(r);   // a new ped: dressed again
            r.outfitPed = r.ped;
            r.outfitHave.clear();
            r.outfitTries = 0;
        }
        std::string want;
        {
            std::lock_guard<std::mutex> l(g_lock);
            const auto it = g_outfitIn.find(id);
            if (it != g_outfitIn.end())
                want = it->second;
        }
        if (want.empty() || want == r.outfitHave)
            return;
        if (r.outfitH != 0xFFFFFFFF)
        {
            if (r.outfitTrying != want)
            {
                ReleaseOutfit(r);   // changed again meanwhile: started over
                return;
            }
            if (invoke<bool>(kOutfitIsLoaded, r.outfitReq[0], r.outfitReq[1]))
            {
                const bool put = invoke<bool>(kPedApplyOutfit, r.ped, r.outfitReq[0], r.outfitReq[1], false);
                ReleaseOutfit(r);
                r.outfitHave = want;
                Log("VI-MP: clothes: %s %s", r.name.c_str(), put ? "dressed in their outfit" : "could not be dressed");
            }
            else if (now - r.outfitStart > 10000)
            {
                ReleaseOutfit(r);
                r.outfitNext = now + 5000;
                Log("VI-MP: clothes: %s's outfit did not stream in within 10 s", r.name.c_str());
            }
            return;
        }
        if (r.outfitTrying != want)
            r.outfitTries = 0, r.outfitTrying = want;
        if (now < r.outfitNext || r.outfitTries >= 3)
            return;
        ++r.outfitTries;
        const DWORD h = invoke<DWORD>(kOutfitCreate);
        if ((h & 0xFFFF) == 0xFFFF)
        {
            r.outfitNext = now + 5000;
            return;
        }
        int added = 0, refused = 0;
        for (size_t at = 0; at < want.size();)
        {
            size_t end = want.find(',', at);
            if (end == std::string::npos)
                end = want.size();
            const std::string one = want.substr(at, end - at);
            at = end + 1;
            const size_t colon = one.find(':');
            if (colon == std::string::npos)
                continue;
            const UINT64 hash = strtoul(one.substr(0, colon).c_str(), nullptr, 16), variant = strtoul(one.substr(colon + 1).c_str(), nullptr, 16);
            if (invoke<bool>(kOutfitAddItem, h, hash | (variant << 32)))
                ++added;
            else
                ++refused;   // an item only its owner's character has (VIper/ReVIved-MP: the game refuses those)
        }
        if (added == 0 || !OutfitRequestGuarded(h))
        {
            invokeVoid(kOutfitRelease, h);
            r.outfitNext = now + 5000;
            Log("VI-MP: clothes: %s's outfit could not be built (%d items taken, %d refused)", r.name.c_str(), added, refused);
            return;
        }
        const Entity id2 = invoke<Entity>(kOutfitRequestId, h);   // 12 bytes in two slots
        r.outfitReq[0] = id2.type;
        r.outfitReq[1] = id2.id & 0xFFFFFFFFull;
        r.outfitH = h;
        r.outfitStart = now;
        if (refused)
            Log("VI-MP: clothes: %s's outfit: %d items taken, %d refused by the game", r.name.c_str(), added, refused);
    }

    void DressCopies(ULONGLONG now)
    {
        for (auto& [id, r] : g_draw)
            DressCopy(id, r, now);
    }

    // --- Cars: each player's car look (paint, variant, fitted parts) on the others' copies ------------------
    // GTA VI keeps no paint index: a car's look is its preset (variant, paint and parts in one hash) and the
    // customisation items fitted on its appearance component. Read as ReVIved-MP reads them (ReVIvedMP/ReVIved-MP,
    // GPL-3.0, client/src/game/dedicated.rs, veh_preset / veh_items) with VIper's entity lookup; put on a copy
    // with the game's own "apply preset" and add/remove item natives (the add one checked by ReVIved-MP's read-back).
    constexpr UINT64 kApplyVehiclePreset = 0x6641A3E95C5A9BCFull;   // (Vehicle, u32 preset)
    constexpr UINT64 kVehicleAddItem = 0xF8D9720AB9633C40ull;       // (Vehicle, u32 item)
    constexpr UINT64 kVehicleRemoveItem = 0xBAF45734DD937C4Eull;    // (Vehicle, u32 item)
    const UINT8 kHandleToEntityBytes[] = { 0x56, 0x48, 0x83, 0xec, 0x20, 0xe8, 0x56, 0x71, 0x0e, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x1e, 0x48, 0x89, 0xc6, 0x48, 0x8b, 0x00, 0xba, 0x14, 0x96 };
    const UINT8 kAppearanceCompBytes[] = { 0x89, 0xc8, 0x25, 0x00, 0x00, 0x3e, 0x00, 0x3d, 0x00, 0x00, 0x04, 0x00, 0x75, 0x3a, 0x81, 0xe1, 0xff, 0xff, 0x01, 0x00, 0x0f, 0xaf, 0x0d, 0x79 };
    constexpr UINT32 kHandleToEntity = 0x00350170, kAppearanceComp = 0x04E68150;
    constexpr size_t kEntityId = 0x9C, kLookPreset = 0x2E4, kLookCount = 0x304, kLookList = 0x308, kLookItemHash = 0x20;

    int g_looksOk = -1;
    bool LooksOk()
    {
        if (g_looksOk >= 0)
            return g_looksOk == 1;
        if (!shviGameBase())
            return false;
        const GameSite a{ kHandleToEntity, kHandleToEntityBytes, sizeof(kHandleToEntityBytes) }, b{ kAppearanceComp, kAppearanceCompBytes, sizeof(kAppearanceCompBytes) };
        const bool ok = SiteOk(a) && SiteOk(b) && shviNativeExists(kApplyVehiclePreset) && shviNativeExists(kVehicleAddItem) && shviNativeExists(kVehicleRemoveItem);
        g_looksOk = ok ? 1 : 0;
        Log("VI-MP: car looks: %s", ok ? "on (paint and parts shown on the others' copies)" : "off (this game build's vehicle code is not the one known)");
        return ok;
    }

    // A vehicle's preset and fitted items (sorted); false if it has no look component or faulted.
    bool ReadLookGuarded(const Entity& car, UINT32& preset, UINT32* items, int& n)
    {
        const UINT64 base = shviGameBase();
        auto toEntity = reinterpret_cast<UINT64 (*)(const Entity*)>(base + kHandleToEntity);
        auto comp = reinterpret_cast<UINT64 (*)(UINT32)>(base + kAppearanceComp);
        n = 0;
        preset = 0;
        __try
        {
            const UINT64 e = toEntity(&car);
            if (!e)
                return false;
            const UINT64 c = comp(*reinterpret_cast<const UINT32*>(e + kEntityId));
            if (!c)
                return false;
            preset = *reinterpret_cast<const UINT32*>(c + kLookPreset);
            UINT32 count = *reinterpret_cast<const UINT32*>(c + kLookCount);
            const UINT64* list = *reinterpret_cast<UINT64* const*>(c + kLookList);
            if (count > 200)
                count = 200;
            if (list)
                for (UINT32 i = 0; i < count; ++i)
                    if (list[i])
                        items[n++] = *reinterpret_cast<const UINT32*>(list[i] + kLookItemHash);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    std::string LookItems(const UINT32* items, int n)
    {
        std::vector<UINT32> v(items, items + n);
        std::sort(v.begin(), v.end());
        std::string list;
        char one[16];
        for (const UINT32 h : v)
        {
            sprintf_s(one, "%s%x", list.empty() ? "" : ",", h);
            list += one;
        }
        return list;
    }

    // The car this player drives: its look read every 2 s, sent when it changes (and every 15 s).
    void SendOwnLook(ULONGLONG now)
    {
        static ULONGLONG next = 0, lastSent = 0;
        static std::string sent;
        if (now < next || !g_myCar.valid() || !LooksOk())
            return;
        next = now + 2000;
        static UINT32 items[200];
        UINT32 preset = 0;
        int n = 0;
        if (!ReadLookGuarded(g_myCar, preset, items, n))
            return;
        char head[16];
        sprintf_s(head, "%x", preset);
        const std::string line = std::string(head) + "\t" + LookItems(items, n);
        if (line == sent && now - lastSent < 15000)
            return;
        if (line != sent)
            Log("VI-MP: car looks: this player's car sent (preset %x, %d items)", preset, n);
        sent = line;
        lastSent = now;
        std::lock_guard<std::mutex> l(g_lock);
        g_adminOut.push_back("LOOK\t" + line);
    }

    // A copy's car given its player's look: the preset first, then the items it lacks or has too many;
    // four tries at most, 2 s apart (parts can depend on one another), once the car has stood 1.5 s.
    void LookCar(int id, Remote& r, ULONGLONG now)
    {
        if (!r.car.valid() || !LooksOk())
            return;
        if (r.lookCar.type != r.car.type || r.lookCar.id != r.car.id)
        {
            r.lookCar = r.car;
            r.lookDone.clear();
            r.lookTries = 0;
            r.lookNext = now + 1500;
        }
        std::pair<UINT32, std::string> want;
        {
            std::lock_guard<std::mutex> l(g_lock);
            const auto it = g_lookIn.find(id);
            if (it == g_lookIn.end())
                return;
            want = it->second;
        }
        char head[16];
        sprintf_s(head, "%x", want.first);
        const std::string key = std::string(head) + "\t" + want.second;
        if (key == r.lookDone || now < r.lookNext)
            return;
        if (r.lookTries >= 4)
        {
            r.lookDone = key;   // given up on this look (a preset not for this model: the game keeps its default)
            Log("VI-MP: car looks: %s's car could not take its look in 4 tries", r.name.c_str());
            return;
        }
        static UINT32 items[200];
        UINT32 preset = 0;
        int n = 0;
        if (!ReadLookGuarded(r.car, preset, items, n))
            return;
        const std::string have = LookItems(items, n);
        if (preset == want.first && have == want.second)
        {
            r.lookDone = key;
            Log("VI-MP: car looks: %s's car has its look", r.name.c_str());
            return;
        }
        ++r.lookTries;
        r.lookNext = now + 2000;
        if (want.first && preset != want.first)
        {
            invokeVoid(kApplyVehiclePreset, r.car, static_cast<DWORD>(want.first));
            return;   // read again next time: the preset brings its own parts
        }
        std::vector<UINT32> haveV(items, items + n), wantV;
        for (size_t at = 0; at < want.second.size();)
        {
            size_t end = want.second.find(',', at);
            if (end == std::string::npos)
                end = want.second.size();
            if (end > at)
                wantV.push_back(static_cast<UINT32>(strtoul(want.second.substr(at, end - at).c_str(), nullptr, 16)));
            at = end + 1;
        }
        std::sort(haveV.begin(), haveV.end());
        int calls = 0;
        for (const UINT32 h : haveV)
            if (calls < 40 && !std::binary_search(wantV.begin(), wantV.end(), h))
                invokeVoid(kVehicleRemoveItem, r.car, static_cast<DWORD>(h)), ++calls;
        for (const UINT32 h : wantV)
            if (calls < 40 && !std::binary_search(haveV.begin(), haveV.end(), h))
                invokeVoid(kVehicleAddItem, r.car, static_cast<DWORD>(h)), ++calls;
    }

    // --- Cars: damage (doors open or off, burst tyres, broken windows, body and engine health) ---------------
    // The game's own part queries and setters, as ReVIved-MP found them for build 1.0.2.1 (ReVIvedMP/ReVIved-MP,
    // GPL-3.0, client/src/game/dedicated.rs, VehNatives). Body and engine health run 0..1 in this game. Dents
    // (the body's deformation) are not known yet. State: [doors open, doors off, tyres burst, windows gone,
    // body x 250, engine x 250], a bit per door / wheel / window.
    constexpr UINT64 kDoorOpen = 0xC3856EF8851E6EEBull, kDoorBroken = 0xFD52CBFD168644A9ull, kSetDoorOpen = 0x5B98DBEDAAF31C6Dull,
                     kSetDoorShut = 0xE02F15F695C3DB46ull, kSetDoorBroken = 0x5E39287F699930DFull, kTyreBurst = 0x0522993D57192214ull,
                     kSetTyreBurst = 0x7EBEF0D1E7E88C8Dull, kWindowIntact = 0xC1FA4ED3F186EF59ull, kRemoveWindow = 0xEA0D220E8BA0EA5Dull,
                     kBodyHealth = 0x81CC3E91BDEEC47Aull, kEngineHealth = 0xBC4DDF7E6F240053ull, kSetBodyHealth = 0x0D73985FAA33551Bull,
                     kSetEngineHealth = 0x74B9AB107423A466ull, kSetFixed = 0x562E51A9867EED7Dull;
    const UINT8 kCarPristine[6] = { 0, 0, 0, 0, 250, 250 };

    int g_dmgOk = -1;
    bool DamageOk()
    {
        if (g_dmgOk < 0)
        {
            bool ok = true;
            for (const UINT64 h : { kDoorOpen, kDoorBroken, kSetDoorOpen, kSetDoorShut, kSetDoorBroken, kTyreBurst, kSetTyreBurst, kWindowIntact,
                                    kRemoveWindow, kBodyHealth, kEngineHealth, kSetBodyHealth, kSetEngineHealth, kSetFixed })
                ok = ok && shviNativeExists(h);
            g_dmgOk = ok ? 1 : 0;
            Log("VI-MP: car damage: %s", ok ? "on (doors, tyres, windows, health)" : "off (natives not in this game build)");
        }
        return g_dmgOk == 1;
    }

    void ReadDamage(const Entity& car, UINT8 b[6])
    {
        memset(b, 0, 6);
        const auto hp = [&](UINT64 n) {
            const float v = invoke<float>(n, car);
            return isfinite(v) ? static_cast<UINT8>(fminf(fmaxf(v, 0.0f), 1.0f) * 250.0f + 0.5f) : static_cast<UINT8>(250);
        };
        b[4] = hp(kBodyHealth);
        b[5] = hp(kEngineHealth);
        for (int i = 0; i < 6; ++i)
        {
            const UINT8 bit = static_cast<UINT8>(1 << i);
            if (invoke<bool>(kDoorOpen, car, i))
                b[0] |= bit;
            if (invoke<bool>(kDoorBroken, car, i))
                b[1] |= bit;
            if (invoke<bool>(kTyreBurst, car, i, false))
                b[2] |= bit;
            if (!invoke<bool>(kWindowIntact, car, i))
                b[3] |= bit;
        }
    }

    std::string DamageText(const UINT8 b[6])
    {
        char t[16];
        sprintf_s(t, "%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4], b[5]);
        return t;
    }

    void SendOwnDamage(ULONGLONG now)
    {
        static ULONGLONG next = 0, lastSent = 0;
        static std::string sent;
        if (now < next || !g_myCar.valid() || !DamageOk())
            return;
        next = now + 500;
        UINT8 b[6];
        ReadDamage(g_myCar, b);
        const std::string t = DamageText(b);
        if (t == sent && now - lastSent < 10000)
            return;
        sent = t;
        lastSent = now;
        std::lock_guard<std::mutex> l(g_lock);
        g_adminOut.push_back("DMG\t" + t);
    }

    // A copy's car given its player's damage: only what differs; repaired there, repaired here.
    void DamageCar(int id, Remote& r, ULONGLONG now)
    {
        if (!r.car.valid() || now < r.dmgNext || !DamageOk())
            return;
        r.dmgNext = now + 500;
        std::string t;
        {
            std::lock_guard<std::mutex> l(g_lock);
            const auto it = g_dmgIn.find(id);
            if (it == g_dmgIn.end())
                return;
            t = it->second;
        }
        UINT8 want[6], have[6];
        for (int i = 0; i < 6; ++i)
            want[i] = static_cast<UINT8>(strtoul(t.substr(2 * i, 2).c_str(), nullptr, 16));
        ReadDamage(r.car, have);
        if (memcmp(want, have, 6) == 0)
            return;
        if (memcmp(want, kCarPristine, 6) == 0)
        {
            invokeVoid(kSetFixed, r.car);   // repaired on the other side
            return;
        }
        if (abs(want[4] - have[4]) >= 8)
            invokeVoid(kSetBodyHealth, r.car, want[4] / 250.0f);
        if (abs(want[5] - have[5]) >= 8)
            invokeVoid(kSetEngineHealth, r.car, want[5] / 250.0f);
        for (int i = 0; i < 6; ++i)
        {
            const UINT8 bit = static_cast<UINT8>(1 << i);
            if ((want[1] & bit) && !(have[1] & bit))
                invokeVoid(kSetDoorBroken, r.car, i, true);
            else if (((want[0] ^ have[0]) & bit) && !(want[1] & bit))
            {
                if (want[0] & bit)
                    invokeVoid(kSetDoorOpen, r.car, i, false, false);
                else
                    invokeVoid(kSetDoorShut, r.car, i, false);
            }
            if ((want[2] & bit) && !(have[2] & bit))
                invokeVoid(kSetTyreBurst, r.car, i, false, 1000.0f);
            if ((want[3] & bit) && !(have[3] & bit))
                invokeVoid(kRemoveWindow, r.car, i);
        }
    }

    void LookCars(ULONGLONG now)
    {
        SendOwnLook(now);
        SendOwnDamage(now);
        for (auto& [id, r] : g_draw)
            DamageCar(id, r, now);
        for (auto& [id, r] : g_draw)
            LookCar(id, r, now);
    }

    // --- Weapons -----------------------------------------------------------------------------------
    namespace admin { int GiveWeapon(const Entity& ped, UINT32 spec, int ammo); }
    constexpr UINT32 kUnarmed = 0xA2719263u;     // WEAPON_UNARMED (ReVIved-MP)
    constexpr UINT32 kPistol = 0x1B06D571u;      // WEAPON_PISTOL: the shots' sound when the weapon is not known

    // The weapon this ped holds (GET_CURRENT_PED_WEAPON, under a guard: its arguments are known from the
    // native table only); 0: none or not known.
    UINT32 HeldWeaponGuarded(UINT64 fn, const Entity& ped)
    {
        alignas(16) UINT32 out[4] = {};
        __try
        {
            if (!invoke<bool>(fn, ped, reinterpret_cast<UINT64>(out), 0, true))
                return 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return 0;
        }
        return out[0] == kUnarmed ? 0 : out[0];
    }
    UINT32 HeldWeapon(const Entity& ped, bool own = false)
    {
        UINT32 w = 0;
        if (N(HELD_WEAPON_SPEC))
        {
            // Nothing in hand (holstered): none, else the spec the game shows on its weapon HUD.
            const bool armed = !N(IS_PED_ARMED) || invoke<bool>(N(IS_PED_ARMED), ped, 7);
            w = armed ? static_cast<UINT32>(invoke<int>(N(HELD_WEAPON_SPEC), ped)) : 0;
        }
        else if (N(GET_CURRENT_PED_WEAPON))
            w = HeldWeaponGuarded(N(GET_CURRENT_PED_WEAPON), ped);
        static UINT32 logged = 1;
        if (own && w != logged)
        {
            logged = w;
            Log("VI-MP: weapon in hand: %08X", w);
        }
        if (own)
            g_myWeapon = w;
        return w;
    }

    // The copy holds what its player holds: given (the game's inventory request, as the admin menu does)
    // and drawn; checked again every 1.5 s, 5 tries per weapon.
    void ArmCopy(Remote& r, UINT32 want, ULONGLONG now)
    {
        if (want != r.weaponWant)
        {
            r.weaponWant = want;
            r.weaponTries = 0;
            r.weaponAt = 0;
        }
        if (want == r.weaponShown || r.weaponTries >= 5 || now < r.weaponAt || !N(SET_CURRENT_PED_WEAPON))
            return;
        r.weaponAt = now + 1500;
        ++r.weaponTries;
        if (!want)
        {
            invokeVoid(N(SET_CURRENT_PED_WEAPON), r.ped, static_cast<DWORD>(kUnarmed), true, 0, false, false, 0);
            r.weaponShown = 0;
            return;
        }
        if (r.weaponTries == 1)
        {
            const int req = admin::GiveWeapon(r.ped, want, 250);
            Log("VI-MP: %s's copy given weapon %08X -> %d", r.name.c_str(), want, req);
        }
        invokeVoid(N(SET_CURRENT_PED_WEAPON), r.ped, static_cast<DWORD>(want), true, 0, false, false, 0);
        if (HeldWeapon(r.ped) == want)
        {
            r.weaponShown = want;
            Log("VI-MP: %s's copy holds weapon %08X", r.name.c_str(), want);
        }
        else if (r.weaponTries >= 5)
            Log("VI-MP: %s's copy could not hold weapon %08X (shots still shown)", r.name.c_str(), want);
    }

    // Aim and shots on a copy: it faces where its player aims; each new shot is a real bullet from its hands
    // along that aim (sound, tracer, impacts) with no damage: the hits are the shooter's own game's call.
    void AimAndShoot(Remote& r, const Snapshot& s, ULONGLONG now)
    {
        const float yaw = s.aimYaw, pitch = s.aimPitch;   // radians (the sender converts)
        const bool aiming = (s.flags & kFlagAiming) != 0;
        UINT32 fired = 0;
        if (!r.shotsKnown)
            r.shotsKnown = true, r.shotsSeen = s.shots;
        else if (s.shots != r.shotsSeen)
        {
            fired = s.shots - r.shotsSeen;
            r.shotsSeen = s.shots;
            if (fired > 3)
                fired = 3;
        }
        if (aiming || fired)
        {
            r.aimHeading = s.aimYaw;
            r.aimUntil = now + (fired ? 1500 : 300);
        }
        if (now < r.aimUntil && N(SET_ENTITY_HEADING))
            invokeVoid(N(SET_ENTITY_HEADING), r.ped, r.aimHeading);
        if (!fired || !N(SHOOT_BULLET))
            return;
        const Vector3 at = invoke<Vector3>(N(GET_ENTITY_COORDS), r.ped, false);
        const float fx = -sinf(yaw), fy = cosf(yaw);
        const float dx = fx * cosf(pitch), dy = fy * cosf(pitch), dz = sinf(pitch);
        const Vector3 from{ at.x + fx * 0.5f + fy * 0.2f, at.y + fy * 0.5f - fx * 0.2f, at.z + 0.45f, 0 };
        const Vector3 to{ from.x + dx * 150.0f, from.y + dy * 150.0f, from.z + dz * 150.0f, 0 };
        const UINT32 weapon = s.weapon ? s.weapon : kPistol;
        for (UINT32 i = 0; i < fired; ++i)
            invokeVoid(N(SHOOT_BULLET), from, to, 0, true, static_cast<DWORD>(weapon), Entity{}, true, -1.0f, false, Entity{}, Entity{});
    }

    // Aiming: the copy is given the game's walk-while-aiming task toward where its player is going, the gun
    // up at 20 m along the aim (standing: a goal 4 m ahead at pace 0, so it never arrives and keeps aiming).
    // Asked again when the aim point moves more than 1.5 m (after 350 ms), else every 3 s. False: not aiming.
    bool AimMove(Remote& r, const Snapshot& s, ULONGLONG now)
    {
        if (!(s.flags & kFlagAiming) || !N(AIM_WHILE_GOING) || !r.weaponShown)
        {
            if (r.aimTaskAt)
            {
                r.aimTaskAt = 0;
                r.taskAt = 0;   // the walk task again at once
                r.gait = 0;
            }
            return false;
        }
        const Vector3 pos = invoke<Vector3>(N(GET_ENTITY_COORDS), r.ped, false);
        const float speed = sqrtf(s.vx * s.vx + s.vy * s.vy);
        const bool standing = speed < 0.3f;
        const float fx = -sinf(s.aimYaw), fy = cosf(s.aimYaw);
        Vector3 goal{ s.x + s.vx * 0.8f, s.y + s.vy * 0.8f, s.z, 0 };
        if (standing)
            goal = Vector3{ pos.x + fx * 4.0f, pos.y + fy * 4.0f, pos.z, 0 };
        const Vector3 at{ pos.x + fx * cosf(s.aimPitch) * 20.0f, pos.y + fy * cosf(s.aimPitch) * 20.0f, pos.z + 0.6f + sinf(s.aimPitch) * 20.0f, 0 };
        const float moved = sqrtf((at.x - r.aimAtX) * (at.x - r.aimAtX) + (at.y - r.aimAtY) * (at.y - r.aimAtY) + (at.z - r.aimAtZ) * (at.z - r.aimAtZ));
        if (!r.aimTaskAt || now - r.aimTaskAt >= 3000 || (moved > 1.5f && now - r.aimTaskAt >= 350))
        {
            const float gait = standing ? 0.0f : (speed > 4.0f ? 2.0f : 1.0f);
            invokeVoid(N(AIM_WHILE_GOING), r.ped, goal, at, gait, 0.5f, 0, 0, static_cast<DWORD>(0), Entity{});
            r.aimTaskAt = now;
            r.aimAtX = at.x, r.aimAtY = at.y, r.aimAtZ = at.z;
        }
        return true;
    }

    // Its player falls (ragdoll: a hit, a car, a fall from high): the copy falls too. Copies have the ragdoll
    // off (they must not fall on their own); it is allowed while their player is down, and the copy is knocked
    // down again each second while the flag stays. True while it lies or gets up: no walk order meanwhile.
    bool Ragdoll(Remote& r, const Snapshot& s, ULONGLONG now)
    {
        if (s.flags & kFlagRagdoll)
        {
            if (!N(TASK_KNOCKED_OUT))
                return false;
            if (!r.ragdoll || now - r.koAt >= 1000)
            {
                if (!r.ragdoll && N(PED_CAN_RAGDOLL))
                    invokeVoid(N(PED_CAN_RAGDOLL), r.ped, true);
                invokeVoid(N(TASK_KNOCKED_OUT), r.ped, 1200, false);
                if (!r.ragdoll)
                    Log("VI-MP: %s falls (ragdoll)", r.name.c_str());
                r.ragdoll = true;
                r.koAt = now;
            }
            r.nextTask = 0;
            r.gait = 0;
            return true;
        }
        if (!r.ragdoll)
            return false;
        if (now - r.koAt < 1500)
            return true;   // getting up
        r.ragdoll = false;
        if (N(PED_CAN_RAGDOLL))
            invokeVoid(N(PED_CAN_RAGDOLL), r.ped, false);
        r.nextTask = 0;
        return false;
    }

    // Crouched or in cover, standing still: the copy crouches (TASK_DUCK, asked again every 2 s).
    void Crouch(Remote& r, const Snapshot& s, ULONGLONG now)
    {
        const float speed = sqrtf(s.vx * s.vx + s.vy * s.vy);
        if (!(s.flags & kFlagCrouched) || speed >= 0.3f || !N(TASK_DUCK) || (s.flags & kFlagAiming))
        {
            r.duckAt = 0;
            return;
        }
        if (r.duckAt && now - r.duckAt < 2000)
            return;
        invokeVoid(N(TASK_DUCK), r.ped, 2600);
        r.duckAt = now;
        r.taskAt = now;   // no walk order on top of it while it stays crouched
    }

    void DrawOthers(bool draw)
    {
        const ULONGLONG now = NowMs();
        const ULONGLONG at = now - static_cast<ULONGLONG>(g_set.delayMs);   // (per player below: longer on a bad connection)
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
                {
                    // Their own delay: at least interp_delay_ms, more when their states come in bursts (the copy
                    // walked past the newest state, then was pulled back: half on the spot, jumps, the walk restarting).
                    const ULONGLONG delay = static_cast<ULONGLONG>(fmaxf(static_cast<float>(g_set.delayMs), fminf(n.gapMs + 80.0f, 700.0f)));
                    f.has = Sample(n.snaps, now - delay, f.s);
                }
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
                ReleaseOutfit(r);
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    g_outfitIn.erase(f.id);
                    g_charIn.erase(f.id);
                    g_lookIn.erase(f.id);
                    g_dmgIn.erase(f.id);
                }
                g_draw.erase(f.id);
                continue;
            }
            if (!draw || !f.has)
                continue;
            const Snapshot& s = f.s;
            // The player chose another character (CHAR): the copy is made again with it.
            if (r.model && !r.strong)
            {
                const UINT64 want = ModelFor(f.id);
                if (want != r.model)
                {
                    Log("VI-MP: %s is now drawn as model %016llX (their choice)", r.name.c_str(), want);
                    if (r.ped.valid())
                        DeletePed(r.ped);
                    ReleaseOutfit(r);
                    r.ped = Entity{};
                    r.seatedIn = Entity{};
                    r.outfitHave.clear();
                    r.outfitPed = Entity{};
                    r.outfitTries = 0;
                    r.model = want;
                }
            }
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
            else if (Ragdoll(r, s, now))
                ;   // its player is down: the copy falls with them
            else
            {
                // Jumps and climbs: played on the copy when its player's flag rises (TASK_JUMP / TASK_CLIMB,
                // as ReVIved-MP does), and no walk order meanwhile so the move plays out; then the walk again.
                const bool jumping = (s.flags & kFlagJumping) != 0, climbing = (s.flags & kFlagClimbing) != 0;
                if (jumping && !r.wasJump && N(TASK_JUMP))
                {
                    invokeVoid(N(TASK_JUMP), r.ped, false);
                    r.actionUntil = now + 800;
                }
                if (climbing && !r.wasClimb && N(TASK_CLIMB))
                {
                    invokeVoid(N(TASK_CLIMB), r.ped, false);
                    r.actionUntil = now + 1500;
                }
                r.wasJump = jumping;
                r.wasClimb = climbing;
                if (now < r.actionUntil || jumping || climbing)
                {
                    r.nextTask = 0;   // a fresh walk order right after
                    r.gait = 0;
                }
                else if (!(s.hasWeapon && AimMove(r, s, now)))
                {
                    Move(r, s, now);
                    Crouch(r, s, now);
                }
                if (s.hasWeapon)
                {
                    ArmCopy(r, s.weapon, now);
                    AimAndShoot(r, s, now);
                }
            }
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
            g_parked.push_back({ r.car, r.carModel, false, 0 });   // put on the ground once it stands still (SettleParked)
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

    return 0;
	}

    bool PlaceOnGroundGuarded(const Entity& e);   // below (SettleParked)

    void Follow(Remote& r, const Snapshot& s)
    {
        const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), r.car, false);
        const float tx = s.x, ty = s.y, tz = s.z - r.seatDz;   // the driver's place, the vehicle's origin lower
        const bool freeHeight = (s.flags & kFlagFreeHeight) != 0;   // a test bot: its height is the one it started at
        const float ex = tx - c.x, ey = ty - c.y, ez = freeHeight ? 0.0f : tz - c.z;
        const float err = sqrtf(ex * ex + ey * ey + ez * ez);
        const bool rot = g_set.carRotation && (s.flags & kFlagRotation) && N(SET_ENTITY_ROTATION);
        const UINT64 setVelocity = VelocityNative();
        // A bot's vehicle more than 3 m below the height it started at went through the ground (07:13 log: 7.7 m
        // under, for good), or more than 6 m above it is in the air: put back there and onto the ground.
        if (freeHeight && (tz - c.z > 3.0f || c.z - tz > 6.0f))
        {
            Snapshot up = s;
            up.z = tz + 1.0f;
            Place(r.car, up);
            if (N(PLACE_ON_GROUND))
                PlaceOnGroundGuarded(r.car);
            return;
        }
        const float sendSpeed = sqrtf(s.vx * s.vx + s.vy * s.vy);
        // Placed only when far off: at speed the copy is naturally a little behind (8 m at a walk, half a second
        // of travel at speed), so it is not snapped back at every bump.
        if (err > fmaxf(8.0f, sendSpeed * 0.5f) || !setVelocity)
        {
            Snapshot low = s;
            low.z = freeHeight ? c.z + 2.0f : tz;
            Place(r.car, low);
            if (freeHeight && N(PLACE_ON_GROUND))
                PlaceOnGroundGuarded(r.car);
        }
        else
        {
            // The player's velocity, plus a pull toward the place: gentle when close (no shaking around the
            // place), firmer when behind, and never more than 8 m/s on top (no lurch after a hitch).
            const float kPull = err < 0.5f ? 2.0f : 4.0f;
            float cx = ex * kPull, cy = ey * kPull, cz = ez * kPull;
            const float corr = sqrtf(cx * cx + cy * cy + cz * cz);
            if (corr > 8.0f)
            {
                cx *= 8.0f / corr;
                cy *= 8.0f / corr;
                cz *= 8.0f / corr;
            }
            float vx = s.vx + cx, vy = s.vy + cy, vz = s.vz + cz;
            if (freeHeight && N(GET_ENTITY_VELOCITY))
            {
                const Vector3 v = invoke<Vector3>(N(GET_ENTITY_VELOCITY), r.car, 0);
                // Never upward: a bump's upward speed, given back every frame, climbed 2.4 m/s for good (07:22 log,
                // 89 m up); gravity's fall kept, a little pressed down.
                vz = isfinite(v.z) ? fminf(v.z, 0.0f) - 0.3f : -1.0f;
            }
            const float speed = sqrtf(s.vx * s.vx + s.vy * s.vy + s.vz * s.vz);
            if (speed < 0.2f && err < 0.15f)
                vx = vy = vz = 0;   // stopped: stays still
            invokeVoid(setVelocity, r.car, Vector3{ vx, vy, vz, 0 });
            // Did it take? Told more than 3 m/s, moving less than a third of it, for 45 frames: the next way.
            const float told = sqrtf(vx * vx + vy * vy + vz * vz);
            if (N(GET_ENTITY_VELOCITY) && told > 3.0f && !freeHeight)   // a bot's car stuck on something proves nothing (07:14: one stuck bot switched every car to placing)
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
        {
            // The game took the copy's vehicle away (burnt, wrecked): made again, or the driver would go round
            // seated in the air.
            r.car = Entity{};
            if (r.carModel == s.vehicle && r.carRemakes < 3)
            {
                ++r.carRemakes;
                r.carSubmitted = false;
                r.carLost = false;
                r.carAskedAt = now;
                Log("VI-MP: %s's vehicle is gone: made again (%d)", r.name.c_str(), r.carRemakes);
            }
        }
        if (r.carModel != s.vehicle)
        {
            Park(r);
            r.carRemakes = 0;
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
                if (N(SET_ENTITY_INVINCIBLE))
                    invokeVoid(N(SET_ENTITY_INVINCIBLE), r.car, true);   // a copy: its player's own vehicle takes the damage, not this one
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

    // A vehicle of that model already here within 5 m of a place (a parked one, a copy's, ours): a VEH for it
    // is not made a second time (after a reconnect the server sends every world vehicle again: they were made
    // twice, one inside the other).
    bool VehicleHere(UINT64 model, float x, float y, float z)
    {
        auto near_ = [&](const Entity& e) {
            if (!e.valid() || !Exists(e) || invoke<UINT64>(N(GET_ENTITY_MODEL), e) != model)
                return false;
            const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), e, false);
            return (c.x - x) * (c.x - x) + (c.y - y) * (c.y - y) < 25.0f && fabsf(c.z - z) < 4.0f;
        };
        for (const Parked& pk : g_parked)
            if (near_(pk.car))
                return true;
        for (const auto& [id, r] : g_draw)
            if (near_(r.car))
                return true;
        return near_(g_myCar) || near_(g_myLastCar);
    }

    // Vehicles the others made or left (VEH): made here too, one at a time, at the place the server knows
    // (where it was left, not where it was first made), found right after (the new one of that model there),
    // kept as a parked vehicle: their owner's copy takes it when they drive. Only once this player is within
    // kVehStreamRadius of it, with the ground asked for first: made far away (or under the loading screen,
    // before the world was there), they stayed in the air.
    constexpr float kVehStreamRadius = 250.0f;
    std::vector<WorldCar> g_vehPending;   // VEH not made yet (too far), script fiber only

    void WorldCars(ULONGLONG now, const Vector3& me)
    {
        std::vector<VehClear> clears;
        {
            std::lock_guard<std::mutex> l(g_lock);   // only the copy under the lock (the game's natives run after)
            while (!g_vehIn.empty())
            {
                if (g_vehPending.size() < 128)
                    g_vehPending.push_back(g_vehIn.front());
                g_vehIn.pop_front();
            }
            clears.assign(g_vehClearIn.begin(), g_vehClearIn.end());
            g_vehClearIn.clear();
        }
        for (const VehClear& c : clears)
        {
            const int n = ClearParked(Vector3{ c.x, c.y, c.z, 0 }, c.radius);
            g_vehPending.erase(std::remove_if(g_vehPending.begin(), g_vehPending.end(),
                                              [&](const WorldCar& w) {
                                                  return (w.x - c.x) * (w.x - c.x) + (w.y - c.y) * (w.y - c.y) + (w.z - c.z) * (w.z - c.z) <
                                                         c.radius * c.radius;
                                              }),
                               g_vehPending.end());
            Log("VI-MP: vehicles cleared by staff near %.0f %.0f: %d here", c.x, c.y, n);
        }
        static WorldCar cur{};
        static bool busy = false, submitted = false;
        static ULONGLONG since = 0;
        static Entity before[16]{};
        static int beforeCount = 0;
        if (!busy)
        {
            // The closest one within reach, if any.
            static ULONGLONG nextPick = 0;
            if (g_vehPending.empty() || now < nextPick)
                return;
            nextPick = now + 250;
            size_t best = g_vehPending.size();
            float bestD = kVehStreamRadius * kVehStreamRadius;
            for (size_t i = 0; i < g_vehPending.size(); ++i)
            {
                const WorldCar& w = g_vehPending[i];
                const float d = (w.x - me.x) * (w.x - me.x) + (w.y - me.y) * (w.y - me.y);
                if (d < bestD)
                    bestD = d, best = i;
            }
            if (best == g_vehPending.size())
                return;
            cur = g_vehPending[best];
            g_vehPending.erase(g_vehPending.begin() + static_cast<std::ptrdiff_t>(best));
            if (N(GET_ENTITY_MODEL) && VehicleHere(cur.model, cur.x, cur.y, cur.z))
            {
                Log("VI-MP: player %d's vehicle (model %016llX) is already here, not made again", cur.owner, cur.model);
                return;
            }
            busy = true;
            submitted = false;
            since = now;
            invokeVoid(N(REQUEST_MODEL), cur.model, false);
            if (N(REQUEST_COLLISION))
                invokeVoid(N(REQUEST_COLLISION), Vector3{ cur.x, cur.y, cur.z, 0 });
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
            // The ground there: asked when picked, given a second to come in (it is settled again once made).
            if (now - since < 1000)
            {
                if (N(REQUEST_COLLISION))
                    invokeVoid(N(REQUEST_COLLISION), Vector3{ cur.x, cur.y, cur.z, 0 });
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
            g_parked.push_back({ near_[i], cur.model, false, now });
            Log("VI-MP: player %d's vehicle is here too (model %016llX at %.1f %.1f %.1f)", cur.owner, cur.model, cur.x, cur.y, cur.z);
            busy = false;
            return;
        }
        if (now - since > 5000)
        {
            Log("VI-MP: player %d's vehicle was asked but not found", cur.owner);
            busy = false;
        }
    }

    // Parked vehicles put down on the ground, once: when this player is near and the game has the ground around
    // the vehicle (asked for every 2 s until then). Under a guard: the native's second argument is not known for
    // sure (PLACE_ENTITY_ON_GROUND_PROPERLY=0 in natives.ini turns it off).
    bool PlaceOnGroundGuarded(const Entity& e)
    {
        __try
        {
            invoke<bool>(N(PLACE_ON_GROUND), e, false);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    void SettleParked(ULONGLONG now, const Vector3& me)
    {
        static ULONGLONG next = 0;
        static bool broken = false;
        if (now < next || !N(COLLISION_LOADED))
            return;
        next = now + 500;
        int settledNow = 0;
        for (Parked& pk : g_parked)
        {
            if (pk.settled || !Exists(pk.car))
                continue;
            if (!pk.since)
                pk.since = now;
            const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), pk.car, false);
            if ((c.x - me.x) * (c.x - me.x) + (c.y - me.y) * (c.y - me.y) > 200.0f * 200.0f)
                continue;
            if (!invoke<bool>(N(COLLISION_LOADED), pk.car))
            {
                if (N(REQUEST_COLLISION) && (now - pk.since) % 2000 < 500)
                    invokeVoid(N(REQUEST_COLLISION), c);
                continue;
            }
            pk.settled = true;
            if (N(FREEZE_ENTITY))
                invokeVoid(N(FREEZE_ENTITY), pk.car, false);
            if (N(SET_ENTITY_COLLISION))
                invokeVoid(N(SET_ENTITY_COLLISION), pk.car, true, true);
            if (!broken && N(PLACE_ON_GROUND) && !PlaceOnGroundGuarded(pk.car))
            {
                broken = true;
                Log("VI-MP: vehicles: putting a vehicle on the ground faulted, off until restart");
            }
            if (N(SET_ENTITY_VELOCITY))
                invokeVoid(N(SET_ENTITY_VELOCITY), pk.car, Vector3{ 0, 0, -0.5f, 0 });   // woken up: falls if still above
            if (++settledNow >= 4)
                break;   // a few a pass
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

    // --- Online rules the game's own scripts cannot undo (ScriptHookVI's shviBlockNative) --------------------
    // The game's scripts get 0 back from these, at once, while this player is online; this mod still uses them.
    // Map icons (story off): every way the scripts make one (gta6-hash-database names; trace: the story's
    // scripts make them at the start and later). Slow motion: the special ability ("concentration", both sticks)
    // is a script setting SET_TIME_SCALE 0.1 (trace), for everyone around in multiplayer. The money counter:
    // the HUD's script reads GET_PED_MONEY every second and shows it when it changes; it now reads 0, always.
    const UINT64 kBlipMakers[] = {
        0x09692FFDAAB262ACull,   // BLIP_ADD_FOR_COORDS
        0x2591839EDC08B3D0ull,   // BLIP_ADD_FOR_ENTITY
        0xBC36B10812F5D5B8ull,   // _BLIP_ADD_FOR_MAP_AREA
        0xD25677C4A0CFEB4Full,   // _BLIP_ADD_FOR_MAP_AREA_AT_COORDS
        0x3D69D139C1A6C206ull,   // _BLIP_ADD_FOR_STYLE
        0x15C345EFBC2ED6F4ull,   // BLIP_ADD_FOR_RADIUS
        0x5CBBC18F5910F3ABull,   // _BLIP_ADD_FOR_VOLUME
        0x5733B712B1BCAFC1ull,   // _BLIP_CLONE
        0xF2E464A4CC623307ull,   // _SET_BLIP_TYPE_ENABLED: the story's scripts turned the icon types back on (f4c36362, 30 times in the 07:03 trace)
    };
    constexpr UINT64 kSetTimeScale = 0xAF7AB7A9697D509Full, kGetPedMoney = 0x45784518C096EBA4ull;

    // What the game's scripts use to make its characters talk: their lines and the subtitles that go with
    // them (07:54 test: characters still talking, subtitles on screen).
    const UINT64 kSpeechMakers[] = {
        0xA8D551A92D36E5F4ull,   // CREATE_NEW_SCRIPTED_CONVERSATION
        0x424921CA61574C02ull,   // _CREATE_NEW_SCRIPTED_CONVERSATION_WITH_HASH
        0x584C4944E94361AA,      // _CREATE_NEW_SCRIPTED_CONVERSATION_WITH_DIALOGUE
        0x8B8397A4EF56FD70ull,   // _PLAY_SCRIPTED_CONVERSATION
        0x2CD66CE71C0564ABull,   // _PRELOAD_SCRIPTED_CONVERSATION
        0x752A35F2866CD4A8ull,   // _PLAY_AMBIENT_SPEECH_FROM_ENTITY_NATIVE
        0x12CC81BA129BFFE8ull,   // PLAY_AMBIENT_SPEECH_FROM_POSITION_NATIVE
        0x9C643B9A8D1B2E3Bull,   // _CREATE_NEW_SCRIPTED_PED_AMBIENT_SPEECH
    };

    void BlockNatives(bool blips)
    {
        static int doneBlips = -1;
        static bool doneOthers = false;
        if (!doneOthers)
        {
            doneOthers = true;
            if (g_set.noSlowMotion)
                Log("VI-MP: slow motion for the game's scripts: %s", shviBlockNative(kSetTimeScale, 1) ? "blocked" : "could not be blocked (reset every frame instead)");
            if (g_set.hideMoney)
                Log("VI-MP: money counter: %s", shviBlockNative(kGetPedMoney, 1) ? "the game's scripts read 0" : "could not be hidden");
            if (g_set.blockPhone)
            {
                // The game's phone script asks whether the player may use the phone (and its camera) before it
                // makes the phone (08:20 trace: _CAN_PED_USE_MOBILE_PHONE, then _CREATE_MOBILE_PHONE_FOR_PED_WITH_PARAMS
                // on a long press). Blocked, they answer no / make nothing: neither the phone nor its camera opens.
                const UINT64 phone[] = { 0xC8FCA87ACD4A3FA2ull, 0x540105F37D54FE21ull, 0xCA39FC3F1EE623A8ull };
                int ok = 0;
                for (const UINT64 h : phone)
                    ok += shviBlockNative(h, 1) ? 1 : 0;
                Log("VI-MP: the phone: blocked for the game's scripts (%d of 3 natives)", ok);
            }
            if (g_set.syncTime)
            {
                // The game's scripts set and move the clock themselves (story, sleep, missions): online the
                // server's time is the one for everyone, so they can no longer change it (this mod still can).
                const UINT64 clock[] = { 0x04D21127C5AD3A60ull, 0x1772F4E2FE7B8AF5ull, 0x88FE2CC95483DAE3ull, 0x6D40C881B2E5A6F3ull };
                int ok = 0;
                for (const UINT64 h : clock)
                    ok += shviBlockNative(h, 1) ? 1 : 0;
                Log("VI-MP: the time of day: the game's scripts can no longer change it (%d of 4 natives)", ok);
            }
            if (g_set.noInteractions)
            {
                // The game's interactions online (vending machines, shops, objects to use): its scripts ask
                // CAN_START_ITEM_INTERACTION before starting one, and fill the prompt (name, price) with
                // _SET_ITEM_PROMPT_INFO_REQUEST (the 09:09 trace, at a vending machine). Both blocked for them.
                const UINT64 items[] = { 0x09D93418D2E643B2ull, 0xCAF09BEC02BE2E2Bull };
                int ok = 0;
                for (const UINT64 h : items)
                    ok += shviBlockNative(h, 1) ? 1 : 0;
                Log("VI-MP: the game's interactions (vending machines, shops): blocked for its scripts (%d of 2 natives)", ok);
            }
            if (g_set.noQuickSelect)
            {
                // Holding D-pad down opens the game's quick-select ("landmarks" / repères): blurred world, time
                // slowed. Its script (hud_quick_select) pushes a named effect with 0x652BC3636B839F7A(1, "WeaponWheel", 0)
                // and pops it with 0xA87140F904F2F433 (events tsv 09:20). Only the push is blocked for scripts.
                const bool ok = shviBlockNative(0x652BC3636B839F7Aull, 1);
                Log("VI-MP: the game's quick-select / landmarks slow-down: %s for its scripts", ok ? "blocked" : "NOT blocked");
            }
            if (g_set.noSpeech)
            {
                int ok = 0;
                for (const UINT64 h : kSpeechMakers)
                    ok += shviBlockNative(h, 1) ? 1 : 0;
                Log("VI-MP: the game's characters' lines: blocked for its scripts (%d of %d natives)", ok, static_cast<int>(sizeof(kSpeechMakers) / sizeof(kSpeechMakers[0])));
            }
        }
        const int want = blips && g_set.hideBlips && g_set.blockBlipNatives ? 1 : 0;
        if (want == doneBlips)
            return;
        doneBlips = want;
        int ok = 0;
        for (const UINT64 h : kBlipMakers)
            ok += shviBlockNative(h, want);
        Log("VI-MP: map icons: the game's scripts %s make them (%d of %d natives)", want ? "can no longer" : "can again", ok,
            static_cast<int>(sizeof(kBlipMakers) / sizeof(kBlipMakers[0])));
    }

    // Online: the blocks go in as this mod loads, before the game's scripts start. ScriptHookVI loads the mods
    // once the natives are known but long before the script tick is found (30 s or more): the story's scripts
    // make their map icons in that time, and a block put in later leaves those icons on the map for good
    // (the 06:50 trace: BLIP_ADD_* at 24 s, the blocks at 34 s).
    void EarlyBlocks()
    {
        char server[8] = {}, session[8] = {};
        if (!GetEnvironmentVariableA("VI_MP_SERVER", server, sizeof(server)) || !GetEnvironmentVariableA("VI_MP_SESSION", session, sizeof(session)))
            return;
        LoadSettings();
        Log("VI-MP: online start: blocking the game's map icons, money and slow motion before its scripts run");
        BlockNatives(true);   // story off until the server says otherwise (WORLD)
    }

    UINT32 InputHash(const char* s)   // joaat of the lower-case name: the game's inputs
    {
        UINT32 h = 0;
        for (; *s; ++s)
        {
            h += static_cast<UINT8>(tolower(static_cast<unsigned char>(*s)));
            h += h << 10;
            h ^= h >> 6;
        }
        h += h << 3;
        h ^= h >> 11;
        h += h << 15;
        return h;
    }

    // Every frame online: the special ability can be neither started nor kept on, and time runs at 1.
    // The time of day from the server's TIME line: this game's clock is set when it is more than 2 game minutes
    // off (the game moves its clock on its own between two lines, at its own pace).
    void SyncTime(ULONGLONG now)
    {
        static ULONGLONG next = 0;
        static bool logged = false;
        if (!g_set.syncTime || now < next || !N(SET_CLOCK_TIME) || !N(GET_CLOCK_HOURS) || !N(GET_CLOCK_MINUTES))
            return;
        next = now + 2000;
        int secs, minuteMs;
        ULONGLONG at;
        {
            std::lock_guard<std::mutex> l(g_lock);
            secs = g_timeSecs;
            minuteMs = g_timeMinuteMs;
            at = g_timeAt;
        }
        if (secs < 0)
            return;
        long long want = secs;
        if (minuteMs > 0)
            want += static_cast<long long>((GetTickCount64() - at) * 60 / static_cast<ULONGLONG>(minuteMs));
        want %= 24 * 3600;
        const int h = invoke<int>(N(GET_CLOCK_HOURS)), m = invoke<int>(N(GET_CLOCK_MINUTES));
        if (h < 0 || h > 23 || m < 0 || m > 59)
            return;
        long long diff = (h * 3600LL + m * 60LL) - want;
        if (diff < 0)
            diff = -diff;
        if (diff > 12 * 3600)
            diff = 24 * 3600 - diff;   // across midnight
        if (diff <= 120)
            return;
        invokeVoid(N(SET_CLOCK_TIME), static_cast<int>(want / 3600), static_cast<int>(want / 60 % 60), static_cast<int>(want % 60), false);
        if (!logged || diff > 600)
            Log("VI-MP: the time of day set to the server's: %02d:%02d (was %02d:%02d)", static_cast<int>(want / 3600), static_cast<int>(want / 60 % 60), h, m);
        logged = true;
    }

    // The game's pause menu and map off (a resource: VI-MPMaps shows its own map instead). Their keys are taken
    // from the game every frame (Esc / P / the map key); the resource opens its own menu on those keys. Whether
    // the game's frontend obeys DISABLE_CONTROL_ACTION is not known yet: the log says so after the first try.
    // --- Leaving from the game (the pause menu's Quit / Disconnect, a resource calls them) -------------
    // Quit: the game closes, and VI-MP (the server browser, hidden while the game runs) closes with it.
    // Disconnect: VI-MP is told first (kBackToBrowser, WM_APP + 60 in launcher.cpp), so once the game has
    // closed it leaves the server and shows its server browser again. If VI-MP is not running, it is
    // started the way VI Launcher starts it (its "opens VI-MP" event), from Content\bin or Content\App.
    void LeaveGame(bool toBrowser)
    {
        static std::atomic<bool> leaving{ false };
        if (leaving.exchange(true))
            return;
        Log("VI-MP: %s (pause menu)", toBrowser ? "disconnect: back to the server browser" : "quit: the game closes");
        if (toBrowser)
        {
            if (HWND app = FindWindowW(L"VIMultiplayer", nullptr))
                PostMessageW(app, WM_APP + 60, 0, 0);
            else
            {
                wchar_t path[MAX_PATH] = {};
                GetModuleFileNameW(nullptr, path, MAX_PATH);
                std::wstring dir = path;
                dir = dir.substr(0, dir.find_last_of(L"\\/"));
                std::wstring content;
                for (std::wstring d = dir; d.size() > 3; d = d.substr(0, d.find_last_of(L"\\/")))
                {
                    const std::wstring leaf = d.substr(d.find_last_of(L"\\/") + 1);
                    if (_wcsicmp(leaf.c_str(), L"Content") == 0)
                    {
                        content = d;
                        break;
                    }
                    if (d.find_last_of(L"\\/") == std::wstring::npos)
                        break;
                }
                bool started = false;
                if (!content.empty())
                {
                    HANDLE go = CreateEventW(nullptr, TRUE, TRUE, L"Local\\VI-Launcher-Opens-VI-MP");
                    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, L"Local\\VI-MP-Opened");
                    for (const wchar_t* sub : { L"\\bin\\VI-MP-App.exe", L"\\App\\VI-MP-App.exe" })
                    {
                        std::wstring exe = content + sub;
                        if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES)
                            continue;
                        std::wstring cmd = L"\"" + exe + L"\"";
                        const std::wstring cwd = exe.substr(0, exe.find_last_of(L"\\/"));
                        STARTUPINFOW si{ sizeof(si) };
                        PROCESS_INFORMATION pi{};
                        if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, cwd.c_str(), &si, &pi))
                        {
                            AllowSetForegroundWindow(pi.dwProcessId);
                            CloseHandle(pi.hThread);
                            CloseHandle(pi.hProcess);
                            started = true;
                            if (ready)
                                WaitForSingleObject(ready, 15000);
                            break;
                        }
                    }
                    if (ready)
                        CloseHandle(ready);
                    if (go)
                        CloseHandle(go);
                }
                Log("VI-MP: the server browser %s", started ? "was started" : "was not found (Content\\bin\\VI-MP-App.exe)");
            }
        }
        g_stop = true;
        Sleep(150);   // the log line written, the message delivered
        TerminateProcess(GetCurrentProcess(), 0);
    }
    void QuitGame() { LeaveGame(false); }
    void DisconnectToBrowser() { LeaveGame(true); }

    std::atomic<bool> g_gamePauseOff{ false };
    void SetGamePauseMenu(bool on)
    {
        if (g_gamePauseOff.load() == !on)
            return;
        g_gamePauseOff = !on;
        Log("VI-MP: the game's pause menu and map %s (resource)", on ? "allowed again" : "off: their keys are taken from the game");
    }
    bool GamePauseMenuOn() { return !g_gamePauseOff.load(); }
    void BlockPauseMenu()
    {
        if (!g_gamePauseOff.load() || !N(DISABLE_CONTROL_ACTION))
            return;
        static const UINT32 inputs[] = { InputHash("input_frontend_pause"), InputHash("input_frontend_pause_alternate"), InputHash("input_map"),
                                         0x60C2A664u, 0xD82E0BD2u, 0x040B2702u, 0x4A903C11u, 0x37C136ABu };
        for (const UINT32 i : inputs)
            invokeVoid(N(DISABLE_CONTROL_ACTION), 0, static_cast<UINT64>(i), true);
    }

    // The game's quick-select ("landmarks" / repères, hold D-pad down): its keys are taken from the game each frame.
    // Names from the hash DB; the second hash of each pair is the same input's other entry there.
    void BlockQuickSelect()
    {
        if (!g_set.noQuickSelect || !N(DISABLE_CONTROL_ACTION))
            return;
        static const UINT32 inputs[] = {
            InputHash("input_select_item_wheel"), 0x7727D92Au,
            InputHash("input_open_wheel_menu"), 0x584CCC0Eu,
            InputHash("input_hud_quick_select_enter_modify_mode"),
            InputHash("input_select_radar_mode"), 0x2CFCE3F4u };
        for (const UINT32 i : inputs)
            invokeVoid(N(DISABLE_CONTROL_ACTION), 0, static_cast<UINT64>(i), true);
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            Log("VI-MP: the game's quick-select / landmarks keys are taken from the game (no_quick_select=0 gives them back)");
        }
    }

    void NoSlowMotion(const Entity& ped, ULONGLONG now)
    {
        if (!g_set.noSlowMotion || !ped.valid())
            return;
        static const UINT32 inputs[] = { InputHash("input_special_ability"), InputHash("input_special_ability_pc"),
                                         InputHash("input_special_ability_secondary"), InputHash("input_special_ability_action") };
        if (N(DISABLE_CONTROL_ACTION))
            for (const UINT32 i : inputs)
                invokeVoid(N(DISABLE_CONTROL_ACTION), 0, static_cast<UINT64>(i), true);
        static ULONGLONG next = 0, nextLog = 0;
        if (N(SPECIAL_ABILITY_ACTIVE) && invoke<bool>(N(SPECIAL_ABILITY_ACTIVE), ped, 0))
        {
            if (N(SPECIAL_ABILITY_RESET))
                invokeVoid(N(SPECIAL_ABILITY_RESET), ped, 0);
            if (now >= nextLog)
            {
                nextLog = now + 30000;
                Log("VI-MP: the special ability is off online: stopped");
            }
        }
        if (N(GET_TIME_SCALE) && N(SET_TIME_SCALE))
        {
            const float scale = invoke<float>(N(GET_TIME_SCALE));
            if (isfinite(scale) && scale < 0.99f)
                invokeVoid(N(SET_TIME_SCALE), 1.0f);
        }
        if (now < next)
            return;
        next = now + 1000;
        if (N(SPECIAL_ABILITY_DISABLED))
            invokeVoid(N(SPECIAL_ABILITY_DISABLED), ped, 0, true);
    }

int ClearParked(const Vector3& p, float radius);
#include "vimp_lists.inc"
#include "vimp_admin.inc"
#include "vimp_lua.inc"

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
        if (online)
            BlockNatives(true);   // story off until the server says otherwise (WORLD)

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
                // With the game's own passers-by off, also once the world around is clean (30 s at most): they
                // were seen for a few seconds at the arrival, until the removal had gone round.
                bool ambientAllowed;
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    ambientAllowed = g_world.ambient;
                }
                const bool clean = g_worldClean || ambientAllowed;
                if (worldSaid && !coverGone && ((g_ownModelDone && clean) || !online || now - worldAt > 30000))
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
                else
                {
                    if (N(IS_PED_JUMPING) && invoke<bool>(N(IS_PED_JUMPING), ped))
                        flags |= kFlagJumping;
                    if (N(IS_PED_CLIMBING) && invoke<bool>(N(IS_PED_CLIMBING), ped))
                        flags |= kFlagClimbing;
                }
                // The weapon in hand, the aim (the camera's direction) and the shots, for the others' copies.
                static UINT32 shotCount = 0;
                static bool wasShooting = false;
                const UINT32 weaponNow = car.valid() ? 0 : HeldWeapon(ped, true);
                const bool aimingNow = !car.valid() && N(IS_AIM_CAM_ACTIVE) && invoke<bool>(N(IS_AIM_CAM_ACTIVE));
                const bool shootingNow = !car.valid() && N(IS_PED_SHOOTING) && invoke<bool>(N(IS_PED_SHOOTING), ped);
                if (shootingNow && !wasShooting)
                    ++shotCount;
                wasShooting = shootingNow;
                if (aimingNow)
                    flags |= kFlagAiming;
                if (!car.valid() && ((N(IS_PED_DUCKING) && invoke<bool>(N(IS_PED_DUCKING), ped)) ||
                                     (N(AIMING_FROM_COVER) && invoke<bool>(N(AIMING_FROM_COVER), ped)) ||
                                     (N(GOING_INTO_COVER) && invoke<bool>(N(GOING_INTO_COVER), ped))))
                    flags |= kFlagCrouched;
                if (!car.valid() && N(IS_PED_RAGDOLL) && invoke<bool>(N(IS_PED_RAGDOLL), ped))
                    flags |= kFlagRagdoll;
                // An interaction the game started anyway (a vending machine, a shop counter): stopped at once.
                if (g_set.noInteractions && !car.valid() && N(ITEM_INTERACTION_RUNNING) && N(CLEAR_PED_TASKS) &&
                    (invoke<bool>(N(ITEM_INTERACTION_RUNNING), ped, false) || invoke<bool>(N(ITEM_INTERACTION_RUNNING), ped, true)))
                {
                    invokeVoid(N(CLEAR_PED_TASKS), ped, false, false);
                    static int stopped = 0;
                    if (++stopped <= 5)
                        Log("VI-MP: an interaction of the game was stopped (no_interactions=0 allows them)");
                }
                float aimYaw = 0, aimPitch = 0;
                if (N(GET_GAMEPLAY_CAM_ROT))
                {
                    const Vector3 cr = invoke<Vector3>(N(GET_GAMEPLAY_CAM_ROT), 2);
                    if (isfinite(cr.x) && isfinite(cr.z))
                    {
                        // Sent in radians, like this game's headings. The camera's unit is not known for sure:
                        // degrees once a value is out of the radian range (or entity rotations are in degrees).
                        static bool camDegrees = false;
                        if (fabsf(cr.z) > 6.4f || fabsf(cr.x) > 1.65f || g_rotDegrees.load())
                            camDegrees = true;
                        const float k = camDegrees ? 0.0174532925f : 1.0f;
                        aimPitch = cr.x * k, aimYaw = cr.z * k;
                    }
                }
                std::lock_guard<std::mutex> l(g_lock);
                // Sent only once in the world (loading screen gone): before, the player is still being
                // placed (the others saw them across the map, then falling under it).
                Local next{ coverGone || !online, p.x, p.y, p.z, heading, speed, g_local.seq + 1, owner ? 0 : carModel, myHealth, owner };
                next.at = NowMs();
                next.vx = vx, next.vy = vy, next.vz = vz;
                next.rx = rx, next.ry = ry, next.rz = rz;
                next.flags = flags;
                next.weapon = weaponNow;
                next.aimYaw = aimYaw, next.aimPitch = aimPitch;
                next.shots = shotCount;
                g_local = next;
            }
            if (online)
            {
                DrawOthers(draw);
                money::Tick(draw && coverGone);
                if (draw && coverGone)
                    hud::Tick(now);
                if (draw && coverGone)
                {
                    SendOwnOutfit(ped, now);
                    DressCopies(now);
                    LookCars(now);
                }
                if (draw && worldSaid)
                {
                    WorldCars(now, p);
                    SettleParked(now, p);
                }
                if (worldSaid)
                {
                    bool story;
                    {
                        std::lock_guard<std::mutex> l(g_lock);
                        story = g_world.known && g_world.story;
                    }
                    BlockNatives(!story);
                    WorldRules(now);
                    BlockPhone(ped, now);
                    NoSlowMotion(ped, now);
                    BlockPauseMenu();
                    BlockQuickSelect();
                    SyncTime(now);
                    lua::Tick();   // the server's client scripts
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
    {
        scriptRegister(inst, ScriptMain);
        EarlyBlocks();
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        g_stop = true;
        scriptUnregister(inst);
    }
    return TRUE;
}
