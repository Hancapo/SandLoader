SandLoader for GTA V
====================

SandLoader loads mods from its "SandLoader\mods" folder without touching the
game's own files. Your original archives stay untouched; SandLoader serves the
modded files to the game while it runs. Remove SandLoader and the game is stock
again.

Use mods in Story Mode only. Modded files in GTA Online can get you banned.


What you need
-------------
* GTA V Enhanced or GTA V Legacy (PC).
  Enhanced 1.0.1158.16 also gets the in-game Mods tab and loading-screen
  progress text. Other versions load mods normally without those two extras.
* An ASI loader, for example Ultimate ASI Loader:
  https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases
  Put its 64-bit dinput8.dll next to the game's .exe.


What's in this package
----------------------
    SandLoader.asi        the loader
    SandLoader.ini        settings
    SandLoader\           SandLoader's folder:
      mods\                 your mods go here
      SandLoaderConvert.dll converts GTA V Legacy models/textures/maps for
                            Enhanced (optional; only in packages built with it)
    examples\             an example mod.json


Installing
----------
Close the game and copy SandLoader.asi, SandLoader.ini and the SandLoader
folder into the game folder (where GTA5_Enhanced.exe or GTA5.exe is). When
updating, keep your own SandLoader.ini and SandLoader\mods instead of
overwriting them.

The game folder should then look like this:

    GTA5_Enhanced.exe
    dinput8.dll           (your ASI loader)
    SandLoader.asi
    SandLoader.ini
    SandLoader\
      mods\
      SandLoaderConvert.dll (optional)

SandLoader also writes SandLoader.log next to SandLoader.asi and keeps its
cache in SandLoader\cache.

Updating from an older SandLoader: mods now go in SandLoader\mods, not in the
game's mods folder. Move your mods there (leave the game's mods folder alone if
it belongs to OpenIV). Until you do, SandLoader.log warns about it (SL199).
Delete the old SandLoaderConvert.dll next to the game .exe; the one in the
SandLoader folder is used now. The first launch after the update is slower
because the cache is rebuilt; the old .tmp and SandLoader.live folders are no
longer used and can be deleted.


Adding mods
-----------
Inside SandLoader\mods, files use the same path they have in the game folder.
Archives (.rpf) are written as folders, and you can go inside archives within
archives.

The easiest way is one folder per mod (a "package"), with a mod.json file:

    SandLoader\mods\
      My Graphics Mod\
        mod.json
        resources\preview.png                         (optional menu image)
        update\update.rpf\common\data\visualsettings.dat
      Better Cars\
        mod.json
        update\x64\dlcpacks\bettercars\dlc.rpf

A minimal mod.json only needs a name; see examples\My Graphics Mod\mod.json for
all fields (name, version, author, description, image, types). A folder
without mod.json is not a package: its name would become part of the game path
and its files would not end up where you expect.

What a mod can do:
* Replace a file inside an archive (like visualsettings.dat above).
* Add new files to an archive.
* Replace a whole archive (put the .rpf file itself at its game path).
* Add DLC packs as a packed dlc.rpf file at update\x64\dlcpacks\<name>\dlc.rpf.
  They are registered automatically; you don't need to edit dlclist.xml.
* Add DLC packs unpacked: make dlc.rpf a folder and put the pack's files in it.

    SandLoader\mods\
      Better Cars\
        mod.json
        update\x64\dlcpacks\bettercars\dlc.rpf\setup2.xml
        update\x64\dlcpacks\bettercars\dlc.rpf\content.xml
        update\x64\dlcpacks\bettercars\dlc.rpf\x64\vehicles.rpf\car.yft
        update\x64\dlcpacks\bettercars\dlc.rpf\common\data\handling.meta

  Inside the pack, a folder named <name>.rpf (like vehicles.rpf above) becomes
  an archive; folders can also contain packed .rpf files. At startup SandLoader
  packs the folder into a real dlc.rpf (stored in SandLoader\cache\loosedlc),
  registers it like a packed pack and reuses it on later launches until a file
  changes. The log warns if setup2.xml or content.xml is missing or content.xml
  lists an archive the pack doesn't have; a pack that can't be packed is
  skipped and the rest of your mods still load. This only works for new packs,
  not for packs the game already has (edit those as usual). Unpacked packs are
  new and less tested than packed ones, especially on Enhanced. Turn them off
  with [Loader] LooseDlc=0.

Mods made for the old game with unencrypted ("OPEN") archives, for example
from OpenIV, now work on Enhanced: Enhanced can't read such archives (the game
used to crash when it loaded one), so SandLoader rebuilds them once into
SandLoader\cache\rebuilt in the format the game expects, converting Legacy
models and textures inside them (see below). The first launch with such a mod
is slower (a large DLC pack can take a while); later launches reuse the
rebuilt archive until the mod changes. Your mod files stay untouched, and on
GTA V Legacy nothing is rebuilt. If an archive can't be rebuilt, SandLoader.log
says why (SL590) and that archive is not loaded, so the game doesn't crash; the
rest of your mods still load.

