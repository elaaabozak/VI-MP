// ScriptHookVI SDK - same shape as ScriptHookV's main.h, so GTA V mod code ports with little change.
// Link against ScriptHookVI.lib. Build mods with the static CRT (/MT): the game folder holds the Xbox
// title's own msvcp140/vcruntime140, which a PC DLL must not pick up.
#pragma once
#include <windows.h>
#include <stdint.h>
#include <string.h>

#define IMPORT extern "C" __declspec(dllimport)

// Registers the script's main function; it runs on the game's script thread, in its own fiber.
IMPORT void scriptRegister(HMODULE module, void (*LP_SCRIPT_MAIN)());
IMPORT void scriptRegisterAdditionalThread(HMODULE module, void (*LP_SCRIPT_MAIN)());
IMPORT void scriptUnregister(HMODULE module);
// Gives control back to the game for at least 'time' ms. Call it in every loop of the script.
IMPORT void scriptWait(DWORD time);

IMPORT void nativeInit(UINT64 hash);
IMPORT void nativePush64(UINT64 val);
IMPORT PUINT64 nativeCall();

IMPORT UINT64* getGlobalPtr(int globalId);   // not available yet: returns nullptr
IMPORT int getGameVersion();

// key, repeats, scanCode, isExtended, isWithAlt, wasDownBefore, isUpNow
typedef void (*KeyboardHandler)(DWORD, WORD, BYTE, BOOL, BOOL, BOOL, BOOL);
IMPORT void keyboardHandlerRegister(KeyboardHandler handler);
IMPORT void keyboardHandlerUnregister(KeyboardHandler handler);

// --- ScriptHookVI extras
struct ShviStatus { int size; int ready; int natives; int nativesSeen; int ticks; unsigned scriptThread; UINT64 tickNative; UINT64 gameBase; };
IMPORT int shviNativeExists(UINT64 hash);
// Offset of a native's handler from the game image's base (0 if unknown); same build = same offsets.
IMPORT UINT64 shviNativeRva(UINT64 hash);
IMPORT void shviGetStatus(ShviStatus* status);
// Hash of a native by name, from the shared table mods\ScriptHookVI\natives.ini; 0 if not known yet.
IMPORT UINT64 shviNativeByName(const char* name);
IMPORT const wchar_t* shviModsDir();
IMPORT void shviLog(const char* text);
// Numbered marker in ScriptHookVI_events.tsv (only while tracing is on).
IMPORT void shviMark(int number);
IMPORT const char* shviVersion();
// Two-letter code of the user's language: "en", "tr", "de", "es" or "ru" (language= in ScriptHookVI.ini;
// auto = Windows display language, "en" when it is none of these). Use it to pick your mod's texts.
IMPORT const char* shviLanguage();
// The game's own scripts may no longer call a native (block = 1): it returns 0 for them at once; mods still
// can. block = 0 lets them again. Returns 1 when done, 0 when the native is unknown or cannot be hooked.
IMPORT int shviBlockNative(UINT64 hash, int block);
// How many calls of the game's scripts were turned away by shviBlockNative.
IMPORT long shviBlockedCalls();
// Where the game's code is mapped (its RVAs count from here); 0 before it is found.
IMPORT UINT64 shviGameBase();

static inline void WAIT(DWORD time) { scriptWait(time); }

// In this game an entity handle is two script slots (16 bytes), and a vector is passed and returned
// packed as four floats in two slots.
struct Entity { UINT64 type; UINT64 id; bool valid() const { return type != 0; } };
struct Vector3 { float x, y, z, w; };

static inline void nativePush(Entity e) { nativePush64(e.type); nativePush64(e.id); }
static inline void nativePush(Vector3 v) { UINT64 q[2]; memcpy(q, &v, 16); nativePush64(q[0]); nativePush64(q[1]); }
static inline void nativePush(float f) { UINT64 v = 0; memcpy(&v, &f, 4); nativePush64(v); }
static inline void nativePush(int i) { nativePush64((UINT64)(UINT32)i); }
static inline void nativePush(bool b) { nativePush64(b ? 1 : 0); }
static inline void nativePush(UINT64 v) { nativePush64(v); }
static inline void nativePush(DWORD v) { nativePush64(v); }
static inline void nativePushAll() {}
template <typename T, typename... R> static inline void nativePushAll(T a, R... rest) { nativePush(a); nativePushAll(rest...); }

// invoke<Ret>(hash, args...) - Ret may be int, float, bool, Entity or Vector3.
template <typename Ret, typename... Args> static inline Ret invoke(UINT64 hash, Args... args)
{
    nativeInit(hash);
    nativePushAll(args...);
    Ret r; memcpy(&r, nativeCall(), sizeof(Ret));
    return r;
}
template <typename... Args> static inline void invokeVoid(UINT64 hash, Args... args)
{
    nativeInit(hash);
    nativePushAll(args...);
    nativeCall();
}
