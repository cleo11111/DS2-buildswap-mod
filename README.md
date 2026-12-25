## Info

A mod for Dark Souls II: Scholar of the First Sin that lets you keep five builds, switch between them on the go and change them at a bonfire. Each build has its own gear, spells and stats. Soul level and souls are shared.

> [!WARNING]
> **Offline only.** While the mod is installed, the game cannot go online.
>
> Back up your saves before installing. Playing online with characters used with the mod, even after removing it, is at your own risk: you can be banned.

## Installation

1. Back up your saves.
2. Download the archive from [Releases](https://github.com/cleo11111/DS2-buildswap-mod/releases/latest).
3. Extract the whole archive and run `Install.cmd`.
4. Start the game through Steam.

If the game folder already has Mod Engine, the installer keeps it and starts the mod through it. If it has another mod's `dinput8.dll`, the installation stops and changes nothing.

## How to use

| Action | How |
|---|---|
| Switch builds | Keys `1`–`5` |
| Next build | `Ctrl+Alt+B` |
| Change gear, rename or clear a build | Bonfire → "Build Sets" |
| Change the stats of the current build, buy levels | Emerald Herald |

## Uninstalling

1. Switch every character to build 1 and quit through the game menu. Otherwise the character keeps another build's stats.
2. Close the game and run `Uninstall.cmd`.

After the removal the game goes online again. Playing online with characters used with the mod is at your own risk: you can be banned. It is safer to restore your save backup before starting the game.

## If something goes wrong

If the mod does not start and shows no message, your antivirus may have deleted `dinput8.dll`. Close the game right away, because without this file it goes online. Then restore the file or run `Install.cmd` again.

Found a bug? Open an [issue](https://github.com/cleo11111/DS2-buildswap-mod/issues) and attach `BuildSwap.log` from the mod's folder.

## License

[MIT](LICENSE). The mod also uses [MinHook](https://github.com/TsudaKageyu/minhook) (BSD-2-Clause) and item names from DS2S-META (MIT). Their licenses are in `third_party`.
