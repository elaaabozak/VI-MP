Config = {}

-- The damage a hit does to a player, on VI-MP's health (0..100, server_health=1 in VI-MP.ini).
-- One hit of a weapon of a kind, by the start of its spec name (weaponspec_<kind>_...):
Config.Kinds = {
    pistol    = 20,
    revolver  = 34,
    smg       = 14,
    autorifle = 18,
    heavy     = 22,
    shotgun   = 40,
    sniper    = 80,
    launched  = 100,
    melee     = 15,
    proximity = 100,
    special   = 5,
    sports    = 0,
}

-- One weapon, by its spec name (see GetWeaponList, or the admin menu's weapon list). Wins over Config.Kinds.
Config.Weapons = {
    weaponspec_pistol_fiftycal_default   = 40,
    weaponspec_revolver_magnum_default   = 45,
    weaponspec_revolver_heavy_default    = 45,
    weaponspec_sniper_heavy_default      = 100,
    weaponspec_sniper_country_default    = 60,
    weaponspec_melee_knife_default       = 25,
    weaponspec_melee_machete_default     = 30,
    weaponspec_melee_sledgehammer_01a    = 35,
    weaponspec_special_stungun_default   = 0,
    weaponspec_special_flaregun_default  = 20,
}

-- Unarmed or a weapon not found above: a number, or 'game' for the damage the game itself gave.
Config.Unknown = 'game'

-- All damage times this (1.0: as written above). Friendly fire off: Config.Multiplier = 0.
Config.Multiplier = 1.0

-- Damage from the world (falls, crashes, fire, water; world_damage=1 in VI-MP.ini) times this. 0: none.
Config.World = 1.0

-- Print every hit in the server console (to tune the table).
Config.Debug = false
