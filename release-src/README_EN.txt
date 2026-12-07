BuildSwap 0.4.1 for Dark Souls II: Scholar of the First Sin
===========================================================

Five builds for one character, each with its own gear, spells and stat
allocation. Soul level and souls are shared.

OFFLINE ONLY. The mod does not start unless modengine.ini has
blockNetworkAccess=1. Do not play online with it: you can be banned.

REQUIREMENTS
1. Steam version of Scholar of the First Sin, build 9527516. On any other
   version the mod shows a message and stays off.
2. Mod Engine for Dark Souls II SotFS (dinput8.dll and modengine.ini in Game).
3. ds2s_memfix.dll in Game, and in modengine.ini: chainDInput8DLLPath="\ds2s_memfix.dll"
[[FILES]]
Mod Engine and ds2s_memfix are not included: get them from their authors.
All three files (dinput8.dll, modengine.ini, ds2s_memfix.dll) come with the mod
"Dark Souls II Randomizer": https://www.nexusmods.com/darksouls2/mods/1317
Authors: Mod Engine by Katalash, ds2s_memfix by Dasaav, the randomizer by chainsboyo.
Take ONLY these three files from its archive into the Game folder. The
randomizer itself is not needed. If Game already has a dinput8.dll from another
mod, do not replace it, ask the person who gave you this mod first.
Check in modengine.ini:
    blockNetworkAccess=1
    useAlternateSaveFile=1
    useModOverrideDirectory=0
    chainDInput8DLLPath="\ds2s_memfix.dll"
Start the game once and make sure it works, and only then install BuildSwap.
An antivirus may delete dinput8.dll or the mod files: check that they are there.
useAlternateSaveFile=1 uses a separate save file: old characters are not visible
in it. For the first time create a new one.
[[/FILES]]

INSTALL
1. Close the game and back up your saves: %APPDATA%\DarkSoulsII
2. Extract the whole archive and run Install.cmd.
   If the game is not found: Install.cmd -GameFolder "full path to the Game folder"
3. Start the game through Steam as usual: the mod starts by itself.
Install.cmd changes one line of modengine.ini, chainDInput8DLLPath. The old file
is kept in %LOCALAPPDATA%\BuildSwap-DS2\install-backup.

HOW TO PLAY
- Bonfire -> "Build Sets": gear of every build, rename, clear.
- Keys 1-5 outside menus switch builds. Ctrl+Alt+B: next build.
  A press during an attack is remembered: the build changes when the swing
  ends (a press waiting longer than 5 seconds is dropped).
- Health keeps its percentage on a switch: a build with different Vigor
  neither costs nor restores health.
- Emerald Herald: stats of the worn build and shared level purchases.
- Build 1 takes what the character already has. Builds 2-5 start with ones in
  every stat and all points free.
- A build with a sold, dropped or used-up item cannot be worn. Open and close
  its "Equipment" at a bonfire: the missing item leaves the build.

IF YOU PLAYED WITHOUT THE MOD
The mod asks at a bonfire, in "Build Sets": "Add Play Without Mod?". "Yes" writes
the new stats and gear into the active build and adds shared levels if you gained
any. The character's stats, souls and items are not changed.
A respec (Soul Vessel) without the mod is not supported: respec only with it.

WHERE BUILDS ARE STORED
%LOCALAPPDATA%\BuildSwap-DS2. Removing or updating the mod or game keeps them.
Back this folder up TOGETHER with your saves: both must be from the same moment.
Another folder: DataFolder in Game\BuildSwap\BuildSwap.ini.

UNINSTALL
1. With every character switch to BUILD 1 and quit through the game menu.
   Otherwise the character keeps another build's stats.
2. Close the game and run Uninstall.cmd. It checks build 1 itself.
Mod Engine, memfix, saves and the builds folder stay. Reinstalling brings the
builds back.
If you delete a character and create a new one with the same name, class and
slot, first move its file out of BuildSwap-DS2\shared-level-profiles.

IF THE MOD DOES NOT START
The reason is in the Windows message and in %LOCALAPPDATA%\BuildSwap-DS2\BuildSwap.log.
After a game update do not level up until a new mod version is out.

Licenses of third-party code: the LICENSES folder.
