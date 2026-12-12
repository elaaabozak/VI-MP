-- VI-MP spawn points, in each player's game. The chosen point is also where VI-MP brings the player back
-- after a death (SetRespawnPoint).
local REQUEST_COLLISION_AT_COORD = 0x9D5FCC36F5C8DF0E
local current

local function go(index, move)
    local s = Config.Spawns[index]
    if not s then return end
    current = index
    local x, y, z, h = s.x + 0.0, s.y + 0.0, s.z + 0.0, (s.heading or 0.0) + 0.0
    if Config.OnRespawn and SetRespawnPoint then SetRespawnPoint(x, y, z, h) end
    if not move then return end
    CreateThread(function()
        pcall(Citizen.InvokeNative, REQUEST_COLLISION_AT_COORD, x, y, z)
        SetEntityCoords(PlayerPedId(), x, y, z)
        SetEntityHeading(PlayerPedId(), h)
        Wait(700)   -- the ground loaded: put again, in case the player fell through
        SetEntityCoords(PlayerPedId(), x, y, z)
    end)
end

local function list()
    local out = {}
    for i, s in ipairs(Config.Spawns) do out[#out + 1] = { index = i, label = s.name or ('Spawn ' .. i) } end
    return out
end

-- VI-MPFreeroam asks for the points, and says which one the player picked.
local menu = false
AddEventHandler('VI-MPSpawn:request', function()
    menu = true
    TriggerEvent('VI-MPSpawn:list', list())
end)
-- A map (VI-MPMaps) asks for the points to show them.
AddEventHandler('VI-MPSpawn:points', function()
    local out = {}
    for i, s in ipairs(Config.Spawns) do out[#out + 1] = { name = s.name or ('Spawn ' .. i), x = s.x, y = s.y, z = s.z } end
    TriggerEvent('VI-MPSpawn:pointList', out)
end)

AddEventHandler('VI-MPSpawn:go', function(index)
    if index ~= current or not (Config.OnRespawn and SetRespawnPoint) then go(index, true) end
end)

CreateThread(function()
    if #Config.Spawns == 0 then return end
    while IsWorldReady and not IsWorldReady() do Wait(500) end
    TriggerEvent('VI-MPSpawn:list', list())
    Wait(1000)
    -- One point, or no menu to choose in: the player goes there (a random one of several).
    if #Config.Spawns == 1 or not menu then
        go(#Config.Spawns == 1 and 1 or math.random(1, #Config.Spawns), true)
    else
        go(1, false)   -- until the player picks one, deaths bring them to the first
    end
end)

AddEventHandler('onClientResourceStop', function(res)
    if res == GetCurrentResourceName() and SetRespawnPoint then SetRespawnPoint(false) end
end)
