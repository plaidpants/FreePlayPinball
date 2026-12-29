**Free Play Pinball** runs Visual Pinball X tables directly on Meta Quest headsets, without a PC. Free, open source and unofficial.

This is a **beta**, only tested on a Quest 3S. Quest 3 and PICO headsets are not tested yet: reports are welcome.

## New in 0.3-beta

**Mixed reality**

- Move, turn and resize the table with the grip buttons (*Move Table* in the menu). It snaps to its real size and to the floor
- *Place on the Floor* stands the table level on the real floor
- *Real Objects in Front*: your hands and furniture can hide the table. Off by default, the headset asks for the permission to scan the room when you turn it on
- The glow of the lamps now blends with the real room

**Tables**

- Sharper playfields. The first start of each table takes longer, once
- More tables which were not made for VR get a backglass, a cabinet and their score display at the right place
- Choose the backglass of a table: point at the table in the list, hold the trigger, then *Backglass* takes a `.directb2s` file or any picture
- Gottlieb System 3 tables (Street Fighter II for instance) did not accept coins: use *Load Factory Settings* in the menu of the table. It is automatic for the ones which are known to need it, when they are new
- Tables which did not start because their ROM needs the one of another version of the machine (Game Show for instance): it is now downloaded too, if you gave a link. For a table you already have, start it twice
- GoldenEye had no music nor voices: use *Turn Up the Machine* in the menu of the table, also automatic when the table is new

**Smoother play**

- Much shorter pauses, about every 20 seconds, on large tables and after playing many tables
- Less stutter when the ball is next to very detailed parts
- Tables with many baked lights (Medieval Madness by VPW for instance) need less work from the headset
- Refractions are turned off on tables which are too heavy for the headset

**Settings**

- New *Lighting* page. The time of day can follow the sun of your time zone
- A single setting for the backglass, and settings without any effect on a headset are hidden

This version updates 0.1-beta and 0.2-beta, and keeps your tables and settings.

## Install

1. Download the `.apk` file below
2. Install it with [SideQuest](https://sidequestvr.com) or `adb install -r <file>.apk` (developer mode must be enabled on the headset)
3. Start it from *Library > Unknown Sources*

It is installed next to other versions of Visual Pinball and does not share their tables. To move them from another version which has *Export all tables* in its **+** menu, export them there, then use *Import exported tables* here. This needs free space for two more copies of the tables, until the exported file is deleted.

## Add tables

**No table nor ROM is included.** Add your own `.vpx` or `.vpxz` files with the **+** button. The table downloader can also use a list for which you enter the link. Only use tables and ROMs you have the right to use.

## Known limits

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