Files placed directly in SandLoader\mods (not in a package folder) still work,
at the lowest priority. Don't put readme or other stray files there: every
file in SandLoader\mods is treated as a game file.

Collisions (.ybn), navmeshes (.ynv) and path nodes (.ynd) now work on both
editions (before, a mod replacing one was refused).

Legacy mods on Enhanced: models, textures and animations (.ydr .ydd .yft .ytd
.ycd), collisions (.ybn), maps (.ymap .ytyp), navmeshes (.ynv) and paths
(.ynd) made for GTA V Legacy are converted to Enhanced automatically when
SandLoader\SandLoaderConvert.dll is there; files already made for Enhanced are
used as they are. The first launch after adding such a mod is slower; later
launches reuse the converted files (in SandLoader\cache\buildcache). If a
file can't be converted, SandLoader.log says why (SL196). A map file (.ymap,
.ytyp) is then used as it is. Any other file is not used: with only loose
files in SandLoader\mods, just that file is skipped; with mod packages
(folders with mod.json), that launch's package changes fall back to the
game's own files (SL191); an unpacked DLC pack with such a file is skipped.
Particle files (.ypt) can't be converted. Without SandLoaderConvert.dll (or
with conversion off), Legacy models, textures and animations are skipped as
before, while collisions, maps, navmeshes and paths are used unconverted
(SL197 in the log) and may not work correctly in the game. Turn conversion off
with [Loader] ConvertLegacyAssets=0.
Converted files are made by an automatic tool and may not look exactly like
the original; on GTA V Legacy nothing is converted. handling.meta is replaced
as a whole file, not merged.

Restart the game after adding, removing or changing mods.


Turning mods on and off, and load order
---------------------------------------
Each package can have its own section in SandLoader.ini. Use the folder name,
not the name inside mod.json:

    [Mod:My Graphics Mod]
    Enabled=1
    Priority=100

* Enabled: 1 = on (default), 0 = off.
* Priority: when two mods change the same file, the higher number wins.
  Default is 100. On a tie, the folder name that comes later alphabetically
  wins. Loose files directly in SandLoader\mods have priority 0.

On/off values accept 1/0, true/false, yes/no or on/off.

On Enhanced 1.0.1158.16 the pause menu also has a Mods tab (after Settings)
listing your packages. Select a mod to switch it on or off:

* Graphics/weather mods switch live, without restarting.
* Simple map mods switch live too (experimental): mods that only replace
  existing map files (.ymap) of the base game or an installed DLC with an
  edited copy, plus the textures and models (.ytd .ydr .ydd) those maps use.
  The map must keep its name, parent map and kind, and must not grow beyond
  its original area. Go somewhere else first: the switch only works while the
  area's map types are not loaded, so use it far away from the place the mod
  changes (another part of the map), then travel there.
  If the area is still in use the switch is undone after about 15 seconds and
  the details say "move away from the area and try again".
* Collision edits switch live with their map mod too (experimental): a mod
  that replaces an existing collision file (.ybn, also hi@ files and an
  interior's own collision) with an edited copy, for example a wall or ramp
  added in CodeWalker. The file must keep its name, stay a normal collision
  file and must not reach outside the area of the original collision. An
  interior's collision switches only while nobody uses that interior (the
  row says "Waiting: ..." and gives up after about a minute without changes).
  Standing on the collision being switched you may fall through the ground
  for a moment until it streams back in; vehicles and props there may drop
  too. New, removed or renamed collision files still need a restart.
* New interior (MLO) mods switch live too (experimental), when the mod is one
  unpacked DLC pack (folders update\x64\dlcpacks\<pack>\dlc.rpf\...) that
  only adds its own interior: its maps, map types (.ytyp), collisions,
  textures and models, a _manifest.ymf, content.xml and setup2.xml. The mod
  must use its own file names, place one interior per map, have no LOD
  lights, and every collision must be the interior's own or grouped with its
  map. The Mods tab says why when a mod does not qualify.
  Such a mod is always loaded when the game starts, even when it is off: an
  off interior mod is simply hidden (nothing to see, nothing to walk into).
  Adding or removing the mod's files still needs a restart.
  It switches wherever you are. Turning one off only waits while the game
  still has the interior loaded (for example while you stand in it or look
  into it); the row then says "Waiting: ..." and gives up after about a
  minute without changing anything.
* DLC map packs like the_goat switch live too (experimental): a mod that is
  one unpacked DLC pack (update\x64\dlcpacks\<pack>\dlc.rpf\...) whose
  maps are switched in by the pack's own "map change sets" (content.xml /
  setup2.xml GROUP_MAP_SP). Such a mod is always loaded when the game starts,
  even when it is off; off means its maps are not applied, so the area looks
  like the base game. Switching shows only a small busy spinner in the bottom
  right ("Applying <mod>..." or "Removing <mod>..."), no loading screen; the
  picture freezes for a moment (about a second or two) while the game rebuilds
  the area. It switches wherever you are, even inside the mod's interior or
  right next to it; standing in the changed area you may drop through the
  ground or get moved out of a removed interior until the area streams back.
  Only while the game itself is busy (another map change, a loading screen,
  a faded screen or cutscene, the Rockstar Editor) the row says "Waiting: ..."
  and gives up after about a minute without changing anything.
  The Mods tab says why when a pack does not qualify (for example when
  another mod replaces the same map files).
