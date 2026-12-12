-- VI-MP weapons, on the server: the damage of each hit between players, from config.lua.
-- VI-MP raises 'VI-MP:playerHit' (source = shooter; victim, weapon spec hash "%08X", the game's damage)
-- before it hurts the victim; SetHitDamage(n) sets what the hit does, CancelEvent() stops it.

-- The game's name hash (joaat), as the weapon spec hashes are made.
local function joaat(s)
    local h = 0
    s = s:lower()
    for i = 1, #s do
        h = (h + s:byte(i)) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h = h ~ (h >> 6)
    end
    h = (h + (h << 3)) & 0xFFFFFFFF
    h = h ~ (h >> 11)
    h = (h + (h << 15)) & 0xFFFFFFFF
    return ('%08X'):format(h)
end

-- hash -> { name, damage }, from the weapon names in the config (and the game's list of weapon specs).
local byHash = {}
local function add(name)
    name = name:lower()
    local damage = Config.Weapons[name]
    if damage == nil then
        local kind = name:match('^weaponspec_([%a]+)_')
        damage = kind and Config.Kinds[kind]
    end
    byHash[joaat(name)] = { name = name, damage = damage }
end

local known = {
    'autorifle_assault_default', 'autorifle_assault_short', 'autorifle_battle_default', 'autorifle_bullpup_default',
    'autorifle_carbine_default', 'autorifle_special_default', 'heavy_combatmg_default', 'heavy_gpmg_default',
    'launched_compactgl_default', 'launched_grenade_default', 'launched_rpg_default', 'launched_rpg_homing',
    'launched_speargun_default', 'melee_bat_default', 'melee_bat_metal', 'melee_baton_default', 'melee_crowbar_01a',
    'melee_golfclub_default', 'melee_hammer_default', 'melee_knife_default', 'melee_knife_diver', 'melee_knife_edc',
    'melee_knife_fixed', 'melee_knuckle_default', 'melee_machete_default', 'melee_pipewrench_default',
    'melee_poolcue_default', 'melee_shovel_01a', 'melee_shovel_02a', 'melee_sledgehammer_01a', 'melee_spade_01a',
    'melee_spade_02a', 'melee_switchblade_default', 'pistol_civilian_default', 'pistol_fiftycal_default',
    'pistol_military_burst', 'pistol_military_default', 'pistol_polymer_auto', 'pistol_polymer_default',
    'pistol_service_default', 'pistol_tactical_default', 'proximity_mine_default', 'revolver_civilian_default',
    'revolver_compact_default', 'revolver_heavy_default', 'revolver_long_default', 'revolver_magnum_default',
    'shotgun_assault_default', 'shotgun_auto_default', 'shotgun_combat_default', 'shotgun_double_default',
    'shotgun_double_short', 'shotgun_pumpaction_default', 'shotgun_pumpaction_short', 'shotgun_sbs_default',
    'shotgun_sbs_short', 'shotgun_semiauto_default', 'shotgun_semiauto_short', 'smg_assault_default',
    'smg_combatpdw_default', 'smg_compact_default', 'smg_compact_short', 'smg_heavy_default', 'smg_machine_default',
    'smg_micro_default', 'smg_tactical_default', 'sniper_country_default', 'sniper_heavy_default',
    'sniper_hunter_adv', 'sniper_hunter_default', 'sniper_service_default', 'special_flaregun_default',
    'special_stungun_default',
}
for _, n in ipairs(known) do add('weaponspec_' .. n) end
for n in pairs(Config.Weapons) do add(n) end

AddEventHandler('VI-MP:playerHit', function(victim, spec, gameDamage)
    if source == 0 then
        -- world damage (fall, crash, fire, water): the game's damage, times Config.World
        local damage = math.floor((tonumber(gameDamage) or 0) * (Config.World or 1.0) + 0.5)
        if damage <= 0 then CancelEvent() else SetHitDamage(damage) end
        return
    end
    local w = byHash[tostring(spec):upper()]
    local damage = w and w.damage
    if damage == nil then
        damage = Config.Unknown
        if damage == 'game' then damage = gameDamage end
    end
    damage = math.floor((tonumber(damage) or 0) * (Config.Multiplier or 1.0) + 0.5)
    if Config.Debug then
        print(('%s hit %s with %s: %d (game %d)'):format(GetPlayerName(source) or source, GetPlayerName(victim) or victim,
            w and w.name or spec, damage, gameDamage))
    end
    if damage <= 0 then CancelEvent() else SetHitDamage(damage) end
end)

print(('VI-MPWeapons: damage for %d weapons'):format((function() local n = 0 for _ in pairs(byHash) do n = n + 1 end return n end)()))
