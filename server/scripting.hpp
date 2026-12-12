// VI-MP server resources: Lua 5.4 scripts.
//
// A resource is a folder in resources\ beside Launch Server.exe, started by "ensure <name>" in
// server.cfg (or "start <name>" in the server console). It has an fxmanifest.lua (the usual format,
// __resource.lua also read) naming its scripts:
//
//   fx_version 'cerulean'
//   game 'gta6'
//   shared_script 'config.lua'
//   server_scripts { 'server/*.lua' }
//
// Each resource runs in its own Lua state. The functions they get are the usual Lua server functions for this kind of mod, as far
// as VI-MP has them (see README.md in this folder for the list): events (AddEventHandler, TriggerEvent,
// TriggerClientEvent, CancelEvent, the global "source"), RegisterCommand, players (GetPlayers,
// GetPlayerName, GetPlayerIdentifiers, GetPlayerEndpoint, GetPlayerPing, DropPlayer), threads
// (CreateThread, Wait, SetTimeout, Citizen.*), json.encode / json.decode, GetConvar, resource files.
// The server raises playerConnecting, playerJoining, playerDropped, chatMessage, VI-MP:playerHit, onResourceStart,
// onResourceStop and onServerResourceStart / onServerResourceStop.
//
// The server and its scripts meet only through this header. Part of VI-MP (GPL-3.0-or-later).
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace vimp::script
{
    // What the scripts may ask of the server. Called with the scripts' lock held; the server must
    // never call into this module while it holds its own client lock.
    struct Host
    {
        virtual ~Host() = default;
        virtual std::vector<int> Players() = 0;                            // ids of the joined players
        virtual std::string PlayerName(int id) = 0;                        // "" if not connected
        virtual std::vector<std::string> PlayerIdentifiers(int id) = 0;    // "discord:...", "ip:..."
        virtual std::string PlayerEndpoint(int id) = 0;
        virtual bool PlayerPosition(int id, float& x, float& y, float& z) = 0;   // from its game, if in game
        virtual void DropPlayer(int id, const std::string& reason) = 0;
        // An event to one player (target > 0) or all (-1): its name and its arguments as JSON (an array).
        virtual void ClientEvent(int target, const std::string& name, const std::string& argsJson) = 0;
        // A chat line to one player or all, as the lobby shows it ("*" author: a notice).
        virtual void Chat(int target, const std::string& author, const std::string& text) = 0;
        virtual void Log(const std::string& line) = 0;
        virtual std::string Convar(const std::string& name, const std::string& fallback) = 0;
        // A console command line run as the console would (ExecuteCommand).
        virtual void Console(const std::string& line) = 0;
        // A resource with client scripts started (send them to the games: ClientFiles) or stopped.
        virtual void ClientResource(const std::string& name, bool started) { (void)name; (void)started; }
    };

    // The client_script and shared_script files of a running resource (all running ones when name is
    // empty), in the order they run, for VI-MP.asi's Lua.
    struct ClientFile { std::string resource, file, code; };
    std::vector<ClientFile> ClientFiles(const std::string& name = std::string());
    // An event a player's game sent (TriggerServerEvent): run only if a resource registered it with
    // RegisterNetEvent. argsJson is a JSON array. False when no resource registered it.
    bool NetEvent(int source, const std::string& name, const std::string& argsJson);

    void Init(Host* host, const std::filesystem::path& resourcesDir);
    void Shutdown();

    // Resources. Errors are logged; false when it could not start.
    bool Start(const std::string& name);
    bool Stop(const std::string& name);
    bool Restart(const std::string& name);
    std::vector<std::string> Running();
    std::vector<std::string> Available();   // folders in resources\ with a manifest

    // Events raised by the server. Each returns false when a handler called CancelEvent().
    // playerConnecting: a handler may also set a kick reason (setKickReason); it is returned in kick.
    bool PlayerConnecting(int id, const std::string& name, std::string& kick);
    void PlayerJoining(int id);
    void PlayerDropped(int id, const std::string& reason);
    bool ChatMessage(int id, const std::string& name, const std::string& text);
    // A player's game hurt another player (HIT): raises 'VI-MP:playerHit' (source = attacker; victim, the
    // weapon spec hash as "%08X" text, "00000000" if unknown, the game's damage). A handler may call
    // SetHitDamage(n) or CancelEvent(). Returns the damage to apply: 0 or less, none.
    int PlayerHit(int attacker, int victim, unsigned weapon, int damage);

    // A command line ("roll 20"), from a player (source > 0) or the console (0). True if a resource
    // has that command (a restricted one runs from the console only).
    bool Command(int source, const std::string& line);
    std::vector<std::string> Commands();

    // Runs the threads and timers that are due; call it often (every 50 ms or so).
    void Tick();
}
