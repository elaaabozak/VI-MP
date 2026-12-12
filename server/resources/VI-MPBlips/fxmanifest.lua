fx_version 'cerulean'
game 'gta6'

name 'VI-MPBlips'
description 'VI-MP: the server\'s own icons on the map and minimap, and the minimap on or off'
version '1.0.0'

shared_script 'config.lua'
client_scripts { 'client/*.lua' }
server_scripts { 'server/*.lua' }
dependency 'VI-MPServer'
