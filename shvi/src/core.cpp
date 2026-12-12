// ScriptHookVI core - script hook for the Series build of GTA VI running under darner.
//
// What it does, in order:
//   1. waits until the title's code is mapped into the process and scans it for native handlers
//      (hash -> handler, see scan.h); nothing on disk is touched;
//   2. surveys which natives the game's own scripts call (one-shot int3 at each handler entry, caught by a
//      vectored handler) and writes that to ScriptHookVI_trace.tsv - this is how natives get identified;
//   3. picks a native the script thread calls all the time and detours it: that is the "tick" that runs
//      the registered mod scripts on the game's script thread, each in its own fiber (same model as ScriptHookV);
//   4. loads every *.asi beside itself and gives them the ScriptHookV style API (scriptRegister, nativeInit, ...).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <algorithm>
#include <unordered_map>
#include "scan.h"

#define SHVI_VERSION "0.8.1"
#define EXPORT extern "C" __declspec(dllexport)

typedef uint64_t u64; typedef uint8_t u8;

// The context a native handler receives (rcx). Only the first three fields are known for sure.
struct NativeCtx { u64* args; u64* ret; int32_t argc; int32_t pad; u64 unknown[28]; };
typedef void (*NativeHandler)(NativeCtx*);

struct NativeRec {
    u64 hash; u8* addr; u8 orig; u8 prologue; bool padded;
    volatile LONG armed, rounds, lastRound, samples;
    DWORD tid; u64 caller;
    int32_t argc[2]; u64 a[2][6]; u64 r[2][4]; LONG haveRet[2];
    u8* volatile hookRelay;   // shviBlockNative: the relay its entry jumps to (never armed by the survey then)
    volatile LONG blocked;    // 1: calls from the game's own scripts return 0 without running it
};

// ---------------------------------------------------------------------------------------------- state
static HMODULE g_self;
static wchar_t g_root[MAX_PATH];   // folder of ScriptHookVI.dll (the game folder)
static wchar_t g_mods[MAX_PATH];   // <game>\mods
static wchar_t g_dir[MAX_PATH];    // <game>\mods\ScriptHookVI : the core's own settings, log, trace, natives.ini
static CRITICAL_SECTION g_logLock, g_scriptLock;
static FILE* g_log;

static std::vector<NativeRec> g_nat;                    // sorted by address, never resized after the scan
static std::unordered_map<u64, NativeRec*> g_byHash;
static u8 *g_codeLo, *g_codeHi, *g_base;
static volatile LONG g_ready;                           // natives found
static volatile LONG g_round;
static u8* g_relayPage; static size_t g_relayUsed;
static u8* g_retStub;

// settings (ScriptHookVI.ini)
static int cfg_trace = 1, cfg_traceReturns = 1, cfg_traceMinutes = 10, cfg_roundMs = 1000, cfg_minTickMs = 4, cfg_loadAsi = 1;
static u64 cfg_tickNative = 0;
static char cfg_language[8] = "auto";                  // auto | en | tr | de | es | ru

// tick
static NativeRec* volatile g_tickRec; static u8* volatile g_tickRelay;
static volatile DWORD g_scriptTid; static volatile LONG g_tickCount; static volatile DWORD g_lastTickAt;
static LPVOID g_mainFiber;

struct Script { HMODULE mod; void (*fn)(); LPVOID fiber; DWORD wakeAt; bool dead; };
static std::vector<Script*> g_scripts; static Script* g_cur;

typedef void (*KeyboardHandler)(DWORD, WORD, BYTE, BOOL, BOOL, BOOL, BOOL);
static std::vector<KeyboardHandler> g_keyHandlers;

