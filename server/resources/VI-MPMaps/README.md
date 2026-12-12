# VI-MPMaps

The server's own map: **M** opens it in the game, with every player (and their name), your position and the
server's icons from `VI-MPBlips`. It replaces the game's pause map, whose icons cannot be hidden online
(`Config.DisableGamePauseMenu = true` keeps the game's one closed).

In the map: arrows move it, **Page Up / Page Down** (or **+ / -**) zoom, **Home** goes back to you, **M** or **Esc** closes it.

## The map picture (not included)

This resource does not come with a map picture: put your own **`map.jpg`** (or `.png`) in this folder.
A map of the game's world is the game's art: do not put it in a public repository (it is in `.gitignore`).

`Config.Calibration` in `config.lua` tells where the game's positions fall on the picture. The values given
fit a 1240 x 1640 picture of the whole of Leonida (north up, 12.2 game units per pixel). For another picture,
find two places on it and in the game (`/pos`) and work out `OriginX`, `OriginY` and `UnitsPerPixel`:

    px = OriginX + x / UnitsPerPixel
    py = OriginY - y / UnitsPerPixel

## Icons

Small pictures for the map: put `.png` files (transparent background, about 64 x 64) in the `icons` folder and
name them in `Config.Icons` (`spawn = 'icons/spawn.png'`). The point is the picture's bottom centre (a pin's tip).
`Config.SpawnIcon` shows VI-MPSpawn's points with one; an icon line of `VI-MPBlips` can use one with
`mapIcon = 'name'`. Without an icon, a small mark is drawn instead. `icons/spawn.png` (a pink pin) comes with this resource.

The server sends the picture to each player once (up to 1024 pixels high, `Config.ImageHeight`).
Without a picture, the server console says so and the map shows "This server has no map picture".
