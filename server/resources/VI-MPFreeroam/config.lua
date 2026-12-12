Config = {}

-- The menu shows at the first spawn and after every death. This key opens it at any time.
Config.MenuKey = 'F3'
Config.ShowOnSpawn = true

-- Seconds between two vehicles from the menu (0: no limit).
Config.VehicleCooldown = 10

-- What the menu offers. Empty: every vehicle / weapon the game has (the admin menu's lists).
-- Otherwise a list of specs, e.g. { 'banshee_base_spec', 'sultan_base_spec' } (see GetVehicleList()).
Config.Vehicles = { }
Config.Weapons = { }
Config.Ammo = 250

-- Characters to choose from (needs a VI-MP that has SetPlayerCharacter).
Config.Characters = {
    { label = 'Woman', kind = 'female' },
    { label = 'Man', kind = 'male' },
}

-- The other players on the map (icons that follow them).
Config.PlayerBlips = true
-- BLIP_ADD_FOR_ENTITY's arguments on this game build (style hash, then three unknowns): change them here if
-- the icons do not show; the result is written to ScriptHookVI.log.
Config.BlipNative = 0x2591839EDC08B3D0
Config.BlipStyle = 0
Config.BlipArg3 = 0
Config.BlipArg4 = 0

-- Where the menu is (0..1 of the screen) and its width.
Config.X = 0.04
Config.Y = 0.16
Config.Width = 0.24