// ---------------------------------------------------------------------------------------------- log
static void Log(const char* fmt, ...)
{
    EnterCriticalSection(&g_logLock);
    if (!g_log) { wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%s\\ScriptHookVI.log", g_dir); 
        WIN32_FILE_ATTRIBUTE_DATA fa; if (GetFileAttributesExW(p, GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 0x100000) DeleteFileW(p);
        g_log = _wfopen(p, L"a"); }
    if (g_log) {
        SYSTEMTIME t; GetLocalTime(&t);
        fprintf(g_log, "[%02d:%02d:%02d.%03d %lu] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentProcessId());
        va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
        fputc('\n', g_log); fflush(g_log);
    }
    LeaveCriticalSection(&g_logLock);
}

static void LoadConfig()
{
    wchar_t ini[MAX_PATH]; swprintf(ini, MAX_PATH, L"%s\\ScriptHookVI.ini", g_dir);
    if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) {
        FILE* f = _wfopen(ini, L"w");
        if (f) {
            fputs("; ScriptHookVI settings. Read at game start.\n[core]\n"
                  "; 1 = write ScriptHookVI_trace.tsv (which natives the game's scripts call, with arguments)\ntrace=1\n"
                  "; 1 = also record what each traced native returned\ntrace_returns=1\n"
                  "; how long the survey keeps running after the game starts\ntrace_minutes=60\n"
                  "; hash of the native to hook for the script tick; 0 = pick one automatically\ntick_native=0\n"
                  "; smallest gap between two script ticks, in ms\nmin_tick_ms=4\n"
                  "; 1 = load *.asi mods from this folder\nload_asi=1\n"
                  "; language of the trainer and of mods that use shviLanguage(): auto (Windows display language), en, tr, de, es, ru\nlanguage=auto\n", f);
            fclose(f);
        }
    }
    cfg_trace = GetPrivateProfileIntW(L"core", L"trace", 1, ini);
    cfg_traceReturns = GetPrivateProfileIntW(L"core", L"trace_returns", 1, ini);
    cfg_traceMinutes = GetPrivateProfileIntW(L"core", L"trace_minutes", 60, ini);
    cfg_minTickMs = GetPrivateProfileIntW(L"core", L"min_tick_ms", 4, ini);
    cfg_loadAsi = GetPrivateProfileIntW(L"core", L"load_asi", 1, ini);
    wchar_t v[64]; GetPrivateProfileStringW(L"core", L"tick_native", L"0", v, 64, ini);
    cfg_tickNative = _wcstoui64(v, nullptr, 16);
    GetPrivateProfileStringW(L"core", L"language", L"auto", v, 64, ini);
    snprintf(cfg_language, sizeof cfg_language, "%ls", v);
}

// Language for user-visible text: the ini setting, or the Windows display language when it is "auto".
// Always one of the supported codes; English when nothing else fits.
static const char* const g_languages[] = { "en", "tr", "de", "es", "ru" };
static const char* ResolveLanguage()
{
    for (auto l : g_languages) if (!_stricmp(cfg_language, l)) return l;
    switch (PRIMARYLANGID(GetUserDefaultUILanguage())) {
    case LANG_TURKISH: return "tr";
    case LANG_GERMAN:  return "de";
    case LANG_SPANISH: return "es";
    case LANG_RUSSIAN: return "ru";
    default:           return "en";
    }
}

// ---------------------------------------------------------------------------------------------- finding the game
static bool Readable(DWORD prot) { return !(prot & (PAGE_NOACCESS | PAGE_GUARD)) && (prot & 0xFF) != 0; }
static bool Executable(DWORD prot) { return (prot & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0; }

static size_t ScanGuarded(u8* lo, u8* hi, std::vector<ScanHit>& hits)
{
    __try { ShviScanNatives(lo, hi, hits); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return hits.size();
}

// Scans one executable range; adopts it as the game's code if it holds native handlers.
static bool AdoptRange(u8* lo, u8* hi, void* base)
{
    std::vector<ScanHit> hits;
    if (ScanGuarded(lo, hi, hits) < 1000) return false;
    for (int tries = 0; tries < 20; ++tries) {                              // scan again: the code may still be loading
        Sleep(1000);
        std::vector<ScanHit> again;
        size_t n = ScanGuarded(lo, hi, again);
        if (n == hits.size()) break;
        hits.swap(again);
    }
    if (hits.size() < 1000) return false;
    std::sort(hits.begin(), hits.end(), [](const ScanHit& a, const ScanHit& b) { return a.start < b.start; });
    g_nat.reserve(hits.size());
    u8* prev = nullptr;
    for (auto& h : hits) {
        if (h.start == prev) continue; prev = h.start;
        NativeRec r; memset(&r, 0, sizeof r);
        r.hash = h.hash; r.addr = h.start; r.orig = *h.start; r.prologue = h.prologue; r.padded = h.start[-1] == 0xCC;
        r.lastRound = -1;
        g_nat.push_back(r);
    }
    for (auto& r : g_nat) g_byHash[r.hash] = &r;
    g_codeLo = lo; g_codeHi = hi; g_base = (u8*)base;
    Log("game code found: %p..%p (%zu MB), image base %p, %zu native handlers", lo, hi, (size_t)(hi - lo) >> 20, base, g_nat.size());
    return true;
}

// The host maps the title as a module named <host>-image-<id>.dll (darner-image-..., larp-image-...); the
// title's is the one with ~95 MB of code.
// Cheap: only the module list is read, no memory is scanned until the right module is there.
static bool FindGameModule()
{
    static HMODULE mods[2048]; DWORD need = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return false;
    DWORD n = need / sizeof(HMODULE); if (n > 2048) n = 2048;
    for (DWORD i = 0; i < n; ++i) {
        wchar_t name[MAX_PATH];
        if (!K32GetModuleBaseNameW(GetCurrentProcess(), mods[i], name, MAX_PATH)) continue;
        // VI-MP: VI-SP (a larp fork) maps the title as vi-sp-image-<id>.dll.
        if (_wcsnicmp(name, L"darner-image-", 13) && _wcsnicmp(name, L"larp-image-", 11) && _wcsnicmp(name, L"vi-sp-image-", 12)) continue;
        u8* base = (u8*)mods[i];
        __try {
            IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage < 0x4000000) continue;
            IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
            for (int k = 0; k < nt->FileHeader.NumberOfSections; ++k) {
                if (!(sec[k].Characteristics & IMAGE_SCN_MEM_EXECUTE) || sec[k].Misc.VirtualSize < 0x2000000) continue;
                u8* lo = base + sec[k].VirtualAddress;
                Log("title module %ls at %p, code section %.8s (%u MB)", name, base, sec[k].Name, sec[k].Misc.VirtualSize >> 20);
                if (AdoptRange(lo, lo + sec[k].Misc.VirtualSize, base)) return true;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return false;
}

// Fallback when no such module shows up: look through large executable ranges that are not Windows' own.
static bool FindGameByScan()
{
    SYSTEM_INFO si; GetSystemInfo(&si);
    u8* p = (u8*)si.lpMinimumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    while (p < (u8*)si.lpMaximumApplicationAddress && VirtualQuery(p, &mbi, sizeof mbi)) {
        u8* lo = (u8*)mbi.BaseAddress; u8* hi = lo + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && mbi.Type != MEM_IMAGE && Executable(mbi.Protect) && Readable(mbi.Protect)) {
            void* alloc = mbi.AllocationBase;
            MEMORY_BASIC_INFORMATION n;
            while (VirtualQuery(hi, &n, sizeof n) && n.State == MEM_COMMIT && Executable(n.Protect) && Readable(n.Protect) && n.AllocationBase == alloc)
                hi = (u8*)n.BaseAddress + n.RegionSize;
            if ((size_t)(hi - lo) >= 0x2000000 && AdoptRange(lo, hi, alloc)) return true;
        }
        p = hi > p ? hi : p + 0x1000;
    }
    return false;
}

static NativeRec* FindByAddr(u8* a)
{
    size_t lo = 0, hi = g_nat.size();
    while (lo < hi) { size_t m = (lo + hi) / 2; if (g_nat[m].addr < a) lo = m + 1; else hi = m; }
    return (lo < g_nat.size() && g_nat[lo].addr == a) ? &g_nat[lo] : nullptr;
}

// ---------------------------------------------------------------------------------------------- code patching
static bool WriteCode(u8* at, const void* bytes, size_t n)
{
    DWORD old;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old) && !VirtualProtect(at, n, PAGE_EXECUTE_WRITECOPY, &old)) return false;
    memcpy(at, bytes, n);
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return true;
}

static bool PokeDirect(u8* at, u8 v) { __try { *at = v; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
static bool PokeByte(u8* at, u8 v)
{
    if (!PokeDirect(at, v) && !WriteCode(at, &v, 1)) return false;
    FlushInstructionCache(GetCurrentProcess(), at, 1);
    return true;
}

// A page within +-2 GB of the game's code for relays (5-byte jumps reach it).
static bool AllocRelayPage()
{
    if (g_relayPage) return true;
    SYSTEM_INFO si; GetSystemInfo(&si);
    uintptr_t gran = si.dwAllocationGranularity;
    uintptr_t after = ((uintptr_t)g_codeHi + gran - 1) & ~(gran - 1);
    for (int pass = 0; pass < 2 && !g_relayPage; ++pass) {
        MEMORY_BASIC_INFORMATION mbi;
        uintptr_t p = pass == 0 ? after : ((uintptr_t)g_codeLo & ~(gran - 1)) - gran;
        for (int i = 0; i < 20000; ++i) {
            if ((pass == 0 ? p - (uintptr_t)g_codeLo : (uintptr_t)g_codeHi - p) > 0x70000000) break;
            if (VirtualQuery((void*)p, &mbi, sizeof mbi) && mbi.State == MEM_FREE && mbi.RegionSize >= gran) {
                g_relayPage = (u8*)VirtualAlloc((void*)p, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
                if (g_relayPage) break;
            }
            p = pass == 0 ? p + gran : p - gran;
        }
    }
    if (!g_relayPage) { Log("ERROR: no free memory near the game's code for relays"); return false; }
    Log("relay page at %p", g_relayPage);
    return true;
}
static u8* RelayAlloc(size_t n) { u8* r = g_relayPage + g_relayUsed; g_relayUsed += (n + 15) & ~(size_t)15; return g_relayUsed <= 0x10000 ? r : nullptr; }

// ---------------------------------------------------------------------------------------------- survey (trace)
struct RetFrame { NativeRec* rec; NativeCtx* ctx; u64 orig; u64* slot; int sample; int event; };
// Chronological record of the calls to natives that are called only now and then (the interesting ones:
// "the player picked up a weapon", "the wanted level changed"), with arguments and results.
struct Event { DWORD ms; NativeRec* rec; int32_t argc; u64 a[24]; u64 r[4]; LONG haveRet; };
static const int EVENTS = 32768;
static Event* g_events; static volatile LONG g_eventCount; static DWORD g_startMs;
struct RetStack { int n; RetFrame f[32]; };
static DWORD g_tls = TLS_OUT_OF_INDEXES;

// A native's context without its return block (ret null, common at return) is skipped, not read: a caught
// read of address 0 is still an exception, and VI-SP logs every one (it filled VI-MP.log by the hundred thousand).
static void CopyQwords(u64* dst, const u64* src, int n)
{
    if (!dst || (u64)src < 0x10000) return;
    __try { for (int i = 0; i < n; ++i) dst[i] = src[i]; } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Called by the return stub with the stack pointer it was entered with. Returns the real return address.
static u64 OnNativeReturn(u64 rsp)
{
    RetStack* st = (RetStack*)TlsGetValue(g_tls);
    while (st && st->n > 0) {
        RetFrame& f = st->f[--st->n];
        if ((u64)(f.slot + 1) == rsp) {
            if (!f.rec->haveRet[f.sample]) { CopyQwords(f.rec->r[f.sample], f.ctx->ret, 4); f.rec->haveRet[f.sample] = 1; }
            if (f.event >= 0) { CopyQwords(g_events[f.event].r, f.ctx->ret, 4); g_events[f.event].haveRet = 1; }
            return f.orig;
        }
    }
    Log("FATAL: return stub entered without a matching frame (rsp %llx)", rsp);
    TerminateProcess(GetCurrentProcess(), 0xDEAD);
    return 0;
}

static LONG CALLBACK Veh(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_BREAKPOINT) return EXCEPTION_CONTINUE_SEARCH;
    u8* a = (u8*)ep->ExceptionRecord->ExceptionAddress;
    if (a < g_codeLo || a >= g_codeHi) return EXCEPTION_CONTINUE_SEARCH;
    NativeRec* r = FindByAddr(a);
    if (!r) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = ep->ContextRecord;
    if (r == g_tickRec && g_tickRelay) { c->Rip = (u64)g_tickRelay; return EXCEPTION_CONTINUE_EXECUTION; }   // detour being (un)installed
    if (r->hookRelay) { c->Rip = (u64)r->hookRelay; return EXCEPTION_CONTINUE_EXECUTION; }                   // block hook being installed
    if (InterlockedExchange(&r->armed, 0)) {
        PokeByte(a, r->orig);
        LONG round = g_round;
        if (InterlockedExchange(&r->lastRound, round) != round) {
            InterlockedIncrement(&r->rounds);
            int s = r->samples == 0 ? 0 : 1;                               // first call, and the latest one
            NativeCtx* ctx = (NativeCtx*)c->Rcx;
            r->tid = GetCurrentThreadId();
            __try {
                r->caller = *(u64*)c->Rsp;
                r->argc[s] = ctx->argc;
                if ((u64)ctx->args >= 0x10000) for (int i = 0; i < 6; ++i) r->a[s][i] = ctx->args[i];
            } __except (EXCEPTION_EXECUTE_HANDLER) { r->argc[s] = -999; }
            InterlockedIncrement(&r->samples);
            int ev = -1;
            if (g_events && r->rounds <= 30 && r->argc[s] != -999) {         // rare enough to be worth a line each time
                LONG n = InterlockedIncrement(&g_eventCount) - 1;
                if (n < EVENTS) {
                    ev = n; Event& e = g_events[n];
                    e.ms = GetTickCount() - g_startMs; e.rec = r; e.argc = ctx->argc; e.haveRet = 0;
                    int na = ctx->argc < 0 ? 0 : (ctx->argc > 24 ? 24 : ctx->argc);
                    CopyQwords(e.a, ctx->args, na);
                }
            }
            if (cfg_traceReturns && cfg_trace && r->argc[s] != -999) {
                RetStack* st = (RetStack*)TlsGetValue(g_tls);
                if (!st) { st = (RetStack*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(RetStack)); TlsSetValue(g_tls, st); }
                if (st && st->n < 32) {
                    r->haveRet[s] = 0;
                    RetFrame& f = st->f[st->n++];
                    f.rec = r; f.ctx = ctx; f.slot = (u64*)c->Rsp; f.orig = *f.slot; f.sample = s; f.event = ev;
                    *f.slot = (u64)g_retStub;
                }
            }
        }
    }
    c->Rip = (u64)a;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void BuildRetStub()
{
    static const u8 code[32] = {
        0x50,                               //  0 push rax
        0x48, 0x8D, 0x4C, 0x24, 0x08,       //  1 lea  rcx, [rsp+8]      (stack pointer on entry)
        0x48, 0x83, 0xEC, 0x28,             //  6 sub  rsp, 28h
        0xFF, 0x15, 0x10, 0x00, 0x00, 0x00, // 10 call [rip+16]          -> pointer at 32: OnNativeReturn
        0x48, 0x83, 0xC4, 0x28,             // 16 add  rsp, 28h
        0x49, 0x89, 0xC3,                   // 20 mov  r11, rax
        0x58,                               // 23 pop  rax
        0x41, 0xFF, 0xE3,                   // 24 jmp  r11
        0xCC, 0xCC, 0xCC, 0xCC, 0xCC };     // 27 pad
    u8* s = RelayAlloc(48);
    memcpy(s, code, sizeof code);
    u64 fn = (u64)&OnNativeReturn; memcpy(s + 32, &fn, 8);
    FlushInstructionCache(GetCurrentProcess(), s, 48);
    g_retStub = s;
}

static void ArmAll()
{
    static bool first = true;
    if (first) {
        DWORD old;
        bool ok = VirtualProtect(g_codeLo, g_codeHi - g_codeLo, PAGE_EXECUTE_READWRITE, &old) || VirtualProtect(g_codeLo, g_codeHi - g_codeLo, PAGE_EXECUTE_WRITECOPY, &old);
        Log(ok ? "game code made writable in one step (was protection %lx)" : "game code could not be made writable in one step (error %lu); patching byte by byte", ok ? old : GetLastError());
    }
    int n = 0, failed = 0;
    NativeRec* tick = g_tickRec;
    for (auto& r : g_nat) {
        if (!r.padded || &r == tick || r.hookRelay) continue;             // only starts we are certain about
        if (InterlockedExchange(&r.armed, 1)) continue;                    // still armed from the last round
        if (PokeByte(r.addr, 0xCC)) ++n; else { r.armed = 0; ++failed; }
    }
    if (first) { Log("survey armed on %d handlers (%d could not be written)", n, failed); first = false; }
}

static void DisarmAll()
{
    for (auto& r : g_nat) if (!r.hookRelay && InterlockedExchange(&r.armed, 0)) PokeByte(r.addr, r.orig);
}

static void DumpTrace(int rounds)
{
    wchar_t p[MAX_PATH], tmp[MAX_PATH];
    swprintf(p, MAX_PATH, L"%s\\ScriptHookVI_trace.tsv", g_dir); swprintf(tmp, MAX_PATH, L"%s\\ScriptHookVI_trace.tmp", g_dir);
    FILE* f = _wfopen(tmp, L"w"); if (!f) return;
    fprintf(f, "# rounds=%d (one round = %d ms). rounds_hit = in how many rounds the game called it. s0 = first call seen, s1 = latest.\n", rounds, cfg_roundMs);
    fprintf(f, "hash\trva\trounds_hit\tthread\tcaller_rva\targc0\targs0\tret0\targc1\targs1\tret1\n");
    for (auto& r : g_nat) {
        if (!r.rounds) continue;
        fprintf(f, "%016llX\t%llx\t%ld\t%lu\t%llx", r.hash, (u64)(r.addr - g_base), r.rounds, r.tid, r.caller - (u64)g_base);
        for (int s = 0; s < 2; ++s) {
            if (s == 1 && r.samples < 2) { fprintf(f, "\t\t\t"); continue; }
            fprintf(f, "\t%d\t", r.argc[s]);
            int n = r.argc[s] < 0 ? 0 : (r.argc[s] > 6 ? 6 : r.argc[s]);
            for (int i = 0; i < n; ++i) fprintf(f, "%s%llx", i ? "," : "", r.a[s][i]);
            fprintf(f, "\t");
            if (r.haveRet[s]) fprintf(f, "%llx,%llx,%llx,%llx", r.r[s][0], r.r[s][1], r.r[s][2], r.r[s][3]);
        }
        fputc('\n', f);
    }
    fclose(f);
    MoveFileExW(tmp, p, MOVEFILE_REPLACE_EXISTING);

    static LONG written = 0;                                                // events: append what is new
    LONG have = g_eventCount; if (have > EVENTS) have = EVENTS;
    if (g_events && have > written) {
        swprintf(p, MAX_PATH, L"%s\\ScriptHookVI_events.tsv", g_dir);
        FILE* e = _wfopen(p, written ? L"a" : L"w");
        if (e) {
            if (!written) fprintf(e, "seconds\thash\trva\targc\targs\tret\n");
            for (LONG i = written; i < have; ++i) {
                Event& v = g_events[i];
                if (!v.rec) { fprintf(e, "%.1f\tMARK\t%llu\t\t\t\n", v.ms / 1000.0, v.a[0]); continue; }
                fprintf(e, "%.1f\t%016llX\t%llx\t%d\t", v.ms / 1000.0, v.rec->hash, (u64)(v.rec->addr - g_base), v.argc);
                int na = v.argc < 0 ? 0 : (v.argc > 24 ? 24 : v.argc);
                for (int k = 0; k < na; ++k) fprintf(e, "%s%llx", k ? "," : "", v.a[k]);
                fprintf(e, "\t");
                if (v.haveRet) fprintf(e, "%llx,%llx,%llx,%llx", v.r[0], v.r[1], v.r[2], v.r[3]);
                fputc('\n', e);
            }
            fclose(e); written = have;
        }
    }
}

// ---------------------------------------------------------------------------------------------- tick
// Says where a mod's script died: the faulting address (as an rva when it is inside the game) and the
// first return addresses on the stack that point into the game.
static int CrashFilter(EXCEPTION_POINTERS* x)
{
    u64 ip = (u64)x->ExceptionRecord->ExceptionAddress, sp = x->ContextRecord->Rsp, gb = (u64)g_base, ge = (u64)g_codeHi;
    bool in = ip >= gb && ip < ge;
    Log("crash: code %08lx at %s%llx, access %llx", x->ExceptionRecord->ExceptionCode, in ? "game+" : "", in ? ip - gb : ip,
        x->ExceptionRecord->NumberParameters > 1 ? x->ExceptionRecord->ExceptionInformation[1] : 0);
    char line[400]; int n = 0, found = 0;
    __try {
        for (int i = 0; i < 400 && found < 12; ++i) {
            u64 v = ((u64*)sp)[i];
            if (v >= gb && v < ge) { n += sprintf(line + n, " %llx", v - gb); ++found; }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (found) Log("crash: game addresses on stack:%s", line);
    return EXCEPTION_EXECUTE_HANDLER;
}
static void CALLBACK FiberProc(void* param)
{
    Script* s = (Script*)param;
    __try { s->fn(); }
    __except (CrashFilter(GetExceptionInformation())) { Log("script %p crashed (exception %08lx); it is stopped", s->fn, GetExceptionCode()); }
    s->dead = true;
    for (;;) SwitchToFiber(g_mainFiber);
}

static void RunScripts()
{
    EnterCriticalSection(&g_scriptLock);
    std::vector<Script*> list = g_scripts;
    LeaveCriticalSection(&g_scriptLock);
    DWORD now = GetTickCount();
    for (Script* s : list) {
        if (s->dead) continue;
        if (!s->fiber) s->fiber = CreateFiber(0x80000, FiberProc, s);
        if (!s->fiber || (LONG)(now - s->wakeAt) < 0) continue;
        g_cur = s; SwitchToFiber(s->fiber); g_cur = nullptr;
    }
}

// Entered from the relay at the start of the hooked native, on whatever thread called it. The game runs
// its scripts on a pool of threads, so the mods are not pinned to one: whichever thread gets here first
// runs them (one thread at a time), and a script's fiber simply continues on the next caller's thread.
static volatile LONG g_tickLock;
static void OnTick()
{
    if (GetTickCount() - g_lastTickAt < (DWORD)cfg_minTickMs) return;
    if (InterlockedCompareExchange(&g_tickLock, 1, 0) != 0) return;         // busy, or a native called by a mod itself
    g_scriptTid = GetCurrentThreadId();
    g_mainFiber = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(nullptr);
    if (g_mainFiber) RunScripts();
    g_lastTickAt = GetTickCount();
    InterlockedIncrement(&g_tickCount);
    InterlockedExchange(&g_tickLock, 0);
}

static bool InstallTick(NativeRec* r, DWORD tid)
{
    if (r->prologue < 5) return false;
    // whole prologue instructions covering at least 5 bytes
    u8 code[16]; memcpy(code, r->addr, sizeof code); code[0] = r->orig;   // the survey's int3 may be on the first byte
    size_t n = 0; while (n < 5) { size_t l = ShviPrologueInsn(code + n); if (!l || n + l > sizeof code) return false; n += l; }
    u8* relay = RelayAlloc(64); if (!relay) return false;
    u8* p = relay;
    static const u8 pre[] = { 0x51, 0x48, 0x83, 0xEC, 0x20, 0xFF, 0x15, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xC4, 0x20, 0x59 };
    memcpy(p, pre, sizeof pre);                              // push rcx; sub rsp,20h; call [rip+X]; add rsp,20h; pop rcx
    p += sizeof pre;
    memcpy(p, r->addr, n); p[0] = r->orig; p += n;           // the displaced prologue (its first byte may be the survey's int3)
    *p++ = 0xFF; *p++ = 0x25; *(int32_t*)p = 0; p += 4;      // jmp [rip+0]
    *(u64*)p = (u64)(r->addr + n); p += 8;
    u64 fn = (u64)&OnTick; memcpy(p, &fn, 8);
    *(int32_t*)(relay + 7) = (int32_t)(p - (relay + 11));    // X for the call
    FlushInstructionCache(GetCurrentProcess(), relay, 64);

    if (InterlockedExchange(&r->armed, 0)) WriteCode(r->addr, &r->orig, 1);
    g_scriptTid = tid; g_tickRelay = relay; g_tickRec = r;
    // hot patch: int3 first (the vectored handler sends callers to the relay), then the tail, then the jmp opcode
    u8 jmp[5] = { 0xE9 }; *(int32_t*)(jmp + 1) = (int32_t)(relay - (r->addr + 5));
    static const u8 cc = 0xCC;
    if (!WriteCode(r->addr, &cc, 1)) { g_tickRec = nullptr; return false; }
    Sleep(30);
    WriteCode(r->addr + 1, jmp + 1, 4);
    WriteCode(r->addr, jmp, 1);
    Log("tick hook installed on native %016llX (rva %llx), script thread %lu", r->hash, (u64)(r->addr - g_base), tid);
    return true;
}

static void RemoveTick()
{
    NativeRec* r = g_tickRec; if (!r) return;
    static const u8 cc = 0xCC;
    u8 orig[8]; memcpy(orig, g_tickRelay + 16, 5);           // displaced bytes live in the relay
    WriteCode(r->addr, &cc, 1);
    Sleep(30);
    WriteCode(r->addr + 1, orig + 1, 4);
    WriteCode(r->addr, orig, 1);
    Sleep(30);
    g_tickRec = nullptr;
    Log("tick hook removed from native %016llX", r->hash);
}

// The game runs its scripts on several threads. The tick goes on a native that some thread calls in
// (nearly) every round - PLAYER_PED_ID when it is being called, otherwise the most regular one - and the
// mods are pinned to the thread that calls it.
static bool ChooseTick(int activeRounds)
{
    if (cfg_tickNative) {
        auto it = g_byHash.find(cfg_tickNative);
        if (it == g_byHash.end() || !it->second->tid) return false;
        return InstallTick(it->second, it->second->tid);
    }
    NativeRec* pick = nullptr;
    auto usable = [](NativeRec& r) { return r.prologue >= 5 && r.padded && r.rounds >= 6 && g_round - r.lastRound <= 1; };
    auto pp = g_byHash.find(0x6471F11FF69D8A77ull);                         // PLAYER_PED_ID
    if (pp != g_byHash.end() && usable(*pp->second)) pick = pp->second;
    if (!pick) for (auto& r : g_nat) if (usable(r) && (!pick || r.rounds > pick->rounds)) pick = &r;
    if (!pick) return false;
    Log("survey: tick candidate %016llX, called in %ld rounds (of %d with script activity), thread %lu", pick->hash, pick->rounds, activeRounds, pick->tid);
    return InstallTick(pick, pick->tid);
}

// ---------------------------------------------------------------------------------------------- threads
// Mods live in <game>\mods\<ModName>\ : every .asi directly inside a mod's folder is loaded, and the mod keeps
// its own settings and logs there. Removing a mod = deleting its folder; a folder whose name starts with
// '_' or '.' is skipped (a quick way to switch a mod off). Loose .asi files are refused on purpose.
static void LoadAsiMods()
{
    wchar_t pat[MAX_PATH]; WIN32_FIND_DATAW fd;
    swprintf(pat, MAX_PATH, L"%s\\*.asi", g_root);
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) { do Log("NOT loaded: %ls lies loose in the game folder; put it in mods\\<ModName>\\", fd.cFileName); while (FindNextFileW(h, &fd)); FindClose(h); }
    swprintf(pat, MAX_PATH, L"%s\\*", g_mods);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    int mods = 0, loaded = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            size_t l = wcslen(fd.cFileName);
            if (l > 4 && !_wcsicmp(fd.cFileName + l - 4, L".asi")) Log("NOT loaded: %ls lies loose in mods\\; put it in mods\\<ModName>\\", fd.cFileName);
            continue;
        }
        if (fd.cFileName[0] == L'.' || !_wcsicmp(fd.cFileName, L"ScriptHookVI")) continue;
        if (fd.cFileName[0] == L'_') { Log("mod %ls: switched off (folder name starts with _)", fd.cFileName); continue; }
        wchar_t dir[MAX_PATH], pat2[MAX_PATH]; swprintf(dir, MAX_PATH, L"%s\\%s", g_mods, fd.cFileName);
        swprintf(pat2, MAX_PATH, L"%s\\*.asi", dir);
        WIN32_FIND_DATAW f2; HANDLE h2 = FindFirstFileW(pat2, &f2);
        if (h2 == INVALID_HANDLE_VALUE) { Log("mod %ls: no .asi in its folder, nothing loaded", fd.cFileName); continue; }
        ++mods;
        do {
            wchar_t full[MAX_PATH]; swprintf(full, MAX_PATH, L"%s\\%s", dir, f2.cFileName);
            HMODULE m = LoadLibraryExW(full, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            if (m) { ++loaded; Log("mod %ls: loaded %ls", fd.cFileName, f2.cFileName); }
            else Log("mod %ls: FAILED to load %ls (error %lu)", fd.cFileName, f2.cFileName, GetLastError());
        } while (FindNextFileW(h2, &f2));
        FindClose(h2);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    Log("mods: %d folder(s), %d file(s) loaded", mods, loaded);
}

static DWORD WINAPI KeyThread(void*)
{
    bool down[256] = {};
    DWORD pid = GetCurrentProcessId();
    for (;;) {
        Sleep(8);
        if (g_keyHandlers.empty()) continue;
        DWORD wp = 0; GetWindowThreadProcessId(GetForegroundWindow(), &wp);
        bool focus = wp == pid;
        BOOL alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
        for (int vk = 1; vk < 256; ++vk) {
            bool d = focus && (GetAsyncKeyState(vk) & 0x8000);
            if (d == down[vk]) continue;
            EnterCriticalSection(&g_scriptLock);
            std::vector<KeyboardHandler> hs = g_keyHandlers;
            LeaveCriticalSection(&g_scriptLock);
            for (auto h : hs) h((DWORD)vk, 1, 0, FALSE, alt, down[vk], !d);
            down[vk] = d;
        }
    }
}

static DWORD WINAPI Worker(void*)
{
    Log("ScriptHookVI %s starting in process %lu", SHVI_VERSION, GetCurrentProcessId());
    LoadConfig();
    // 1. wait for the title's code
    Sleep(5000);                                                            // stay out of the way while darner starts up
    for (int i = 0;; ++i) {
        if (FindGameModule()) break;
        if ((i >= 120 || GetEnvironmentVariableW(L"SHVI_TEST", nullptr, 0)) && i % 30 == 0 && FindGameByScan()) break;             // after 2 minutes, a slow look every 30 s
        if (i == 600) { Log("no game code after 10 minutes; this process is not running the game. Idle."); return 0; }
        Sleep(1000);
    }
    if (!AllocRelayPage()) return 0;
    BuildRetStub();
    g_tls = TlsAlloc();
    g_startMs = GetTickCount();
    if (cfg_trace) g_events = (Event*)VirtualAlloc(nullptr, sizeof(Event) * EVENTS, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    AddVectoredExceptionHandler(1, Veh);
    InterlockedExchange(&g_ready, 1);
    CreateThread(nullptr, 0, KeyThread, nullptr, 0, nullptr);
    if (cfg_loadAsi) LoadAsiMods();

    // 2./3. survey rounds; choose the tick; keep an eye on it
    DWORD start = GetTickCount(); int rounds = 0, activeRounds = 0; LONG lastTicks = 0; DWORD lastTickSeen = GetTickCount();
    bool surveying = true;
    for (;;) {
        if (surveying) { InterlockedIncrement(&g_round); ArmAll(); }
        Sleep(cfg_roundMs);
        ++rounds;
        if (surveying) {
            int called = 0; for (auto& r : g_nat) if (r.lastRound == g_round) ++called;
            if (called) ++activeRounds;
            if (rounds % 10 == 0) {
                int total = 0; for (auto& r : g_nat) if (r.rounds) ++total;
                Log("survey round %d: %d natives called this round, %d seen so far, ticks %ld", rounds, called, total, g_tickCount);
                if (cfg_trace) DumpTrace(rounds);
            }
            if (!g_tickRec && activeRounds >= 8 && called >= 20) ChooseTick(activeRounds);
        }
        // watchdog: the hooked native stopped being called (it belonged to a loading screen, say)
        LONG t = g_tickCount;
        if (t != lastTicks) { lastTicks = t; lastTickSeen = GetTickCount(); }
        else if (g_tickRec && !cfg_tickNative && GetTickCount() - lastTickSeen > 15000) {
            Log("no tick for 15 s; choosing another native");
            RemoveTick(); activeRounds = 0; lastTickSeen = GetTickCount();
            if (!surveying) { surveying = true; start = GetTickCount(); }
        }
        if (surveying && g_tickRec && GetTickCount() - start > (DWORD)cfg_traceMinutes * 60000 && GetTickCount() - lastTickSeen < 3000) {
            surveying = false; DisarmAll();
            if (cfg_trace) DumpTrace(rounds);
            Log("survey finished after %d rounds", rounds);
        }
    }
}

// ---------------------------------------------------------------------------------------------- exported API
// Same shape as ScriptHookV's so existing mod code ports with little change.
EXPORT void scriptRegister(HMODULE module, void (*LP_SCRIPT_MAIN)())
{
    Script* s = new Script{ module, LP_SCRIPT_MAIN, nullptr, 0, false };
    EnterCriticalSection(&g_scriptLock); g_scripts.push_back(s); LeaveCriticalSection(&g_scriptLock);
    Log("script registered: module %p main %p", module, LP_SCRIPT_MAIN);
}
EXPORT void scriptRegisterAdditionalThread(HMODULE module, void (*LP_SCRIPT_MAIN)()) { scriptRegister(module, LP_SCRIPT_MAIN); }
EXPORT void scriptUnregister(HMODULE module)
{
    EnterCriticalSection(&g_scriptLock);
    for (Script* s : g_scripts) if (s->mod == module) s->dead = true;
    LeaveCriticalSection(&g_scriptLock);
}
EXPORT void scriptWait(DWORD time)
{
    if (g_cur && GetCurrentThreadId() == g_scriptTid && GetCurrentFiber() == g_cur->fiber) {
        g_cur->wakeAt = GetTickCount() + time;
        SwitchToFiber(g_mainFiber);
    } else Sleep(time);
}

alignas(32) static thread_local u64 t_args[32]; alignas(32) static thread_local u64 t_ret[8]; static thread_local int t_argc; static thread_local u64 t_hash;
static thread_local int t_modCall;   // a mod's nativeCall is running on this thread (never blocked)

EXPORT void nativeInit(UINT64 hash) { t_hash = hash; t_argc = 0; }
EXPORT void nativePush64(UINT64 val) { if (t_argc < 32) t_args[t_argc++] = val; }

static bool CallGuarded(NativeHandler fn, NativeCtx* ctx)
{
    __try { fn(ctx); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
EXPORT PUINT64 nativeCall()
{
    memset(t_ret, 0, sizeof t_ret);
    auto it = g_byHash.find(t_hash);
    if (!g_ready || it == g_byHash.end()) { Log("nativeCall: unknown native %016llX", t_hash); return t_ret; }
    NativeCtx ctx; memset(&ctx, 0, sizeof ctx);
    ctx.args = t_args; ctx.ret = t_ret; ctx.argc = t_argc;
    ++t_modCall;
    if (!CallGuarded((NativeHandler)it->second->addr, &ctx)) Log("nativeCall: native %016llX raised an exception (argc %d)", t_hash, t_argc);
    --t_modCall;
    return t_ret;
}
EXPORT UINT64* getGlobalPtr(int) { return nullptr; }             // script globals are not located yet
EXPORT int getGameVersion() { return 1021; }                       // retail 1.0.2.1
EXPORT void keyboardHandlerRegister(KeyboardHandler h) { EnterCriticalSection(&g_scriptLock); g_keyHandlers.push_back(h); LeaveCriticalSection(&g_scriptLock); }
EXPORT void keyboardHandlerUnregister(KeyboardHandler h)
{
    EnterCriticalSection(&g_scriptLock);
    g_keyHandlers.erase(std::remove(g_keyHandlers.begin(), g_keyHandlers.end(), h), g_keyHandlers.end());
    LeaveCriticalSection(&g_scriptLock);
}

// ScriptHookVI extras
struct ShviStatus { int size; int ready; int natives; int nativesSeen; int ticks; unsigned scriptThread; UINT64 tickNative; UINT64 gameBase; };
EXPORT int shviNativeExists(UINT64 hash) { return g_ready && g_byHash.count(hash) ? 1 : 0; }
// Offset of a native's handler from the game image's base (0 if unknown): lets a mod check the game build.
EXPORT UINT64 shviNativeRva(UINT64 hash) { if (!g_ready) return 0; auto it = g_byHash.find(hash); return it == g_byHash.end() ? 0 : (UINT64)((u8*)it->second->addr - g_base); }
EXPORT void shviGetStatus(ShviStatus* s)
{
    if (!s || s->size < (int)sizeof(ShviStatus)) return;
    s->ready = g_ready; s->natives = (int)g_nat.size(); s->ticks = g_tickCount; s->scriptThread = g_scriptTid;
    NativeRec* t = g_tickRec; s->tickNative = t ? t->hash : 0; s->gameBase = (UINT64)g_base;
    int seen = 0; if (g_ready) for (auto& r : g_nat) if (r.rounds) ++seen; s->nativesSeen = seen;
}
// Natives identified so far (from the trace and the handlers' code). natives.ini can override or add.
static const struct { const char* name; UINT64 hash; } g_known[] = {
    { "PLAYER_PED_ID",             0x6471F11FF69D8A77ull },   // () -> Entity
    { "GET_ENTITY_COORDS",         0x6C660BB25792A0F9ull },   // (Entity, bool) -> Vector3
    { "SET_ENTITY_COORDS",         0xA3DF0FC3F6E71CA9ull },   // (Entity, Vector3, float, bool, bool, float)
    { "SET_ENTITY_COORDS_NO_OFFSET", 0x53E25C7ADC65CCAEull }, // (Entity, Vector3, bool, bool, int, float)
    { "GET_ENTITY_HEADING",        0x91D0AAF83DCF226Aull },   // (Entity) -> float
    { "GET_ENTITY_HEALTH",         0x158C3F087DC97878ull },   // (Entity) -> int
    { "GET_ENTITY_MAX_HEALTH",     0x2DAD857725B788D7ull },   // (Entity) -> int        (candidate)
    { "SET_ENTITY_HEALTH",         0x742054EA53D89812ull },   // (Entity, int, Entity instigator, bool, int)
    { "GET_PED_WANTED_LEVEL",      0xF6740262543ACD06ull },   // (Entity ped) -> int      (name is ours; GTA VI keeps the wanted level per ped)
    { "SET_PED_WANTED_LEVEL",      0x88C97E5E37D82C5Full },   // (Entity ped, int level); level 0 clears the wanted state
    { "CLEAR_PED_WANTED_LEVEL",    0x6D738559B1B46693ull },   // (Entity ped) - misnamed: tested in game, does not clear the stars
    { "GET_VEHICLE_MODEL_FROM_SPEC", 0xA81D93C14400F82Aull }, // (Hash spec) -> Hash model          (name is ours)
    { "GET_VEHICLE_SPEC",          0xDE8970004F3DF5DEull },   // (Entity vehicle) -> Hash spec       (name is ours)
    { "GET_WEAPONTYPE_GROUP",      0xAE6600DA1235EB35ull },   // (Hash weapon) -> Hash group
    { "GET_CLOCK_DAY_OF_MONTH",    0x3ABB7F5A20D02869ull },
    { "GET_CLOCK_DAY_OF_WEEK",     0x804CFF89B22FD2B3ull },
    { "GET_CLOCK_HOURS",           0x3D4E6E6637D30DF7ull },
    { "GET_CLOCK_MINUTES",         0x47DC2440B1E9DDCEull },
    { "GET_CLOCK_MONTH",           0x86154E53D2BB1703ull },
    { "GET_CLOCK_SECONDS",         0x9D4A0F7F49EFE541ull },
    { "GET_CLOCK_YEAR",            0x73B5B7451EC9235Dull },
};

// Shared name -> hash table for all mods: mods\ScriptHookVI\natives.ini, [natives] NAME=HASH (hex). 0 = not known yet.
EXPORT UINT64 shviNativeByName(const char* name)
{
    if (!name || !*name) return 0;
    wchar_t ini[MAX_PATH], key[128], val[64];
    swprintf(ini, MAX_PATH, L"%s\\natives.ini", g_dir); swprintf(key, 128, L"%hs", name);
    GetPrivateProfileStringW(L"natives", key, L"", val, 64, ini);
    UINT64 h = _wcstoui64(val, nullptr, 16);
    if (!h) {
        for (auto& k : g_known) if (!strcmp(k.name, name)) { h = k.hash; break; }
        swprintf(val, 64, L"%016llX", h);
        WritePrivateProfileStringW(L"natives", key, h ? val : L"0", ini);     // keep the file a complete, readable list
    }
    return h && g_ready && g_byHash.count(h) ? h : 0;
}
EXPORT const wchar_t* shviModsDir() { return g_mods; }
EXPORT void shviLog(const char* text) { Log("[mod] %s", text ? text : ""); }
// Puts a numbered marker in ScriptHookVI_events.tsv ("the thing I am interested in happened now").
EXPORT void shviMark(int number)
{
    Log("[mark] %d", number);
    if (!g_events) return;
    LONG n = InterlockedIncrement(&g_eventCount) - 1;
    if (n >= EVENTS) return;
    Event& e = g_events[n]; e.ms = GetTickCount() - g_startMs; e.rec = nullptr; e.argc = 0; e.a[0] = (u64)number; e.haveRet = 0;
}
EXPORT const char* shviVersion() { return SHVI_VERSION; }
// Two-letter code of the language the user picked (language= in ScriptHookVI.ini; auto = Windows display language).
EXPORT const char* shviLanguage() { return ResolveLanguage(); }   // settings are read before any mod is loaded

// ---------------------------------------------------------------------------------------------- native block
// shviBlockNative: a native the game's own scripts may no longer use (VI-MP: the story's map icons online).
// Its entry jumps to a relay that asks OnBlockCheck first: blocked and not called by a mod, the native
// returns at once with 0 in its result; otherwise the displaced prologue runs and the native goes on as usual.
// The hook stays once made (unblocking only flips the flag); the survey never arms that native again.
static volatile LONG g_blockedCalls;
static u64 OnBlockCheck(NativeCtx* ctx, NativeRec* r)
{
    if (!r->blocked || t_modCall) return 0;
    __try { if (ctx && (u64)ctx->ret >= 0x10000) { ctx->ret[0] = 0; ctx->ret[1] = 0; } } __except (EXCEPTION_EXECUTE_HANDLER) {}
    InterlockedIncrement(&g_blockedCalls);
    return 1;
}

// 0 when hooked; else why not (logged): 1 the tick's native, 2 prologue too short, 3 start not certain (no int3
// padding before it), 4 an instruction not known in the first 5 bytes, 5 no relay memory, 6 code not writable.
// The game's code is made writable once by the survey (ArmAll): written directly then, like its int3s; else
// through VirtualProtect.
static bool PokeCodeDirect(u8* at, const u8* bytes, size_t n) { __try { memcpy(at, bytes, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
static bool PatchCode(u8* at, const void* bytes, size_t n)
{
    if (!PokeCodeDirect(at, (const u8*)bytes, n) && !WriteCode(at, bytes, n)) return false;
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return true;
}

static int InstallBlock(NativeRec* r)
{
    if (r->hookRelay) return 0;
    if (r == g_tickRec) return 1;
    if (r->prologue < 5) return 2;
    if (!r->padded) return 3;
    // Read with the original first byte: the survey's int3 is on it whenever the native was not called this round
    // (it made every rarely called native look unhookable).
    u8 code[16]; memcpy(code, r->addr, sizeof code); code[0] = r->orig;
    size_t n = 0; while (n < 5) { size_t l = ShviPrologueInsn(code + n); if (!l || n + l > sizeof code) return 4; n += l; }
    u8* relay = RelayAlloc(96); if (!relay) return 5;
    u8* p = relay;
    static const u8 pre[] = { 0x51, 0x52, 0x48, 0x83, 0xEC, 0x28 };          // push rcx; push rdx; sub rsp,28h
    memcpy(p, pre, sizeof pre); p += sizeof pre;
    *p++ = 0x48; *p++ = 0xBA; u64 rec = (u64)r; memcpy(p, &rec, 8); p += 8;   // mov rdx, r
    u8* call = p; *p++ = 0xFF; *p++ = 0x15; p += 4;                          // call [rip+X]
    static const u8 post[] = { 0x48, 0x83, 0xC4, 0x28, 0x5A, 0x59, 0x84, 0xC0 };   // add rsp,28h; pop rdx; pop rcx; test al,al
    memcpy(p, post, sizeof post); p += sizeof post;
    *p++ = 0x75; *p++ = (u8)(n + 14);                                        // jnz skip
    memcpy(p, code, n); p += n;                                              // the displaced prologue
    *p++ = 0xFF; *p++ = 0x25; *(int32_t*)p = 0; p += 4;                      // jmp [rip+0]
    *(u64*)p = (u64)(r->addr + n); p += 8;
    *p++ = 0xC3;                                                             // skip: ret (nothing pushed yet)
    while ((u64)p & 7) *p++ = 0xCC;
    u64 fn = (u64)&OnBlockCheck; memcpy(p, &fn, 8);
    *(int32_t*)(call + 2) = (int32_t)(p - (call + 6));
    p += 8;
    FlushInstructionCache(GetCurrentProcess(), relay, p - relay);
    r->hookRelay = relay;                                                    // from now on the survey leaves it alone
    if (InterlockedExchange(&r->armed, 0)) PatchCode(r->addr, &r->orig, 1);
    // hot patch, as the tick: int3 first (the vectored handler sends callers to the relay), then the tail, then the jmp opcode
    u8 jmp[5] = { 0xE9 }; *(int32_t*)(jmp + 1) = (int32_t)(relay - (r->addr + 5));
    static const u8 cc = 0xCC;
    if (!PatchCode(r->addr, &cc, 1)) { r->hookRelay = nullptr; return 6; }
    Sleep(30);
    PatchCode(r->addr + 1, jmp + 1, 4);
    PatchCode(r->addr, jmp, 1);
    Log("block hook installed on native %016llX (rva %llx)", r->hash, (u64)(r->addr - g_base));
    return 0;
}

// 1: the game's scripts can no longer use it (block) / can again (unblock). 0: unknown native, or its start
// cannot be hooked safely (it is then left alone).
EXPORT int shviBlockNative(UINT64 hash, int block)
{
    if (!g_ready) return 0;
    auto it = g_byHash.find(hash);
    if (it == g_byHash.end()) return 0;
    NativeRec* r = it->second;
    if (!block) { InterlockedExchange(&r->blocked, 0); return 1; }
    if (const int why = InstallBlock(r)) {
        u8 b[8] = {}; memcpy(b, r->addr, 8);
        Log("block: native %016llX cannot be hooked (reason %d, prologue %d bytes, padded %d, armed %ld, orig %02x, bytes %02x %02x %02x %02x %02x %02x %02x %02x)",
            hash, why, (int)r->prologue, (int)r->padded, r->armed, r->orig, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
        return 0;
    }
    InterlockedExchange(&r->blocked, 1);
    return 1;
}
// How many calls of the game's scripts the blocks have turned away so far.
EXPORT long shviBlockedCalls() { return g_blockedCalls; }
// Where the game's code is mapped (its RVAs count from here); 0 before it is found.
EXPORT UINT64 shviGameBase() { return g_ready ? (UINT64)g_base : 0; }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        InitializeCriticalSection(&g_logLock); InitializeCriticalSection(&g_scriptLock);
        GetModuleFileNameW(inst, g_root, MAX_PATH);
        wchar_t* slash = wcsrchr(g_root, L'\\'); if (slash) *slash = 0;
        // VI-SP (solo) names its own mods folder (Content\\mods); else <folder of this dll>\\mods.
        if (!GetEnvironmentVariableW(L"VI_SHVI_MODS", g_mods, MAX_PATH) || !*g_mods)
            swprintf(g_mods, MAX_PATH, L"%s\\mods", g_root);
        CreateDirectoryW(g_mods, nullptr);
        swprintf(g_dir, MAX_PATH, L"%s\\ScriptHookVI", g_mods); CreateDirectoryW(g_dir, nullptr);
        CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    }
    return TRUE;
}
