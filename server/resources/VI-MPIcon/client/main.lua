-- VI-MP server logo, in each player's game: asks the server for the picture, shows it top right.
RegisterNetEvent('VI-MPIcon:logo', function(pixels, width, height)
    SetOverlayImage('logo', pixels, width, height, Config.Right, Config.Top,
        { height = Config.Height, alpha = Config.Alpha, align = 'right' })
end)

TriggerServerEvent('VI-MPIcon:get')