* Edited base-game interiors switch live when the mod keeps the interior in
  the same place (same interior, position and rotation) and only changes its
  contents, its default entity sets or a map type file (.ytyp) that is not
  loaded permanently. Like interior mods, it waits while the interior is still
  loaded or in use.
* These map mods still need a restart: new map files or maps added to an
  area, moved or replaced interiors, new/removed/renamed collisions (.ybn) or
  collisions that grow beyond the original area, permanently loaded
  map types, _manifest.ymf changes, lights/LOD-light maps, occluders,
  grass/prop instances, maps that scripts switch on and off (IPLs, the
  island), and DLC map packs other than the interior and map-change-set
  packs above.
* Other mods are switched for the next launch: the row shows On (restart) or
  Off (restart) and the details say "Takes effect after restarting the game".
  Select it again to undo. The choice is saved as Enabled in SandLoader.ini.
* Unavailable means the mod cannot be switched there (for example a broken
  mod.json); see SandLoader.log.


Other settings (SandLoader.ini)
-------------------------------
    [Experimental]
    LoadingScreenProgress=1   show which files are being patched on the loading
                              screen (Enhanced 1.0.1158.16 only)
    [Log]
    Level=info                info, or debug for a very detailed log
    [Cache]
    Persistent=1              remember prepared mod files between launches so
                              later starts are much faster
    [Loader]
    LooseDlc=1                pack unpacked DLC packs (0 = ignore them)
    ConvertLegacyAssets=1     convert Legacy models/textures for Enhanced
                              (needs SandLoader\SandLoaderConvert.dll; 0 = off)
    RebuildOpenArchives=1     rebuild old unencrypted (OPEN) archives so
                              Enhanced can load them (0 = off; Enhanced then
                              crashes on such archives)

If SandLoader.ini is missing, SandLoader creates a default one at startup.


Troubleshooting
---------------
* Nothing happens in game: make sure the ASI loader (dinput8.dll) is next to the
  game .exe, and that SandLoader.log appears next to SandLoader.asi after a
  launch.
* SandLoader.log is the current launch; SandLoader.1.log is the previous one.
  Lines with WARN or ERROR, or a code ending in 9x (like SL090 or SL193), point
  to a problem. Set [Log] Level=debug for much more detail when reporting a bug.
  Unpacked DLC packs: SL104 = pack found, SL105 = pack ready, SL194 = something
  in the pack looks wrong, SL195 = pack skipped (the line says why).
  Old (OPEN) archives on Enhanced: SL500 = archive rebuilt (or reused), SL501 =
  the game loaded it, SL590 = it could not be rebuilt and is not loaded.
  Legacy conversion: SL106 = file converted, SL107 = summary, SL196 = a file
  could not be converted, SL197 = SandLoader\SandLoaderConvert.dll missing or
  not usable.
  Mods tab: SL109 = a choice for the next launch was saved, SL198 = it could
  not be saved (SandLoader.ini read-only or in use).
  Interior mods: SL411 = an interior mod was checked at startup (the line says
  whether it switches live and why not), SL412 = an interior was switched on
  while the game loaded, SL413 = a switch was requested, SL414 = it was done,
  SL415 = it was undone, SL493/SL494 = interiors only switch after a restart
  (the line says why), SL495 = a switch failed or timed out, SL496 = an
  interior could not be shown at load.
  Collision edits: SL430 = collision switching is available, SL431 = the
  collisions of an archive were checked, SL432/SL433 = they were released and
  drained, SL434 = their streaming bits were restored, SL435 = they loaded
  again, SL436 = undone, SL438 = collision edits only switch after a restart
  (the line says why).
  DLC map packs: SL421 = a pack was checked at startup (live or why not),
  SL422 = an off pack was kept off while the game loaded, SL423 = a switch
  was requested (or is waiting, and why), SL424 = one part of the pack was
  applied or removed (with how long the picture froze), SL425 = switched,
  SL426 = undone, SL497/SL498 = only after a restart (the line says why),
  SL499 = a switch failed or timed out.
* A mod doesn't show up: check that it is in SandLoader\mods (not the game's
  mods folder: SL199 in the log means mods were found there), that its folder
  has a mod.json and that its files use the right game paths. SandLoader.log
  lists every mod it found (SL101).
* Startup feels slow on the first launch after changing mods: that is the cache
  being rebuilt (and Legacy files being converted). Later launches reuse it.
* Something seems stuck after an update: close the game and delete the
  SandLoader\cache folder; it is rebuilt at the next launch.


Uninstalling
------------
Close the game and delete SandLoader.asi, SandLoader.ini, SandLoader.log,
SandLoader.1.log and the SandLoader folder. To keep your mods for later, move
SandLoader\mods somewhere else first. Folders left by older versions (.tmp,
SandLoader.live) can be deleted too.
