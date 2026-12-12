-- VI-MP free roam: at every spawn and respawn a small menu lets the player pick a character, a vehicle
-- and a weapon, then play. F3 opens it again. Other players show on the map.
-- Add "ensure VI-MPFreeroam" to server.cfg (remove the line to turn it off).
fx_version 'cerulean'
game 'gta6'

author 'VI-MP'
description 'Free roam spawn menu: character, vehicle, weapon; players on the map'
version '1.0.0'

shared_script 'config.lua'
client_script 'client/main.lua'
server_script 'server/main.lua'
