Config = {}

-- The key that opens and closes the map.
Config.Key = 'M'

-- true: the game's own pause menu and map stay closed (their icons cannot be hidden online).
Config.DisableGamePauseMenu = true

-- The map picture, in this resource's folder (a .jpg or .png; not included, see README.md), and the most
-- pixels high it is sent to the players (up to 1024: sharper, but more to download when they join).
Config.Image = 'map.jpg'
Config.ImageHeight = 1024

-- Where the game's positions fall on the picture, in pixels of the picture as it is in the folder:
--   px = OriginX + x / UnitsPerPixel        py = OriginY - y / UnitsPerPixel      (north up)
-- These fit the 1240 x 1640 Leonida day map; change them for another picture.
Config.Calibration = { OriginX = 840.55, OriginY = 887.05, UnitsPerPixel = 12.2, Width = 1240, Height = 1640 }

-- On the map: the players (with their names) and the server's icons (VI-MPBlips).
Config.ShowPlayers = true
Config.ShowNames = true
Config.ShowBlips = true

-- Small pictures (.png, transparent background) for the map, in this resource's folder: a name and its file.
-- The point's place is the picture's bottom centre (a pin's tip). Add your own and use their names below,
-- or in VI-MPBlips (mapIcon = 'name' on an icon line).
Config.Icons = {
    spawn = 'icons/spawn.png',
}
Config.IconSize = 0.032         -- their height, 0..1 of the window

-- The spawn points of VI-MPSpawn on the map, with this icon (false: not shown).
Config.SpawnIcon = 'spawn'

-- The zoom: from 1 (the whole map) up to MaxZoom.
Config.MaxZoom = 8
