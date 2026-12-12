-- VI-MP spawn points: where players appear after the loading screen and after each death.
-- Edit config.lua: one point (everyone goes there) or several (the VI-MPFreeroam menu lets the player choose;
-- without it, a random one). Add "ensure VI-MPSpawn" to server.cfg.
fx_version 'cerulean'
game 'gta6'

author 'VI-MP'
description 'Spawn points'
version '1.0.0'

shared_script 'config.lua'
client_script 'client/main.lua'
server_script 'server/main.lua'
