# Infinite Warfare zombies cheats (PS4, v1.25)

A cheat menu for all five zombies maps: infinite money, UFO mode, Pack-a-Punch 2 and wonder weapons.

These cheats are a game script, not a GoldHEN cheat file, because the game keeps money, Pack-a-Punch levels and weapons in its scripts. You load the script with the [MAG GSC Injector](https://whatwhatboy.com/console/mods/ps4/call-of-duty/infinite-warfare), a separate Windows program made by other people. It supports CUSA04762 with update 1.25.

## Load it

1. Start the game on the PS4 with GoldHEN and its BinLoader (port 9090) on. Go to the zombies lobby, not into a match.
2. Open the injector's Infinite Warfare tool on the PC. Enter the PS4's IP, click **Envoyer ps4debug**, wait for the notification on the PS4, then click **Connecter**.
3. On the GSC page choose **Zombies Spaceland** and pick `iw_zombies_cheats.gscbin` in the `.gscbin` field. If you leave the field empty, the injector loads its own menu instead.
4. Click **Injecter**, wait for the confirmation, then start a private match as host.

About ten seconds into the match the screen shows "Cheats ready: L2 + R3".

## Controls

| Button | Menu | UFO mode |
|---|---|---|
| L2 + R3 | Open | Open the menu |
| L2 / R2 | Up / down | |
| Square | Select | Hold to fly faster |
| R3 | Close | |
| Left stick | | Fly where you look |
| X | | Go up |

## Cheats

- **Infinite money** keeps your wallet at the game's limit, 999,999.
- **UFO mode** flies through walls. Turn it off in open space, or you can get stuck.
- **Pack-a-Punch 2 all weapons** upgrades every player's weapons twice, and lets the Pack-a-Punch machine do the second upgrade. The four Spaceland wonder weapons only have one upgrade.
- **Wonder weapons** depend on the map:

| Map | Weapons |
|---|---|
| Zombies in Spaceland | Dischord, Face Melter, Head Cutter, Shredder (all Pack-a-Punched), Forge Freeze |
| Rave in the Redwoods | The four harpoon guns |
| Shaolin Shuffle | Nunchucks and Katana (Pack-a-Punch 2) |
| Attack of the Radioactive Thing | Cutie, fully built |
| The Beast from Beyond | Venom-X (Pack-a-Punch 2) |

## Change it

Edit `iw_zombies_cheats.gsc`, then compile it with [gsc-tool](https://github.com/xensik/gsc-tool), or with the compile card in the injector:

    gsc-tool -m comp -g iw7 -s ps4 iw_zombies_cheats.gsc
