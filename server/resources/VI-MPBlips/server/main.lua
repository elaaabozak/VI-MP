-- VI-MP blips, on the server: nothing to do but say what is set.
print(('VI-MPBlips: %d icon%s, minimap %s'):format(#Config.Blips, #Config.Blips == 1 and '' or 's', Config.Minimap ~= false and 'on' or 'off'))
