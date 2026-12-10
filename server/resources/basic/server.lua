-- VI-MP example resource (server side). The functions are FiveM's: see resources\README.md.

local function say(target, author, text)
    TriggerClientEvent('chat:addMessage', target, { args = { author, text } })
end

AddEventHandler('playerJoining', function()
    local src = source
    if Config.Welcome ~= '' then
        say(src, 'Server', (Config.Welcome:gsub('{name}', GetPlayerName(src) or '?')))
    end
end)

AddEventHandler('playerDropped', function(reason)
    print(('%s left (%s)'):format(GetPlayerName(source) or source, reason))
end)

AddEventHandler('chatMessage', function(src, name, message)
    local lower = message:lower()
    for _, word in ipairs(Config.BlockedWords) do
        if lower:find(word:lower(), 1, true) then
            CancelEvent()
            say(src, 'Server', 'Message not sent: it contains a blocked word.')
            return
        end
    end
end)

-- /players: who is on the server, and who is in the game.
RegisterCommand('players', function(src)
    local list = {}
    for _, id in ipairs(GetPlayers()) do
        local x = GetPlayerPosition(id)
        list[#list + 1] = ('%s [%s]%s'):format(GetPlayerName(id), id, x and ' (in game)' or '')
    end
    say(src, 'Players', #list .. ': ' .. table.concat(list, ', '))
end)

-- /me <action>: "* Name waves".
RegisterCommand('me', function(src, args)
    if #args == 0 then return say(src, 'Server', 'Usage: /me <action>') end
    say(-1, '* ' .. GetPlayerName(src), table.concat(args, ' '))
end)

-- /roll [sides]: a die for everyone to see.
RegisterCommand('roll', function(src, args)
    local sides = math.max(2, math.min(1000, tonumber(args[1]) or 6))
    say(-1, GetPlayerName(src), ('rolls %d (1-%d)'):format(math.random(1, sides), sides))
end)

-- /pos: where you are in the game (VI-MP's GetPlayerPosition).
RegisterCommand('pos', function(src)
    local x, y, z = GetPlayerPosition(src)
    if not x then return say(src, 'Server', 'You are not in the game yet.') end
    say(src, 'Server', ('x %.1f  y %.1f  z %.1f'):format(x, y, z))
end)

-- From the server console only: announce <text>.
RegisterCommand('announce', function(src, args)
    say(-1, 'Announcement', table.concat(args, ' '))
end, true)

if Config.AnnounceEveryMinutes > 0 then
    CreateThread(function()
        while true do
            Wait(Config.AnnounceEveryMinutes * 60000)
            say(-1, 'Server', Config.Announce)
        end
    end)
end

math.randomseed(os.time())
print('basic resource started on ' .. GetConvar('sv_hostname', 'VI-MP server'))
