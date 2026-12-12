-- VI-MP health, on the server: the kill feed in the chat, kills and deaths (/stats).
local health = {}   -- player id -> { hp, max }
local stats = {}    -- player id -> { kills, deaths }

local function of(id)
    stats[id] = stats[id] or { kills = 0, deaths = 0 }
    return stats[id]
end

local function feed(text)
    if Config.KillFeed then TriggerClientEvent('chat:addMessage', -1, { args = { text } }) end
end

RegisterNetEvent('VI-MPHealth:health', function(hp, max)
    if type(hp) == 'number' and type(max) == 'number' then health[source] = { hp = hp, max = max } end
end)

RegisterNetEvent('VI-MPHealth:died', function(killer)
    local victim = source
    local name = GetPlayerName(victim) or ('#' .. victim)
    of(victim).deaths = of(victim).deaths + 1
    killer = tonumber(killer) or 0
    local kname = killer > 0 and killer ~= victim and GetPlayerName(killer)
    if kname then
        of(killer).kills = of(killer).kills + 1
        local h = health[killer]
        local left = h and h.max > 0 and (' ^0(%d%% health left)'):format(math.floor(h.hp * 100 / h.max)) or ''
        feed(('^1%s^0 killed ^1%s^0%s'):format(kname, name, left))
        print(('%s killed %s'):format(kname, name))
    else
        feed(('^1%s^0 died'):format(name))
    end
end)

-- /stats [id]: kills and deaths.
RegisterCommand('stats', function(src, args)
    local id = tonumber(args[1]) or src
    local s = of(id)
    TriggerClientEvent('chat:addMessage', src, { args = { 'Stats', ('%s: %d kills, %d deaths'):format(GetPlayerName(id) or ('#' .. id), s.kills, s.deaths) } })
end)

-- Console: heal <id> [hp]: sets a player's health (0..100, default 100; VI-MP's server health only).
RegisterCommand('heal', function(src, args)
    local id, hp = tonumber(args[1]), tonumber(args[2]) or 100
    if not id or not GetPlayerName(id) then print('heal <id> [hp]') return end
    TriggerClientEvent('VI-MPHealth:set', id, hp)
    print(('%s: health %d'):format(GetPlayerName(id), hp))
end, true)

AddEventHandler('playerDropped', function()
    health[source], stats[source] = nil, nil
end)
