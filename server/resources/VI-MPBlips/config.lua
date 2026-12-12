Config = {}

-- The minimap (radar) in the bottom left corner: true shows it, false hides it.
Config.Minimap = true

-- The server's icons on the map (and the minimap). Copy a line to add one. Your position: the admin
-- menu's TOOLS tab (F1). sprite: the game's icon name (BLIP_...), for example BLIP_ACTIVITY_RACING_CLASS_STREET,
-- BLIP_GALLERY, BLIP_EMOJI_MONEY (or its hash, a number). scale: the icon's size (1.0: normal).
-- mapIcon: a picture of VI-MPMaps' Config.Icons for its map (for example mapIcon = 'spawn').
-- name and color are kept for later: VI-MP does not know yet how to set them in this game.
-- Experimental: ScriptHookVI.log says whether the icons were made.
Config.Blips = {
    { name = 'Arrival', x = -2263.89, y = -651.38, z = 10.16, sprite = 'BLIP_ACTIVITY_RACING_CLASS_STREET', scale = 1.0 },
}
