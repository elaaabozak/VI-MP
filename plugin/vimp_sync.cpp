// VI-MP's in-game mod (VI-MP.asi), on ScriptHookVI (../shvi). Loaded only by VI-MP Game.exe.
//
// Step 1 (now): checks that the hook works under VI-SP. Every 5 seconds it writes the local player's
// position, heading and health to Content\bin\mp\mods\ScriptHookVI\ScriptHookVI.log ("[mod] VI-MP: ...").
// Next: that state sent to Launch Server 20 times a second, and the other players drawn.
// Part of VI-MP (GPL-3.0-or-later).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include "main.h"

namespace
{
    UINT64 PLAYER_PED_ID, GET_ENTITY_COORDS, GET_ENTITY_HEADING, GET_ENTITY_HEALTH;

    void LoadNatives()
    {
        PLAYER_PED_ID = shviNativeByName("PLAYER_PED_ID");
        GET_ENTITY_COORDS = shviNativeByName("GET_ENTITY_COORDS");
        GET_ENTITY_HEADING = shviNativeByName("GET_ENTITY_HEADING");
        GET_ENTITY_HEALTH = shviNativeByName("GET_ENTITY_HEALTH");
    }

    void ScriptMain()
    {
        // The natives are known once the core has found the game's native table.
        while (!(PLAYER_PED_ID && GET_ENTITY_COORDS))
        {
            LoadNatives();
            WAIT(1000);
        }
        char line[256];
        sprintf_s(line, "VI-MP: hook ready (ScriptHookVI %s)", shviVersion());
        shviLog(line);
        ULONGLONG next = 0;
        for (;;)
        {
            if (GetTickCount64() >= next)
            {
                next = GetTickCount64() + 5000;
                const Entity ped = invoke<Entity>(PLAYER_PED_ID);
                if (!ped.valid())
                    shviLog("VI-MP: no player ped yet");
                else
                {
                    const Vector3 p = invoke<Vector3>(GET_ENTITY_COORDS, ped, false);
                    const float heading = GET_ENTITY_HEADING ? invoke<float>(GET_ENTITY_HEADING, ped) : 0.0f;
                    const int health = GET_ENTITY_HEALTH ? invoke<int>(GET_ENTITY_HEALTH, ped) : -1;
                    sprintf_s(line, "VI-MP: player at x %.2f y %.2f z %.2f, heading %.1f, health %d", p.x, p.y, p.z, heading, health);
                    shviLog(line);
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
        scriptUnregister(inst);
    return TRUE;
}
