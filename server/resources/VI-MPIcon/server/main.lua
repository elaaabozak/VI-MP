-- VI-MP server logo, on the server: the picture is read here (LoadResourceImage) and sent to each game.
local pixels, width, height

local function load()
    local why
    pixels, width, height = LoadResourceImage(GetCurrentResourceName(), Config.File, 160)
    if not pixels then
        why = width
        print(('logo: %s could not be read (%s)'):format(Config.File, tostring(why)))
    else
        print(('logo: %s, %dx%d'):format(Config.File, width, height))
    end
end
load()

RegisterNetEvent('VI-MPIcon:get', function()
    if pixels then TriggerClientEvent('VI-MPIcon:logo', source, pixels, width, height) end
end)
