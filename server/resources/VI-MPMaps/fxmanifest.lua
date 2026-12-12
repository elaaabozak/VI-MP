fx_version 'cerulean'
game 'gta6'

name 'VI-MPMaps'
description 'VI-MP: the server\'s own map (M), with the players and the server\'s icons, instead of the game\'s pause map'
version '1.0.0'

shared_script 'config.lua'
client_scripts { 'client/*.lua' }
server_scripts { 'server/*.lua' }
dependency 'VI-MPServer'
