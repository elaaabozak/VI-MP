Config = {}

-- The key that opens the chat (a letter, F1..F24, RETURN, GRAVE, ...).
Config.OpenKey = 'T'

-- What the input line shows before the text.
Config.Prompt = 'Say:'

-- How many lines are shown, and how long (seconds) they stay after the last message.
Config.MaxLines = 10
Config.FadeSeconds = 15

-- The longest message a player may type.
Config.MaxLength = 200

-- Where the chat is: top left corner and width, 0..1 of the screen. Text height in pixels at 1080p.
Config.X = 0.015
Config.Y = 0.05
Config.Width = 0.36
Config.TextSize = 18
Config.LineHeight = 0.026

-- The dark box behind each line, 0 (none) .. 255 (black).
Config.Background = 110

-- Long messages are cut into lines of about this many letters.
Config.WrapLetters = 70
