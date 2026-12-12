-- VI-MP free roam, in each player's game: the spawn menu (character, vehicle, weapon, spawn point) and the
-- players' map icons. Colours: VI-MP's launcher.

local PINK, PURPLE, SOFT = { 233, 30, 140 }, { 120, 50, 200 }, { 255, 132, 196 }
local PANEL, ITEM, FOCUS = { 13, 11, 20 }, { 38, 28, 52 }, { 62, 26, 78 }
local TEXT, MUTED, DARK = { 236, 232, 244 }, { 146, 136, 166 }, { 30, 18, 40 }
local LIST_ROWS = 11

local vehicles, weapons, characters, spawns = {}, {}, {}, {}
local choice = { character = 1, vehicle = 1, weapon = 1, spawn = 1 }   -- kept between respawns
local open = false
local screen = 'main'          -- 'main', or 'vehicle' / 'weapon' / 'spawn' (a list)
local row, listRow, listTop = 1, 1, 1
local lastVehicle = 0
local used, shown = {}, {}     -- overlay ids drawn by this render / the last one

local function fromConfig(all, wanted, none)
    local out = { { spec = nil, label = none } }
    if #wanted == 0 then
        for _, v in ipairs(all) do out[#out + 1] = v end
    else
        local byspec = {}
        for _, v in ipairs(all) do byspec[v.spec:lower()] = v end
        for _, spec in ipairs(wanted) do out[#out + 1] = byspec[spec:lower()] or { spec = spec, label = spec } end
    end
    return out
end

local function say(text)
    TriggerEvent('chat:addMessage', { args = { text } })
end

-- Drawing: boxes and texts by id; what is not drawn again is removed.
local function rect(id, x, y, w, h, opts)
    used[id] = true
    SetOverlayRect(id, x, y, w, h, opts)
end
local function text(id, s, x, y, opts)
    used[id] = true
    SetOverlayText(id, s, x, y, opts)
end
local function flush()
    for id in pairs(shown) do
        if not used[id] then RemoveOverlayText(id) end
    end
    shown, used = used, {}
end

local function mainRows()
    local rows = {}
    if #characters > 0 then rows[#rows + 1] = 'character' end
    if #spawns > 1 then rows[#rows + 1] = 'spawn' end
    rows[#rows + 1] = 'vehicle'
    rows[#rows + 1] = 'weapon'
    rows[#rows + 1] = 'play'
    return rows
end

local LABELS = { character = 'CHARACTER', spawn = 'SPAWN POINT', vehicle = 'VEHICLE', weapon = 'WEAPON' }

local function listOf(key)
    return key == 'vehicle' and vehicles or key == 'weapon' and weapons or key == 'spawn' and spawns or characters
end

local function render()
    if not open then flush() return end
    local X, Y, W = Config.X, Config.Y, Config.Width
    local pad = 0.012
    local iw = W - 2 * pad
    local y = Y
    -- header
    rect('head', X, y, W, 0.082, { backgroundColor = PINK, backgroundColor2 = PURPLE, radius = 14, layer = 1 })
    text('title', screen == 'main' and 'FREE ROAM' or LABELS[screen], X + pad, y + 0.008, { font = 'title', size = 42, color = { 255, 255, 255 }, layer = 2 })
    text('sub', screen == 'main' and 'Pick your start, then play' or ('%d to choose from'):format(#listOf(screen)),
        X + pad + 0.001, y + 0.052, { size = 15, color = { 255, 225, 240 }, layer = 2 })
    y = y + 0.082 + 0.014
    if screen == 'main' then
        for i, key in ipairs(mainRows()) do
            local focus = i == row
            if key == 'play' then
                y = y + 0.006
                rect('play', X + pad, y, iw, 0.056, focus and { backgroundColor = PINK, backgroundColor2 = PURPLE, radius = 28, layer = 2 }
                    or { backgroundColor = { 70, 30, 90 }, radius = 28, layer = 2 })
                text('playt', 'PLAY', X + pad, y, { font = 'title', size = 32, align = 'center', width = iw, height = 0.056, color = { 255, 255, 255 }, layer = 3 })
                y = y + 0.056 + 0.012
            else
                if focus then rect('f' .. i, X + 0.005, y - 0.004, W - 0.01, 0.083, { backgroundColor = FOCUS, background = 170, radius = 12, layer = 1 }) end
                text('l' .. i, (focus and '^9' or '') .. LABELS[key], X + pad, y, { size = 14, color = MUTED, layer = 2 })
                y = y + 0.026
                if key == 'character' then
                    local half = (iw - 0.008) / 2
                    for c = 1, math.min(2, #characters) do
                        local sel = c == choice.character
                        local cx = X + pad + (c - 1) * (half + 0.008)
                        rect('c' .. c, cx, y, half, 0.046, { backgroundColor = sel and { 255, 255, 255 } or ITEM, radius = 23, layer = 2 })
                        text('ct' .. c, characters[c].label, cx, y, { size = 18, align = 'center', width = half, height = 0.046,
                            color = sel and DARK or TEXT, layer = 3 })
                    end
                else
                    local list = listOf(key)
                    local item = list[choice[key]] or list[1]
                    rect('v' .. i, X + pad, y, iw, 0.046, focus and { backgroundColor = PINK, backgroundColor2 = PURPLE, radius = 23, layer = 2 }
                        or { backgroundColor = ITEM, radius = 23, layer = 2 })
                    text('vl' .. i, '<', X + pad + 0.012, y, { size = 20, height = 0.046, color = focus and { 255, 255, 255 } or MUTED, layer = 3 })
                    text('vr' .. i, '>', X + pad, y, { size = 20, height = 0.046, width = iw - 0.006, align = 'right', color = focus and { 255, 255, 255 } or MUTED, layer = 3 })
                    text('vt' .. i, item and item.label or '-', X + pad + 0.03, y, { size = 18, align = 'center', width = iw - 0.06, height = 0.046,
                        color = { 255, 255, 255 }, layer = 3 })
                end
                y = y + 0.046 + 0.016
            end
        end
        text('hint', 'Up / Down  choose     Left / Right  change     Enter  open / play     Esc  close', X, y, { size = 13, align = 'center', width = W, color = MUTED, layer = 2 })
        y = y + 0.03
    else
        local list = listOf(screen)
        if listRow < listTop then listTop = listRow end
        if listRow >= listTop + LIST_ROWS then listTop = listRow - LIST_ROWS + 1 end
        local rh = 0.036
        for n = 0, LIST_ROWS - 1 do
            local i = listTop + n
            local item = list[i]
            if item then
                local sel = i == listRow
                if sel then rect('r' .. n, X + pad, y, iw - 0.008, rh, { backgroundColor = { 255, 255, 255 }, radius = 18, layer = 2 }) end
                local mark = i == choice[screen] and (sel and '  ^6*' or '  ^9*') or ''
                text('rt' .. n, item.label .. mark, X + pad + 0.012, y, { size = 17, height = rh, width = iw - 0.03,
                    color = sel and DARK or TEXT, layer = 3 })
            end
            y = y + rh + 0.004
        end
        -- scroll bar
        if #list > LIST_ROWS then
            local track = LIST_ROWS * (rh + 0.004)
            local top = y - track
            rect('sbt', X + W - pad + 0.002, top, 0.003, track, { backgroundColor = ITEM, radius = 2, layer = 2 })
            local h = math.max(0.02, track * LIST_ROWS / #list)
            local at = top + (track - h) * (listTop - 1) / math.max(1, #list - LIST_ROWS)
            rect('sb', X + W - pad + 0.002, at, 0.003, h, { backgroundColor = SOFT, radius = 2, layer = 3 })
        end
        y = y + 0.008
        text('hint', ('%d / %d      Enter  pick      Page Up / Down      Backspace  back'):format(listRow, #list), X, y,
            { size = 13, align = 'center', width = W, color = MUTED, layer = 2 })
        y = y + 0.03
    end
    -- the panel behind it all
    rect('bg', X, Y, W, y - Y + 0.006, { backgroundColor = PANEL, background = 232, radius = 14, layer = 0 })
    flush()
end

local function close()
    open = false
    SetKeyboardCapture(false)
    render()
end

local function play()
    close()
    local s = spawns[choice.spawn]
    if s and #spawns > 1 then TriggerEvent('VI-MPSpawn:go', s.index) end
    local c = characters[choice.character]
    if c and SetPlayerCharacter then SetPlayerCharacter(c.kind) end
    local w = weapons[choice.weapon]
    if w and w.spec then
        local ok, why = GiveWeapon(w.spec, Config.Ammo)
        if not ok then say('Weapon: ' .. (why or 'refused')) end
    end
    local v = vehicles[choice.vehicle]
    if v and v.spec then
        local wait = Config.VehicleCooldown * 1000 - (GetGameTimer() - lastVehicle)
        if lastVehicle > 0 and wait > 0 then
            say(('Next vehicle in %d s.'):format(math.ceil(wait / 1000)))
        else
            -- after the spawn point's move, so the vehicle is made where the player is
            SetTimeout(s and #spawns > 1 and 1500 or 0, function()
                if SpawnVehicle(v.spec) then lastVehicle = GetGameTimer() else say('Vehicles cannot be made on this game version.') end
            end)
        end
    end
end

local function openMenu()
    if open or IsTextInputOpen() then return end
    if not SetKeyboardCapture(true) then return end
    open, screen = true, 'main'
    row = #mainRows()   -- on PLAY
    render()
end

local function step(key, d)
    local list = listOf(key)
    if #list == 0 then return end
    choice[key] = (choice[key] - 1 + d) % #list + 1
end

AddEventHandler('onKeyDown', function(key)
    if not open then return end
    if screen == 'main' then
        local rows = mainRows()
        local r = rows[row]
        if key == 'UP' then row = row > 1 and row - 1 or #rows
        elseif key == 'DOWN' then row = row < #rows and row + 1 or 1
        elseif (key == 'LEFT' or key == 'RIGHT') and r ~= 'play' then step(r, key == 'LEFT' and -1 or 1)
        elseif key == 'RETURN' then
            if r == 'play' then return play() end
            if r == 'character' then step('character', 1)
            else screen, listRow, listTop = r, choice[r], 1 end
        elseif key == 'ESCAPE' or key == Config.MenuKey then return close()
        end
    else
        local list = listOf(screen)
        if key == 'UP' then listRow = listRow > 1 and listRow - 1 or #list
        elseif key == 'DOWN' then listRow = listRow < #list and listRow + 1 or 1
        elseif key == 'PAGEUP' then listRow = math.max(1, listRow - LIST_ROWS)
        elseif key == 'PAGEDOWN' then listRow = math.min(#list, listRow + LIST_ROWS)
        elseif key == 'HOME' then listRow = 1
        elseif key == 'END' then listRow = #list
        elseif key == 'RETURN' then choice[screen] = listRow screen = 'main'
        elseif key == 'BACK' or key == 'ESCAPE' then screen = 'main'
        end
    end
    render()
end)

RegisterCommand('freeroam', openMenu)
RegisterKeyMapping('freeroam', 'Free roam menu', 'keyboard', Config.MenuKey)

-- VI-MPSpawn's points (when that resource runs): { { index, label }, ... }.
AddEventHandler('VI-MPSpawn:list', function(list)
    spawns = {}
    for _, s in ipairs(list or {}) do spawns[#spawns + 1] = { index = s.index, label = s.label } end
    if choice.spawn > #spawns then choice.spawn = 1 end
end)

-- The menu once in the world (after the loading screen) and after each death (health 0, then alive again).
CreateThread(function()
    vehicles = fromConfig(GetVehicleList(), Config.Vehicles, 'None')
    weapons = fromConfig(GetWeaponList(), Config.Weapons, 'None')
    if SetPlayerCharacter then characters = Config.Characters end
    if #vehicles > 1 then choice.vehicle = 2 end
    while IsWorldReady and not IsWorldReady() do Wait(500) end
    TriggerEvent('VI-MPSpawn:request')
    Wait(1500)
    if Config.ShowOnSpawn then openMenu() end
    local dead = false
    while true do
        Wait(250)
        local hp = GetEntityHealth(PlayerPedId()) or 0
        if hp <= 0 then
            dead = true
            if open then close() end
        elseif dead then
            dead = false
            if Config.ShowOnSpawn then
                Wait(1500)   -- after VI-MP has put the player back at the arrival point
                openMenu()
            end
        end
    end
end)

-- The other players on the map: an icon that follows each one's character.
local blips = {}   -- server id -> { ped = entity, handle = blip }
local blipFailed = false

CreateThread(function()
    if not Config.PlayerBlips then return end
    while true do
        Wait(2000)
        local seen = {}
        local me = GetPlayerServerId(PlayerId())
        for _, id in ipairs(GetActivePlayers()) do
            local sid = GetPlayerServerId(id)
            if sid ~= me then
                seen[sid] = true
                local ped = GetPlayerPed(id)
                local b = blips[sid]
                if b and (not DoesEntityExist(b.ped) or b.ped ~= ped) then
                    RemoveBlip(b.handle)
                    blips[sid], b = nil, nil
                end
                if not b and not blipFailed and ped ~= 0 and DoesEntityExist(ped) then
                    local ok, handle = pcall(Citizen.InvokeNative, Config.BlipNative, Config.BlipStyle, ped, Config.BlipArg3, Config.BlipArg4,
                        vector3(0.0, 0.0, 0.0), false, Citizen.ResultAsLong())
                    if ok and handle and handle ~= 0 then
                        blips[sid] = { ped = ped, handle = handle }
                        print(('map icon for player %d: %x'):format(sid, handle))
                    else
                        blipFailed = true
                        print('map icons: the game did not make one (' .. tostring(handle) .. '); see Config.Blip* in config.lua')
                    end
                end
            end
        end
        for sid, b in pairs(blips) do
            if not seen[sid] then
                RemoveBlip(b.handle)
                blips[sid] = nil
            end
        end
    end
end)

AddEventHandler('onClientResourceStop', function(res)
    if res ~= GetCurrentResourceName() then return end
    if open then SetKeyboardCapture(false) end
    for _, b in pairs(blips) do RemoveBlip(b.handle) end
end)
