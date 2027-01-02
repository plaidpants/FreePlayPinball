**Free Play Pinball** runs Visual Pinball X tables directly on Meta Quest headsets, without a PC. Free, open source and unofficial.

This is a **beta**, only tested on a Quest 3S. Quest 3 and PICO headsets are not tested yet: reports are welcome.

## New in 0.4-beta: Holodecks

Stand several of your tables in the same room, all lit up, and walk from one to the next to play them without going back to the table list.

![Tables in the Virtual Arcade](https://raw.githubusercontent.com/plaidpants/FreePlayPinball/quest-playable/docs/img/holodeck/arcade.jpg)

- **Virtual Arcade**: three connected neon rooms for up to 24 tables. Walk or teleport with the sticks
- **Mixed Reality**: up to 8 tables standing in your real room
- The tables you are not playing are **holograms**: light 3D recordings of their lights and score display. Only one table runs at a time

**To try it**

1. Start a table, wait until its lights are animated without starting a game, then open the menu: *Holodeck & Holograms* > *Record Hologram*. It takes about a minute
2. Do the same with a few other tables
3. In the table list, select *Enter Holodeck* and choose a room
4. Open the menu, then *Holodeck & Holograms*, and add your recordings
5. Point at a table with the right controller and pull the trigger to load it, then stand in front of it and press **X** to play. Press **X** again to look around

The full guide is [here](https://github.com/plaidpants/FreePlayPinball/blob/quest-playable/docs/holodeck.md), and in the headset under *Holodeck & Holograms* > *How It Works*. This is experimental: reports are welcome.

**Also new**

- The sound of the machine comes from where the table stands
- **Y** is now used to move the table: hold a grip to move it, both to change its size, and use the right stick to turn and tilt it. Pressing the left stick and holding **X** no longer move it
- Less flicker on tables with many baked lights (Guns N' Roses by VPW for instance)
- Scores are saved when the app is closed from the menu of the headset while a table is running
- Fixed a crash when a controller was disconnected

This version updates the previous betas, and keeps your tables and settings.

## Install

1. Download the `.apk` file below
2. Install it with [SideQuest](https://sidequestvr.com) or `adb install -r <file>.apk` (developer mode must be enabled on the headset)
3. Start it from *Library > Unknown Sources*

It is installed next to other versions of Visual Pinball and does not share their tables. To move them from another version which has *Export all tables* in its **+** menu, export them there, then use *Import exported tables* here. This needs free space for two more copies of the tables, until the exported file is deleted.

## Add tables

**No table nor ROM is included.** Add your own `.vpx` or `.vpxz` files with the **+** button. The table downloader can also use a list for which you enter the link. Only use tables and ROMs you have the right to use.

## Known limits

- Holograms are simplified and do not look exactly like the table. Recording very detailed tables needs a lot of memory: close the other apps first
- Large or very detailed tables can run below the refresh rate of the headset: the resolution is lowered automatically to compensate
- Some table scripts do not work in the standalone version of Visual Pinball
- Fish Tales by VPW: use version 1.1.1 or later of the table, the balls get stuck in the reel with version 1.1
- After opening many new tables in a row, short pauses may come back: restart the app
- Backglasses rebuilt from the desktop picture of a table do not always look right: you can choose another one in the menu of the table
- If lights are too bright, lower *Bloom Strength* and *Maximum Light* in the graphic settings

## Problems

Please [report them here](https://github.com/plaidpants/FreePlayPinball/issues), with the headset and the name and version of the table, not to the Visual Pinball team nor to Sgt.Bilko.

## Credits and license

Based on [Visual Pinball X](https://github.com/vpinball/vpinball) by the Visual Pinball development team, and on the [VR port by Sgt.Bilko](https://github.com/SgtBilko76/VPinball-VR). See [LICENSE](https://github.com/plaidpants/FreePlayPinball/blob/quest-playable/LICENSE): not to be sold nor used commercially. The source code of this release is attached below.
