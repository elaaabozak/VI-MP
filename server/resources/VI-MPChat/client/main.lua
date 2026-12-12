-- VI-MP chat, in each player's game. The server's chat:addMessage / chatMessage events and the players'
-- lines show here; T opens the input (Config.OpenKey). Uses VI-MP's SetOverlayText and OpenTextInput.

local lines = {}         -- the last lines shown: { text = '...', color = { r, g, b } }
local lastActive = 0     -- when the last line came (GetGameTimer), for the fade
local typing = false

local WHITE = { 255, 255, 255 }
local NOTICE = { 200, 190, 215 }

-- Text cut into lines of about n letters (UTF-8), at spaces when there are some.
local function wrap(text, n)
    local out, line, count = {}, '', 0
    for word in text:gmatch('%S+') do
        local len = utf8.len(word) or #word
        if count > 0 and count + 1 + len > n then
            out[#out + 1] = line
            line, count = word, len
        elseif count == 0 then
            line, count = word, len
        else
            line, count = line .. ' ' .. word, count + 1 + len
        end
    end
    if count > 0 then out[#out + 1] = line end
    return out
end

local function render()
    local alpha = 255
    if not typing then
        local idle = GetGameTimer() - lastActive
        local fade = Config.FadeSeconds * 1000
        if lastActive == 0 or idle >= fade + 1000 then
            alpha = 0
        elseif idle > fade then
            alpha = math.floor(255 * (1 - (idle - fade) / 1000))
        end
    end
    local first = math.max(1, #lines - Config.MaxLines + 1)
    for slot = 1, Config.MaxLines do
        local line = lines[first + slot - 1]
        local id = 'line' .. slot
        if line and alpha > 0 then
            SetOverlayText(id, line.text, Config.X, Config.Y + (slot - 1) * Config.LineHeight, {
                color = line.color, alpha = alpha, size = Config.TextSize,
                background = Config.Background, width = Config.Width,
                backgroundColor = { 13, 11, 20 }, accent = { 233, 30, 140 },
            })
        else
            RemoveOverlayText(id)
        end
    end
end

-- A line in the chat: author (nil for a notice), text, colour.
local function addLine(author, text, color)
    text = tostring(text or '')
    if author == '' or author == '*' then author = nil end
    local parts = wrap(text, Config.WrapLetters)
    if #parts == 0 then parts = { '' } end
    for i, part in ipairs(parts) do
        local shown = part
        if i == 1 and author then shown = '^9' .. author .. '^0: ' .. part end
        lines[#lines + 1] = { text = shown, color = color or (author and WHITE or NOTICE) }
    end
    while #lines > 100 do table.remove(lines, 1) end
    lastActive = GetGameTimer()
    render()
end

local function colorOf(c)
    if type(c) == 'table' and tonumber(c[1]) then return { tonumber(c[1]), tonumber(c[2]) or 255, tonumber(c[3]) or 255 } end
    return nil
end

-- chat:addMessage({ args = { author, text }, color = { r, g, b } }) or a string, from the server or a script.
RegisterNetEvent('chat:addMessage', function(msg)
    if type(msg) == 'string' then msg = { args = { msg } } end
    if type(msg) ~= 'table' then return end
    local args = msg.args or {}
    if #args >= 2 then
        local rest = {}
        for i = 2, #args do rest[#rest + 1] = tostring(args[i]) end
        addLine(tostring(args[1]), table.concat(rest, ' '), colorOf(msg.color))
    elseif #args == 1 then
        addLine(nil, args[1], colorOf(msg.color))
    elseif msg.message or msg.text then
        addLine(nil, msg.message or msg.text, colorOf(msg.color))
    end
end)

-- The older form: chatMessage(author, { r, g, b }, text).
RegisterNetEvent('chatMessage', function(author, color, text)
    addLine(author, text, colorOf(color))
end)

RegisterNetEvent('chat:clear', function()
    lines = {}
    render()
end)

-- T: the input line under the chat. Enter sends, Esc cancels, Up / Down: the lines sent before.
RegisterCommand('openchat', function()
    if typing or IsTextInputOpen() then return end
    local ok = OpenTextInput({
        prompt = Config.Prompt, maxLength = Config.MaxLength, size = Config.TextSize,
        x = Config.X, y = Config.Y + Config.MaxLines * Config.LineHeight + 0.006, width = Config.Width,
    }, function(text)
        typing = false
        lastActive = GetGameTimer()
        render()
        if not text then return end
        text = (text:gsub('^%s+', ''):gsub('%s+$', ''))
        if text == '' then return end
        -- "/name ...": a command of this game's scripts first, else the server's.
        if text:sub(1, 1) == '/' and ExecuteCommand(text:sub(2)) then return end
        TriggerServerEvent('_chat:messageEntered', GetPlayerName(PlayerId()), { 255, 255, 255 }, text)
    end)
    if ok then
        typing = true
        render()
    end
end)
RegisterKeyMapping('openchat', 'Open the chat', 'keyboard', Config.OpenKey)

-- /clearchat: empties this player's chat.
RegisterCommand('clearchat', function()
    lines = {}
    render()
end)

-- The fade.
CreateThread(function()
    while true do
        Wait(100)
        render()
    end
end)
