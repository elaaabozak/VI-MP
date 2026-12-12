-- VI-MP health, in each player's game: the health bar (VI-MP's launcher colours), full health at each spawn,
-- and this player's death told to the server (with who hurt them last: GetLastAttacker).
-- With VI-MP's server health (server_health=1 in VI-MP.ini, the default) the game's own damage is off and the
-- health is VI-MP's 0..100 (GetOwnHealth): hits from other players come through the server ('VI-MP:hurt').
local PINK, PURPLE, SOFT = { 233, 30, 140 }, { 120, 50, 200 }, { 255, 132, 196 }
local lastPct

local function maxOf(ped, hp)
    local m = GetEntityMaxHealth and GetEntityMaxHealth(ped) or 0
    if m <= 0 then m = 200 end
    return math.max(m, hp)
end

local function bar(pct)
    if not Config.Bar or pct == lastPct then return end
    lastPct = pct
    local x, y, w, h = Config.X, Config.Y, Config.Width, 0.014
    SetOverlayText('label', 'HEALTH', x, y - 0.03, { font = 'title', size = 20, color = { 255, 255, 255 }, layer = 1 })
    SetOverlayText('pct', ('%d%%'):format(pct), x, y - 0.03, { size = 15, width = w, align = 'right', color = SOFT, layer = 1 })
    SetOverlayRect('back', x, y, w, h, { backgroundColor = { 13, 11, 20 }, background = 200, radius = 7, layer = 0 })
    if pct > 0 then
        local low = pct <= 25
        SetOverlayRect('fill', x, y, math.max(h, w * pct / 100), h, { backgroundColor = low and { 244, 67, 54 } or PINK,
            backgroundColor2 = low and { 255, 120, 90 } or SOFT, radius = 7, layer = 1 })
    else
        RemoveOverlayText('fill')
    end
end

-- VI-MP's health, or nil when the game's own is used.
local function own()
    return GetOwnHealth and GetOwnHealth() or nil
end

-- A hit from another player: the bar at once.
AddEventHandler('VI-MP:hurt', function(attacker, damage, left)
    if type(left) == 'number' then bar(math.max(0, math.min(100, math.floor(left)))) end
end)

-- The server (an admin script, a heal) sets this player's health, 0..100.
RegisterNetEvent('VI-MPHealth:set', function(hp)
    if type(hp) == 'number' and SetOwnHealth and own() then SetOwnHealth(hp) end
end)

CreateThread(function()
    while IsWorldReady and not IsWorldReady() do Wait(500) end
    local dead, first = false, true
    local lastReport = 0
    while true do
        Wait(200)
        local ped = PlayerPedId()
        local hp, max = own(), 100
        if not hp then   -- (VI-MP's health is back to 100 after each respawn by VI-MP itself)
            hp = GetEntityHealth(ped) or 0
            max = maxOf(ped, hp)
        end
        if not own() and hp > 0 and (first or dead) and Config.FullHealthOnSpawn then
            -- a spawn: full health
            SetEntityHealth(ped, max)
            hp = max
        end
        first = false
        bar(math.floor(math.max(0, math.min(1, hp / max)) * 100 + 0.5))
        if hp <= 0 and not dead then
            dead = true
            local killer, ago = 0, -1
            if GetLastAttacker then killer, ago = GetLastAttacker() end
            if ago < 0 or ago > Config.KillWindow * 1000 then killer = 0 end
            TriggerServerEvent('VI-MPHealth:died', killer)
        elseif hp > 0 then
            dead = false
        end
        -- The server keeps everyone's health (for the kill feed's "x% health left").
        if GetGameTimer() - lastReport > 2000 then
            lastReport = GetGameTimer()
            TriggerServerEvent('VI-MPHealth:health', hp, max)
        end
    end
end)
