-- VI-MP maps, on the server: reads the map picture once and sends it to each player who asks.
local pixels, w, h, why

local function load()
    if pixels or why then return end
    pixels, w, h = LoadResourceImage(GetCurrentResourceName(), Config.Image, Config.ImageHeight or 1024)
    if not pixels then
        why = w or 'not found'
        print(('VI-MPMaps: no map picture (%s: %s). Put the map picture in resources\\%s\\%s (see README.md).')
            :format(Config.Image, why, GetCurrentResourceName(), Config.Image))
    else
        print(('VI-MPMaps: map %s, %d x %d'):format(Config.Image, w, h))
    end
end

-- The map icons (Config.Icons): small pictures, read once.
local icons
local function loadIcons()
    if icons then return end
    icons = {}
    for name, file in pairs(Config.Icons or {}) do
        local px, iw, ih = LoadResourceImage(GetCurrentResourceName(), file, 64)
        if px then
            icons[name] = { pixels = px, w = iw, h = ih }
        else
            print(('VI-MPMaps: icon %s (%s) could not be read: %s'):format(name, file, tostring(iw)))
        end
    end
end

RegisterNetEvent('VI-MPMaps:get', function()
    loadIcons()
    TriggerClientEvent('VI-MPMaps:icons', source, icons)
    load()
    if pixels then
        TriggerClientEvent('VI-MPMaps:picture', source, pixels, w, h)
    else
        TriggerClientEvent('VI-MPMaps:picture', source, false)
    end
end)

CreateThread(load)
