-- VI-MP maps, in each player's game: M opens the server's map (the picture from the server), with the
-- players and the server's icons. Arrows move it, Page Up / Page Down (or + / -) zoom, Home: back on you.
local PINK, PURPLE, SOFT, PANEL = { 233, 30, 140 }, { 120, 50, 200 }, { 255, 132, 196 }, { 13, 11, 20 }
local pic, picW, picH            -- the picture (base64 pixels) and its size, from the server
local blips = {}                 -- the server's icons (VI-MPBlips)
local spawns = {}                -- VI-MPSpawn's points
local icons = {}                 -- name -> { pixels, w, h } (Config.Icons, from the server)
local open, zoom, cx, cy = false, 1, nil, nil   -- the view: zoom, and its centre in picture pixels
local last = {}                  -- overlay ids shown, to remove the ones not used any more
local missing = false

-- Area of the window the map uses (0..1).
local AX, AY, AW, AH = 0.03, 0.09, 0.94, 0.84

local function toPicture(x, y)
    local c = Config.Calibration
    return (c.OriginX + x / c.UnitsPerPixel) * picW / c.Width, (c.OriginY - y / c.UnitsPerPixel) * picH / c.Height
end

local function clampView(cw, ch)
    cx = math.max(cw / 2, math.min(picW - cw / 2, cx))
    cy = math.max(ch / 2, math.min(picH - ch / 2, cy))
end

local function draw()
    local sw, sh = GetActiveScreenResolution()
    if not sw or sw <= 0 then sw, sh = 1920, 1080 end
    local used = {}
    local function mark(id) used[id] = true end

    -- the frame: panel, header, hint
    SetOverlayRect('bg', 0, 0, 1, 1, { backgroundColor = { 8, 6, 14 }, background = 235, layer = 0 }); mark('bg')
    SetOverlayRect('head', AX, 0.025, AW, 0.05, { backgroundColor = PINK, backgroundColor2 = PURPLE, radius = 8, layer = 1 }); mark('head')
    SetOverlayText('title', 'MAP', AX + 0.012, 0.025, { font = 'title', size = 30, height = 0.05, color = { 255, 255, 255 }, layer = 2 }); mark('title')
    SetOverlayText('hint', ('Arrows: move   PgUp / PgDn: zoom (x%d)   Home: you   %s / Esc: close'):format(zoom, Config.Key),
        AX, 0.025, { width = AW - 0.012, height = 0.05, align = 'right', size = 15, color = { 255, 235, 248 }, layer = 2 }); mark('hint')

    if not pic then
        SetOverlayText('none', missing and 'This server has no map picture.' or 'Loading the map...', AX, 0.45,
            { width = AW, align = 'center', size = 26, color = SOFT, layer = 2 }); mark('none')
    else
        -- the part of the picture shown: zoom 1 fits all of it in the area
        local areaW, areaH = AW * sw, AH * sh
        local scale = math.min(areaW / picW, areaH / picH) * zoom   -- window pixels per picture pixel
        local cw, ch = math.min(picW, areaW / scale), math.min(picH, areaH / scale)
        clampView(cw, ch)
        local sx, sy = math.floor(cx - cw / 2), math.floor(cy - ch / 2)
        local drawnW, drawnH = cw * scale / sw, ch * scale / sh
        local x0, y0 = AX + (AW - drawnW) / 2, AY + (AH - drawnH) / 2
        SetOverlayRect('frame', x0 - 0.003, y0 - 0.005, drawnW + 0.006, drawnH + 0.01, { backgroundColor = PANEL, background = 255, radius = 6, layer = 1 }); mark('frame')
        SetOverlayImageView('map', x0, y0, drawnH, sx, sy, math.floor(cw), math.floor(ch)); mark('map')

        local function screen(x, y)
            local px, py = toPicture(x, y)
            local fx, fy = x0 + (px - sx) / cw * drawnW, y0 + (py - sy) / ch * drawnH
            if fx < x0 or fx > x0 + drawnW or fy < y0 or fy > y0 + drawnH then return nil end
            return fx, fy
        end
        -- A picture (Config.Icons) with its bottom centre on the point; false when there is no such icon.
        local sizeH = Config.IconSize or 0.032
        local function icon(id, x, y, name, label)
            local ic = name and icons[name]
            if not ic then return false end
            local fx, fy = screen(x, y)
            if not fx then return true end
            local wFrac = sizeH * sh * ic.w / ic.h / sw
            local ix, iy = fx - wFrac / 2, fy - sizeH
            if last[id] then
                SetOverlayImageView(id, ix, iy, sizeH)
            else
                SetOverlayImage(id, ic.pixels, ic.w, ic.h, ix, iy, { height = sizeH, layer = 4 })
            end
            mark(id)
            if label and label ~= '' then
                SetOverlayText(id .. ':n', label, fx + wFrac / 2 + 0.003, fy - sizeH * 0.8, { size = 14, height = 0.024, background = 170,
                    backgroundColor = PANEL, radius = 4, color = { 255, 235, 248 }, layer = 3 }); mark(id .. ':n')
            end
            return true
        end
        local function dot(id, x, y, glyph, color, label, size)
            local fx, fy = screen(x, y)
            if not fx then return end
            SetOverlayText(id, glyph, fx - 0.01, fy - 0.014, { width = 0.02, height = 0.028, align = 'center', size = size or 20, color = color, layer = 4 }); mark(id)
            if label and label ~= '' then
                SetOverlayText(id .. ':n', label, fx + 0.008, fy - 0.012, { size = 14, height = 0.024, background = 170,
                    backgroundColor = PANEL, radius = 4, color = { 255, 235, 248 }, layer = 3 }); mark(id .. ':n')
            end
        end
        if Config.SpawnIcon then
            for i, p in ipairs(spawns) do
                if not icon('s' .. i, p.x, p.y, Config.SpawnIcon, Config.ShowNames and p.name or nil) then
                    dot('s' .. i, p.x, p.y, '▼', SOFT, Config.ShowNames and p.name or nil, 16)
                end
            end
        end
        if Config.ShowBlips then
            for i, b in ipairs(blips) do
                if not icon('b' .. i, b.x, b.y, b.mapIcon, Config.ShowNames and b.name or nil) then
                    dot('b' .. i, b.x, b.y, '◆', PURPLE, Config.ShowNames and b.name or nil, 18)
                end
            end
        end
        if Config.ShowPlayers and GetPlayerMapPositions then
            for _, p in ipairs(GetPlayerMapPositions()) do
                if p.me then
                    dot('me', p.x, p.y, '●', SOFT, 'You', 24)
                else
                    dot('p' .. p.id, p.x, p.y, '●', PINK, Config.ShowNames and p.name or nil, 20)
                end
            end
        end
    end
    -- what is not shown any more
    for id in pairs(last) do if not used[id] then RemoveOverlayText(id) end end
    last = used
