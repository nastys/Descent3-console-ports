# Descent 3 for the Dreamcast

A port of the game to the Sega Dreamcast, using [KallistiOS](https://github.com/KallistiOS/KallistiOS).

## Status

The demo, all levels of the retail game and all of Mercenary load and run in the Flycast emulator with the **16 MB of
memory** of an unmodified console, with scripts, lightmaps, cockpit, HUD, music and sounds.

- A scripted controller has gone from the main menu through the training level and the briefing into retail level 1. It
  visited the level's rooms while firing, saved, loaded, quit to the menu, and loaded again after a power cycle.
- On a real console with a GDEMU, the demo and the retail version start, load level 1 and can be played. Flycast doesn't
  copy the speed of the graphics chip or the disc drive, so it says nothing about how smooth the game is there.
- If the disc can't be read, the game waits, opens the file again and keeps trying for 10 seconds before it gives up with a
  message.
- If the game hangs, hold A, B, X, Y and Start for two seconds. A dark green screen then shows what each thread is doing. It
  stays until the console is turned off, so what wasn't saved is lost.
- If the game crashes or gives up, a dark red screen shows where. `sh-elf-addr2line -Cfipe Descent3.elf <PC> <PR> <stack...>`, with
  the `Descent3.elf` of the same build, turns those numbers into lines of code.
- **The big levels need up to twice the memory there is.** What hasn't been used for a while is compressed, see
  [Virtual memory](#virtual-memory). The game stops for a moment when it needs much of that at once, such as after entering
  a new area. Each level has been visited for a minute or two by a scripted controller, not played through.
- The screen of a VMU shows the shield gauge of the first Descent: the ship in a ring that gets fainter with the shields.
  On its left are a bar and a number for the energy (E), and on its right the number of the shields (S), which blinks if it
  is low, below that of the afterburner, which has the bar at the edge. Below are the primary and the secondary weapon with
  their ammunition. (The pictures and letters are drawn with `#` in `vmu_screen.cpp`.)
- A box says "Saving..." while a game or the settings are written to a card, and which one not to remove.
- *Quit* in the main menu restarts the console.
- Movies play in the emulator with every frame and the exact sound. They need 565 KB a second from the disc. If the console
  can't keep up, it leaves out frames. Start, A, B or X skips one.
- Not tested yet: playing a level through as a person would, a real CD-R, and a real SD card (only one simulated in the
  emulator).
- Multiplayer has only been tried between emulated consoles, and with a PC as the server, on a simulated network. No real
  network adapter or modem has been tried. See [Multiplayer](#multiplayer).
- The rumble pack gets the right commands in the emulator, but how they feel hasn't been tried.
- Split screen and the 3D pictures have only been tried in the emulator too: not with two people, a 3D TV or red-cyan
  glasses.

## Checking for what emulators allow

Flycast allows misaligned memory accesses, which stop a real console. To find them, configure a separate build with
`-DCMAKE_CXX_FLAGS=-fsanitize=alignment` (and the same for C), link in a `__ubsan_handle_type_mismatch_v1()` that prints
where it was called, and run that in an emulator with 32 MB.

## Building

`setup_tools.sh` builds everything that is needed from source: KallistiOS with its compiler, zlib, plog and `HogMaker`. It
lists the packages it needs itself. That takes up to an hour or two, once. Then build the game:

    dreamcast/setup_tools.sh <tools directory>
    . <tools directory>/environ.sh
    dreamcast/build.sh builds/dreamcast
    ninja -C builds/dreamcast

With a KallistiOS that is already there, it needs C++ support and `KallistiOS/addons`. Source its `environ.sh`, and set
`HogMaker_DIR` (the directory with `HogMakerConfig.cmake`, from a normal build of this repository), `ZLIB_ROOT` (with
`zlib.h` and `libz.a`, built for the Dreamcast) and `PLOG_INCLUDE_DIR` (the headers of
[plog](https://github.com/SergiusTheBest/plog)) instead of the first two steps.

## Making a disc

Build KallistiOS's `utils/makeip` and `utils/scramble`, then:

    dreamcast/make_disc.sh builds/dreamcast <output directory> <game data directory>

The game data directory holds the files of a retail copy: `d3.hog`, `extra.hog` and so on, and `missions/` with
the `.mn3` files and `d3voice1.hog` and `d3voice2.hog`. Mercenary only needs `merc.mn3` there, as its levels are in
`extra.hog`. Multiplayer missions only show up in the menu for a multiplayer game.

The movies go in `movies/`. All of them don't fit on one disc with Mercenary, so make two:

- The main game: everything but `extra.hog` and `merc.mn3`, with `dolby1.mv8`, `intro.mve`, `level1.mve`, `level5.mve` and
  `end.mve`. There are 8 MB to spare. Of the multiplayer missions, `bedlam`, `dementia`, `frenzy` and `fury` fit, whose levels
  are in `d3.hog`.
- Mercenary: `d3.hog`, `extra.hog`, `extra1.hog`, `extra13.hog`, the voice files, `training.mn3` and `merc.mn3`, with `mi.mve`
  and `me.mve`. All multiplayer missions fit too.

Or set `OVERSIZE=1` to put everything on one disc of 1.28 GB, which is more than a GD-ROM holds. **A GDEMU
needs `image_tests = 0` in `GDEMU.INI`**, on its SD card, to accept it. It also works in Flycast. The movies are at the end of the image, so if the part past the end of a real disc
can't be read, the last of them are skipped and the game still works.

- `gdi/descent3.gdi` is for emulators and optical drive replacements.
- `cdr/descent3.cdi` is for writing a CD-R, for consoles without a drive replacement. It is only made if everything fits.

Use the script rather than putting the files on a disc yourself: it adds an index for each HOG file. Without those the
game has to find the header of every texture and sound on the disc, which made starting it take 15 times as long.

It also adds compressed versions of the textures (`.vq` files), with the C++ compiler `c++` or the one in `HOST_CXX`. They
take up about a fifth of the memory and look nearly the same, but for a few noisy ones, which are left alone. Making them
takes a moment, so they are kept in `<output>/vq`, or `VQ_CACHE`. Without these files the game uses the original textures.

The picture shown when the disc starts says that it isn't licensed by Sega, and that it uses KallistiOS. It is one of those
that come with KallistiOS's `makeip`, which allows to use them for this. Set `LOGO` to the path of an `.mr` file for another.

An `args.txt` in the game data directory can hold command line options, such as
`-mission d3.mn3 -loadlevel 2`. Nothing is written to the serial port unless `-loglevel info` is there, as that takes a
real console 87 microseconds for each character.

### Web page

`ninja -C builds/dreamcast disc_maker` makes a page (see *Release*) with which anyone can turn their copy of the game into the
GDI or CDI images, without building anything. It has the program in it, and Loki's changes for the demo from `scripts/data/demohog`
(9.5 MB together), but none of the files of the retail game or of the demo's installer. It
does everything in the browser, so it can be put on any web server or opened from a disk. In Chrome and Edge it saves
straight into a folder, and other browsers offer the finished images as downloads.

`web/disc_maker.js` does the same as `hog_index.py`, `vq_tool.cpp`, `movie_tool.cpp`, `cdi_tool.cpp`, `scramble` and genisoimage, so a change to
one of those formats has to be made there too. The `.idx`, `.vq` and `.cdi` files it makes are the same to the byte, and so are
movies compressed to the same size.

The page and every disc have the credits and licenses in them (`CREDITS.TXT`, made from `CREDITS.txt` and `licenses/`),
as KallistiOS and others ask for that. Whoever publishes them has to offer the source code of the program in it, as the
GPL demands: `DC_SOURCE_URL` adds a link. It works with the files of the Steam release. The names on the original
CDs (`merc.hog`) are known too, but that hasn't been tried.

It makes the demo's images too, from an installer that doesn't have to be installed or run: Demo 2 for Windows
(`descent3demo2.exe`, 38,149,632 bytes) or Loki's demo for Linux (`descent3-demo.run`). Both have the same `d3demo.hog`. The
first demo for Windows doesn't work. An installed demo's `d3demo.hog` does.

### Release

    cmake -DDC_SOURCE_URL=<address> builds/dreamcast
    ninja -C builds/dreamcast release

This builds the program if it has to, and then `release/descent3-disc-maker.html` in the build directory, which is
the file to publish. It needs `utils/makeip` as well. The address should be that of the version's source code, such as its
tag.

GitHub Actions does the same (`.github/workflows/dreamcast.yml`) for every push and pull request. The page is in the
`Descent3_Dreamcast` artifact of the run, with the symbols for the numbers on the crash screen. Pushing a tag makes a draft
release with both. The first run takes long, as it builds the compiler, which is then kept for the next ones.

Disc images of the retail game have its files in them, so those aren't for publishing. To make the demo's CDI without the page,
set `-DDC_DEMO_INSTALLER=<path of descent3-demo.run>` and build the target `demo_cdi`, which needs
`utils/scramble` too. `demo_data.py` tells where to find that installer.

### CD-R

A CD-R of 80 minutes holds 713 MB, so the game needs several. Each one is complete, with no changing of discs:

- The main game: `d3.hog`, `extra1.hog`, `extra13.hog`, `d3.mn3`, `d3_2.mn3`, `training.mn3` and the voice files, with
  `dolby1.mv8`, `intro.mve`, `level1.mve`, `level5.mve` and `end.mve`.
- Mercenary: `d3.hog`, `extra.hog`, `extra1.hog`, `extra13.hog`, `merc.mn3`, `training.mn3`, the voice files, the extra
  missions, and `dolby1.mv8`, `mi.mve` and `me.mve`.
- The demo.

The movies of the main game are too large for a CD-R. If a disc only lacks room for its movies, `movie_tool.cpp` compresses them
further, to about a third, so that they fill what is left. They keep every frame, their size and their sound, but lose some
detail. This takes some minutes, and the results are kept with the compressed textures (`VQ_CACHE`). The GDI images have the
originals.

Write the `.cdi` file with a program that knows the format, such as ImgBurn with the pfcToc plug-in or DiscJuggler for
Windows, at a low speed. Copying the file onto a disc doesn't work. The console starts the disc by itself if it was made
before about November 2000. Later ones don't start any CD-R.

The outer part of a disc is read faster, so if there is room, the image starts with zeros that push the game outwards. That
makes it 750 MB or more. `CDR_NO_PADDING=1` leaves them out. A CD-R is still slower than a GD-ROM or a drive replacement,
so levels take longer to load, and the game may stop more often while it reads.

The images start and play in Flycast, but haven't been written to a real disc yet.

## Controls

| In play | |
|---|---|
| Stick | Turn |
| Right / left trigger | Fly forward / back |
| D-pad | Slide |
| A / B | Primary / secondary weapon |
| X | Afterburner |
| Y (tap) | Flare |
| Y + A / Y + B | Next primary / secondary weapon |
| Y + X | Headlight |
| Y + D-pad left / right | Choose an item |
| Y + D-pad up | Use the item |
| Y + D-pad down | Drop a countermeasure |
| Y (hold) + stick left / right | Roll |
| Y + left / right trigger | Next left / right small view: rear mirror, Guide-Bot, markers, off |
| Y + Start | Guide-Bot menu |
| Start | Pause menu: Guide-Bot, weapons and items, views and more, save, load, automap, TelCom, options, quit |

Menus have no pointer. The D-pad or the stick chooses, A or X confirms, B goes back, and the triggers scroll a page. Left
and right change a slider. *Options*, *Config*, *Joy/Mouse* sets the buttons: choose the box, press A, then the button. The
`?` beside it clears it. A Dreamcast keyboard and mouse in any port work too, with the controls of the original.

A rumble pack in the controller shakes when the ship is hit, when it bumps into something, when something explodes
nearby, when some weapons fire, and longest when the ship explodes. This is the force feedback of the original, which only
lacked the effects for losing shields, for bumping into robots and for the ship's explosion. To turn it off or make it
weaker, choose *Options*, *Config*, *Adjust settings*.

*Views and more* has what the original's help screen lists for a keyboard: the small views, the cockpit, the size of the
screen, markers, the lists of mission messages and recent messages, and quick save. With an SD card, it can also take a screenshot and record a demo, which *View demo* in the main menu plays.

Two more entries there are for speed. *Frame rate* shows frames per second, how long the processor and the graphics chip
need for a frame (the longer one counts), and the number of polygons. *Mine view distance* limits how far you see inside of
mines, where the render depth of the options has no effect as that is only for the terrain. Things vanish in the haze of the
room, or in the dark if it has none, before they get left out. That includes robots. Cutscenes ignore it, and show at least
the default render depth outside, as their cameras can be far from what they show.

To start at any level, hold Start while choosing New Game, or while choosing the mission in the list after it. The list of
levels then has all of them, instead of those up to the first one not finished yet. Finishing a level chosen that way
counts as progress.

Hold Start again while choosing the level to also choose the ship. All of them are offered, and the one that is highlighted
first is the one you would get otherwise. Without that, you have the ships that are normally available at that level.

Nothing has to be typed. There is one pilot, `PLAYER`, which is made the first time the game starts, and saved games are
named after their slot and level.

## Multiplayer

*Multiplayer* in the main menu asks whether to split the screen for two players at this console, or to play over the network.

### Split screen

| Ports | Player |
|---|---|
| A and C | 1 |
| B and D | 2 |

Both players have the same controls and settings. Each can use one port or both, and whatever is in the two works together:
a mouse and a keyboard, a controller with either of them, or two controllers. It doesn't matter which one is in which port,
so the second port also helps if one is broken. If a player has nothing plugged in, only they can't steer until that
changes. (While the screen isn't split, everything is for the one player, in any port.)

Nothing else is needed, not even a network adapter. The game starts like one over the network, with all nine modes. *Co-op*
plays the campaign together.

- *Split top/bottom* or *Split left/right* in the menu that Start opens says how to divide the screen. The game remembers it.
- *Second player leaves* and *Second player joins* are there too. When hosting a game over the network, the second player can
  also join, with that or with Start on a controller in port B or D while the first player has one in A or C, and others from elsewhere play along. A console that has joined
  someone else's game can't split its screen.
- Only the first player opens menus. The game goes on meanwhile, for the second player too. On the second player's keyboard,
  the keys for the ship and for choosing weapons work, but not those for the map, messages and other functions.
- The VMU displays and rumble packs in a player's controllers are for that player.
- Everything is drawn twice, so it is slower. In the emulator a frame took 40 to 60 ms instead of 30 to 40 in mines, and
  up to 115 instead of 44 in a wide open level.

### Network

This needs one of these:

- A Broadband Adapter or LAN Adapter. It gets its address from the router (DHCP), or uses the one that was set up with the
  browser that came with the console.
- The modem, which dials the number of a provider or of a PC that answers calls (such as a Raspberry Pi with DreamPi).

Start a game, or choose one from the list, which has those in the local network. For a game elsewhere, enter its
address. It is a game over TCP/IP like on a PC, so PCs with this version of Descent 3 and consoles can join each other. All
sides need the same mission. To host for others on the internet, the router has to forward the UDP port 2092 to the console.

All nine modes are there: Anarchy, Team Anarchy, Robo-Anarchy, Hyper-Anarchy, CTF, Entropy, Hoard, Monsterball and Co-op. Not
every mission works with every mode, which is up to the mission.

*Save settings* keeps the mission, the mode and all options on the memory card or SD card, and new games start with them.

The original's limit of **32 players** applies. A new game allows 8 until that is changed in *Multiplayer Options*. This is
what the emulator measured for a console that hosts, on the level BlueDevil:

| Players | Time for a frame | Memory used, of 9.8 MB |
|---|---|---|
| 1 | 32 ms | 6.7 MB |
| 32 | 47 ms | 6.7 MB |

So memory isn't what limits the number of players. The network can be: the host sends about 1.2 MB a second to 31 others,
which is too much for most internet connections and far too much for a modem. The 31 others were simulated and spread over the
level. When many of them are in view, drawing them takes longer.

### During a game

The game goes on while a menu is open. In a multiplayer game, Start has:

- *Scores*: up and down go through the list, B closes it.
- *Teams and server*: the menu of the game mode, to change teams, watch, and for the host to change the server's settings or
  remove players. The D-pad and A choose, B closes it.
- *Send a message*: one from a list, to all or the own team, or one written letter by letter.

`DC_PlayerName()` is what others see. The game asks for it the first time, and *Name* in the list of games changes it.

## Picture

Under *Options*:

- *Video* has the aspect ratio: 4:3, or 16:9 or 16:10 for a widescreen TV set to stretch the picture. These show more at the
  sides. With *Bars for 4:3 TV* the picture has the right shape on a 4:3 screen, with black bars above and below. Movies
  always keep their shape.
- *Video* also has *3D*. *L / R* puts a picture for each eye side by side, for a 3D TV or projector set to "side by side
  (half)". *Red-cyan* is for glasses with the red lens on the left, and works on any TV, though colors suffer. *3D depth*
  says how strong it is. Things a few ship lengths away appear at the distance of the screen, and closer ones in front of
  it. Menus and movies are flat. The level is drawn with half of the resolution across for each eye, and with *Red-cyan* the
  cockpit, the HUD and the menus keep all of it. It takes 1 to 3 ms more per frame in the emulator, as only the last step is
  done twice. It is off while the screen is split.
- *Video*, *Antialias*: smoother edges. The graphics chip draws twice as many pixels from left to right and mixes every two of
  them. So edges that are steep get smoother, and nearly level ones don't. It is off at first, and changes when the game is
  started again. The processor has nothing more to do, but the graphics chip has: compare its time in the frame rate display.
  The slower one of the two counts, so where the processor is, this costs nothing. It also takes about 0.2 MB of the video
  memory for textures.
- *Detail*, *Specular mapping*: highlights on shiny walls and on robots. For walls it has to be on when a level is loaded.
- *Detail*, *Bump mapping*: for robots only, as in the original. The bumps are made from the brightness of the textures, and
  take up to 512 KB of video memory.

Both effects are off at first, as they take time, and the big levels need all there is.

## SD card

With an SD card on an adapter for the serial port, in a FAT file system (not exFAT), `descent3/` has:

- `missions/`: put additional `.mn3` files here. They are listed with the others. Levels work, but the scripts of missions
  made by others are Windows, Linux or Mac programs, which can't run here. Only those of the game itself are built in.
  Textures that a mission brings along are compressed when a level is first loaded, and kept in a `.vq` file next to it, which
  can be deleted at any time.
- `demo/`: recorded demos. They take about 1 MB, plus less than 0.5 MB a minute.
- `screenshots/`: PNG files.
- The pilot, settings and saved games.

## Saving

The windows for saving and loading say where the games they list are. With an SD card, two buttons at the top switch between
it and the memory cards, and a quick save goes to the one chosen last. The pilot and settings go to the first of these that
is there when the game starts:

- An SD card on an adapter for the serial port, in `descent3/`. The card has to have a FAT file system (not exFAT). An
  adapter wired to the SCI port works too.
- A memory card (VMU). Files are compressed, but a saved game still takes 50 to 170 of its 200 blocks, depending on the
  level, so there is room for one to three. Writing one takes up to 15 seconds. There is no picture of the game in it, which would
  take 20 blocks.

## Virtual memory

`virtual_memory.cpp` uses the processor's memory management unit to provide 40 MB, which is where most of what the game
allocates and its large tables (`VM_BSS`) are. When real memory runs out, pages of 4 KB which haven't been used for a while
are compressed to about 40%, and an access to one of them unpacks it again. Up to 1000 of those that come back often are kept
in a format that takes a third more space, but is packed and unpacked in a third of the time. There is no swapping to a disc or
card: just the seek of a GD-ROM takes far longer.

- What matters for speed is how much memory **each frame** uses, rather than the total. If that is more than what is left
  for uncompressed pages, everything is compressed and decompressed in every frame, which takes seconds. So don't go through
  a whole table in each frame, and don't keep what is used often between what is used rarely.
- A slow frame must not make the next one slower. As robots reconsider things every few seconds, all of them used to be due
  after a slow frame. `ai_frame_budget` in `AImain.cpp` limits that.
- The time for a deep view mostly depends on the number of polygons, about 1 to 1.5 thousand in the largest rooms. A wall is
  two (texture and lightmap). The haze of a room used to be a third one, and now is part of the first: see
  `DC_SetPointFog()`. As the lightmap goes on top of it, the renderer makes up for the average brightness of that.
- Except in multiplayer games and demos, objects with nothing to do are only processed every 8th frame, or every 64th if they
  are far from the player (`ObjSleepCycle()`). Robots which do something but are far away and can't be seen take several
  frames' worth at once. Call `ObjWake()` for one that has to react to something.
- Whether hills hide a part of the terrain is remembered for a few frames (`HiddenByHills()` in `TerrainSearch.cpp`).
- With less than 5.5 MB for uncompressed pages, lightmaps which are the same as in the level's file are read from the disc again instead of being kept.
- What is needed to walk through the objects of a room is in `Object_summaries[]`, apart from the objects themselves. Use
  `ObjNext()` and `ObjBoxOverlaps()`.
- GCC doesn't unroll loops at `-Os`, so the operators in `vecmat_external.h` have versions for three components
  (`VM_UNROLL`), and `fast_memory.c` replaces the C library's `memcpy()` and `memset()`. A `constexpr` array in a function
  has to be `static`, or it is copied to the stack each time.
- `page_pack.cpp` compresses about as well as zlib's fastest level, but takes a fraction of the time.
- Each line of debug output takes 6 ms, whether the serial port is connected or not, so KallistiOS's routine messages are
  turned off unless there is a `-loglevel`.
- Hardware can't use virtual addresses. Give DMA memory from `memalign()`, or copy to such a buffer.
- Code that runs in an interrupt, or with interrupts turned off, must not use virtual memory.
- Video and sound memory aren't used for this. The big levels' textures and sounds don't fit in those as it is, and the
  processor reads both slowly.
- `VM_GetStats()` tells how much of everything there is.

## How it works

- `renderer/HardwarePVR.cpp` draws with the PowerVR. Lightmaps are a second, multiplied pass.
- `sdl3/` stands in for the parts of SDL3 which the engine uses.
- `dl/` loads the level scripts, which are relocatable objects on the disc, and links them to the program.
- `hog_io.cpp` reads HOG files in large blocks, and `hog_index.py` makes their indexes. These also have
  a compressed copy of the `.gam` table, which the start of the game reads several times.
- `save_file.cpp` compresses saved games while they are written, as there is no room for a whole one. The compression
  itself, similar to LZMA, is in `save_pack.cpp`. What the disc has anyway, such as the names in the tables, is left out.
- `sndlib/aica_mixer.cpp` plays sounds with the sound chip. They are kept in its memory as ADPCM. If that is
  full, sounds that haven't been played for the longest make room for others.
- Textures and lightmaps go to video memory while a level loads. Most have no copy in main memory: textures are read
  from the disc again if needed (`bm_DropPixels()`), and lightmaps and images made by the game are copied back
  (`bm_KeepInVideoMemory()`, `lm_BeforeAccess`). `lm_data()` is slow because of that, so use `lm_texel()` to read a few
  texels.
- `vq.h` describes the compressed textures. `vq_encode.cpp` makes them, both in `vq_tool.cpp`, which `make_disc.sh` runs, and
  in the game, where it leaves out the slow part that improves the result a little. `vq_files.cpp` finds them. They are never
  unpacked: a texture that is only drawn doesn't get to main memory at all, and if its pixels are needed for something else,
  the original is read. Lightmaps, procedural textures, menus and fonts aren't compressed.
- `HardwareSH4.h` has the vector instructions that vertices are transformed with. All of them have to go through
  `SH4_Transform()`, as passes over the same polygon only match if their depths are exactly the same.
- Hills hide a lot outside, which the engine would still draw: it only knows which blocks of 256 units can see each other.
  `DC_HiddenByTerrain()` follows the ground from the eye towards a box, so that ground, buildings and objects behind a hill are
  left out.
- `UpdateLightmap()` only copies the parts of a lightmap that a light has changed. The four for the ground are large, and
  blinking lights change some of each in nearly every frame.
- Large tables such as `GameBitmaps` and `Object_info` are a `paged_array`, which only has memory for the parts in use.
  Elements aren't next to each other, so use `TableIndex()` rather than subtracting pointers.
- `Objects` and the high level sound slots are paged too. Call `ObjReserve()` before writing to an object that may not
  have been used yet.
- Exceptions are turned off except in the files that need them, listed in `CMakeLists.txt`, as their tables take a lot of
  memory. An exception that reaches a file without them stops the game.
- `World_point_buffer` only holds points for the frame being drawn. `GameRenderWorld()` clears it.
- Read files on the disc with `DC_OpenFile()` or `DC_Read()`. KallistiOS can wait forever on very short aligned reads.
- KallistiOS can also believe forever that a transfer from the disc is still going on, and then refuses to read anything.
  `__wrap_cdrom_stream_request()` in `hog_io.cpp` notices that and starts again.
- The game knows one local player, `Player_num`. For the second one, `AsPlayer` in `split_screen.h` swaps that and everything
  that belongs to it for as long as it exists. Code that does something for a particular ship starts with one. To the rest of
  the game the second player is a client whose packets come from the same console.
- For 3D the transformed vertices are sent to the graphics chip twice, each time moved sideways by an amount that depends on
  their depth. For red-cyan they go to a texture that way, whose halves are then put on top of each other.
  Polygons are cut at the middle in software. Limiting them with the chip's own user tile clip looks the same in Flycast, but
  on a console walls appeared out of nowhere.
- C++ is compiled with `-fsingle-precision-constant`. Without it, GCC sometimes runs `fabs` or `fneg` on an odd register while
  the FPU is in its double mode, which isn't defined. Flycast then changes another register than the console does.
- Changing the size of a structure that the scripts use changes the checksum from `Osiris_CreateGameChecksum()`. The
  compiler then complains, and tells the new value for `CHECKSUM` in the top level `CMakeLists.txt`.

## Credits

See [CREDITS.txt](CREDITS.txt) for the people, code and references behind this port, and `licenses/` for the licenses of
what is linked into it. The game shows a short version at the end of *Credits* in the main menu, which is in
`scripts/data/fullhog/dreamcastcredits.txt`. Hold down on the D-pad there to scroll faster.
