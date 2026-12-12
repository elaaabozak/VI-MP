-- VI-MP chat, on the server. What players type in the game reaches the server like the lobby's chat:
-- "/..." runs a RegisterCommand, the rest raises chatMessage (CancelEvent() stops it) and goes to everyone.
-- To show a line: TriggerClientEvent('chat:addMessage', target, { args = { 'Author', 'text' } }) (-1: all).

-- clearchat (server console): empties everyone's chat.
RegisterCommand('clearchat', function()
    TriggerClientEvent('chat:clear', -1)
end, true)

print('chat resource started: players press ' .. Config.OpenKey .. ' in the game to talk')