end

local function centreOnMe()
    if not pic then return end
    local p = GetEntityCoords(PlayerPedId())
    if p then cx, cy = toPicture(p.x, p.y) end
end

local function close()
    if not open then return end
    open = false
    SetKeyboardCapture(false)
    for id in pairs(last) do RemoveOverlayText(id) end
    RemoveOverlayText('map')
    last = {}
end

local function show()
    if open then return close() end
    if IsTextInputOpen and IsTextInputOpen() then return end
    open = true
    zoom = 1
    if pic then
        SetOverlayImage('map', pic, picW, picH, 0, 0, { height = 0.5, layer = 2 })
        centreOnMe()
    elseif not missing then
        TriggerServerEvent('VI-MPMaps:get')
    end
    SetKeyboardCapture(true)
    TriggerEvent('VI-MPBlips:request')
    TriggerEvent('VI-MPSpawn:points')
    draw()
    CreateThread(function()
        while open do
            Wait(250)
            if open then draw() end
        end
    end)
end

AddEventHandler('onKeyDown', function(key)
    if not open then return end
    local step = (picH or 1000) / zoom * 0.08
    if key == 'ESCAPE' or key == Config.Key then return close()
    elseif key == 'LEFT' then cx = (cx or 0) - step
    elseif key == 'RIGHT' then cx = (cx or 0) + step
    elseif key == 'UP' then cy = (cy or 0) - step
    elseif key == 'DOWN' then cy = (cy or 0) + step
    elseif key == 'PAGEUP' or key == 'VK187' or key == 'VK107' then zoom = math.min(Config.MaxZoom or 8, zoom * 2)
    elseif key == 'PAGEDOWN' or key == 'VK189' or key == 'VK109' then zoom = math.max(1, zoom / 2)
    elseif key == 'HOME' then centreOnMe()
    else return end
    if pic then draw() end
end)

RegisterNetEvent('VI-MPMaps:picture', function(pixels, w, h)
    if not pixels then
        missing = true
        print('VI-MPMaps: this server has no map picture')
    else
        pic, picW, picH = pixels, w, h
        cx, cy = w / 2, h / 2
        if open then
            SetOverlayImage('map', pic, picW, picH, 0, 0, { height = 0.5, layer = 2 })
            centreOnMe()
        end
    end
    if open then draw() end
end)

RegisterNetEvent('VI-MPMaps:icons', function(list)
    if type(list) == 'table' then icons = list end
end)

AddEventHandler('VI-MPSpawn:pointList', function(list)
    if type(list) == 'table' then spawns = list end
end)

AddEventHandler('VI-MPBlips:list', function(list)
    if type(list) == 'table' then blips = list end
end)

-- VI-MP's pause menu (Esc) has a Map entry.
AddEventHandler('VI-MPMaps:open', function()
    if not open then show() end
end)

RegisterCommand('map', show)
RegisterKeyMapping('map', 'Open the map', 'keyboard', Config.Key)

CreateThread(function()
    while IsWorldReady and not IsWorldReady() do Wait(500) end
    if Config.DisableGamePauseMenu and SetGamePauseMenu then
        SetGamePauseMenu(false)
        print('VI-MPMaps: the game\'s pause menu and map are off, ' .. Config.Key .. ' opens the server\'s map')
    end
    TriggerServerEvent('VI-MPMaps:get')   -- downloaded once, in the background
end)

AddEventHandler('onClientResourceStop', function(res)
    if res ~= GetCurrentResourceName() then return end
    close()
    if SetGamePauseMenu then SetGamePauseMenu(true) end
end)
