-- VI-MP health: a health bar on screen, and who killed whom in the chat. /stats: kills and deaths.
-- Add "ensure VI-MPHealth" to server.cfg.
fx_version 'cerulean'
game 'gta6'

author 'VI-MP'
description 'Health bar and kill feed'
version '1.0.0'

shared_script 'config.lua'
client_script 'client/main.lua'
server_script 'server/main.lua'
