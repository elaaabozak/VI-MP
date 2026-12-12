Config = {}

-- The spawn points: a name, x, y, z, and the heading in radians (this game uses radians, 0..6.28; not degrees).
-- Copy a line to add one.
-- In the game, the admin menu's TOOLS tab (F1) shows your position and copies it.
-- One point: everyone spawns there. Several: chosen in the VI-MPFreeroam menu (or a random one without it).
Config.Spawns = {
    { name = 'Spawn 1', x = -2263.89, y = -651.38, z = 10.16, heading = 3.96 },
    { name = 'Spawn 2', x = -2274.68, y = -748.57, z =  9.97, heading = 6.06 },
    { name = 'Spawn 3', x = -2274.09, y = -884.41, z = 10.16, heading = 5.60 },
    { name = 'Spawn 4', x = -2149.49, y = -924.94, z = 10.16, heading = 0.07 },
}

-- After a death, VI-MP brings the player back to their spawn point (false: to the server's arrival point).
Config.OnRespawn = true
