VI-MP DEDICATED SERVER
======================

EN - A VI-MP server without the game: copy this whole folder to any Windows PC or server
(Windows 10 / 11, or Windows Server 2016 or newer, 64-bit). Nothing else to install.

  Start Server.bat      starts the server (no questions: the settings are in server.cfg)
  Launch Server.exe     the server itself (run it by hand for the setup questions)
  server.cfg            made at the first start: name, description, country, port, password,
                        max players, loading screen... Edit it, then restart the server.
  resources\           the server's scripts (Lua): "ensure <name>" in server.cfg
  loading\              the default loading screen: default.jpg (picture), default.mp3 (music)
  logs, bans.txt, server.id   made by the server (keep server.id: it is the server's identity)

Open the server's TCP port (30120 by default) in the firewall and, at home, forward it in the
router. Players join with your public IP: <ip>:30120 (or from the server list when public = 1).
Type "help" in the server's window for the console commands (kick, ban, say...).
Linux: not native; it runs under Wine.

FR - Un serveur VI-MP sans le jeu : copiez ce dossier entier sur n'importe quel PC ou serveur
Windows (Windows 10 / 11, ou Windows Server 2016 ou plus récent, 64 bits). Rien d'autre à installer.

  Start Server.bat      démarre le serveur (sans questions : les réglages sont dans server.cfg)
  Launch Server.exe     le serveur (lancez-le à la main pour les questions d'installation)
  server.cfg            créé au premier démarrage : nom, description, pays, port, mot de passe,
                        joueurs max, écran de chargement... Modifiez-le puis redémarrez le serveur.
  resources\           les scripts du serveur (Lua) : « ensure <nom> » dans server.cfg
  loading\              l'écran de chargement par défaut : default.jpg (image), default.mp3 (musique)
  logs, bans.txt, server.id   créés par le serveur (gardez server.id : c'est l'identité du serveur)

Ouvrez le port TCP du serveur (30120 par défaut) dans le pare-feu et, chez vous, redirigez-le dans
la box. Les joueurs rejoignent avec votre IP publique : <ip>:30120 (ou via la liste des serveurs
si public = 1). Tapez « help » dans la fenêtre du serveur pour les commandes (kick, ban, say...).
Linux : pas en natif ; il fonctionne avec Wine.
