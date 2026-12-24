BuildSwap 1.0.0 for Dark Souls II: Scholar of the First Sin
===========================================================

Five builds for one character, each with its own gear, spells and stat
allocation. Soul level and souls are shared.

OFFLINE ONLY. While the mod is installed the game cannot go online: the mod's
dinput8.dll blocks the network before the game starts. Do not play online with
characters used with the mod even after removing it: you can be banned.
The mod writes to the game's ordinary saves, so back them up first.

REQUIREMENTS
Steam version of Scholar of the First Sin, build 9527516. On any other version
the mod shows a message and stays off. No other mods or programs are needed.

INSTALL
1. Close the game and back up your saves: %APPDATA%\DarkSoulsII
2. Extract the whole archive and run Install.cmd.
   If the game is not found: Install.cmd -GameFolder "full path to the Game folder"
3. Start the game through Steam as usual: the mod starts by itself.
Install.cmd adds dinput8.dll and the BuildSwap folder to the Game folder.

IF THE GAME FOLDER ALREADY HAS dinput8.dll
It belongs to another mod, and the installer does not replace it.
- Mod Engine (modengine.ini lies next to it, for example from a randomizer):
  BuildSwap starts through it and changes one line of modengine.ini,
  chainDInput8DLLPath. The old file is kept in the install-backup folder next to
  the builds, and removing the mod puts the line back.
- Any other mod: the installation stops and changes nothing.
If you had an early test version with Mod Engine, just run Install.cmd. If you
do not need Mod Engine any more, first delete dinput8.dll, modengine.ini and
ds2s_memfix.dll from the Game folder.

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
Saves, the builds folder and other mods stay. Reinstalling brings the builds
back. After the removal the game can go online again.
If you delete a character and create a new one with the same name, class and
slot, first move its file out of BuildSwap-DS2\shared-level-profiles.

IF THE MOD DOES NOT START
The reason is in the Windows message and in %LOCALAPPDATA%\BuildSwap-DS2\BuildSwap.log.
Neither the mod nor a message: an antivirus may have deleted dinput8.dll from the
Game folder. The game then runs without the mod AND ONLINE. Close it, restore the
file from the quarantine or run Install.cmd again.
After a game update do not level up until a new mod version is out.

Licenses of third-party code: the LICENSES folder.
