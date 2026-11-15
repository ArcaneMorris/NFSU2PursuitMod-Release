# NFSU2 Pursuit Mod

Need for Speed: Most Wanted (2005) police pursuits in Need for Speed: Underground 2's free roam.

The mod ports Most Wanted's pursuit system into Underground 2 PC v1.2. Where possible it ports Most Wanted's own
code and data directly; every place where Underground 2 needs an adaptation is named in the source.

**Status: work in progress (alpha).** Expect bugs.

## Features

- Most Wanted's cop cars, heat levels and cop AI, including Rhino SUVs.
- Roadblocks and spike strips.
- Pursuit breakers: ram their supports to drop them on the cops behind you.
- Hiding spots: wait in one, out of sight, during cooldown to escape faster.
- Most Wanted's bust and evade rules, infractions, bounty and fines.
- Most Wanted's pursuit HUD, music and police radio, read from your Most Wanted install.

## Requirements

- Need for Speed: Underground 2 for PC, patched to **v1.2**.
- Need for Speed: Most Wanted (2005 or Black Edition) installed on the same PC.
- Your own copies of both games. This repository contains no game files.

## Install

1. Download the zip from [Releases](../../releases).
2. Back up the files listed in its `installation.txt`.
3. Copy the zip's `Need for Speed - Underground 2` folder into your game folder.

The full guide, with uninstall steps, is also in [INSTALL.txt](INSTALL.txt). The zip includes the
[Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) as `dinput8.dll`. If you already have
one, for example from WidescreenFix, keep yours.

## Play

Start Career and drive in free roam. Break the law near a police car to start a pursuit. F9 turns the mod on and
off in game.

## Settings

The first start creates `scripts\NFSU2Pursuit.ini` with every setting and a comment for each. Edit it with the game
closed. The main ones are explained in [INSTALL.txt](INSTALL.txt): `MaxHeat`, `MWPath` and the F7 debug menu.

The ini's `[Stats]` block keeps your heat, bounty and unpaid fines. Deleting it loses that progress.

## Troubleshooting

- **The mod does nothing:** check that the game is v1.2 and that `scripts\NFSU2Pursuit.asi` and `dinput8.dll` are
  in place. `scripts\NFSU2Pursuit.log` should appear after a game start.
- **No Most Wanted music, radio or HUD sounds:** the mod didn't find Most Wanted. Set `MWPath` in the ini to your
  Most Wanted folder.

## Bugs and crashes

Please [open an issue](../../issues). Say what happened and what you expected, and attach
`scripts\NFSU2Pursuit.log` from your Underground 2 folder. The game rewrites the log on every start, so copy it
right after the problem.

## Mod compatibility

| Mod | Status |
|---|---|
| [WidescreenFix](https://github.com/ThirteenAG/WidescreenFixesPack/releases/tag/nfsu2) | used during development; the pursuit HUD follows its HUD layout and field of view |
| [NFSU2 Extra Options](https://github.com/ExOptsTeam/NFSU2ExOpts) | used during development |
| NFSU2Fix | used during development |
| Other mods | not tested; mods that change cops, traffic or the HUD may conflict |

## For developers

- Build with Visual Studio 2022 ("Desktop development with C++", 32-bit). `build.bat noinstall` builds
  `build\NFSU2Pursuit.asi`. Without `noinstall` it also copies the ASI to `..\Need for Speed - Underground 2\scripts\`.
- The release zip brings the converted Most Wanted assets (cop cars, textures, scenes). If you build from source,
  install the latest release first, then copy your build over it.
- `src/` is the ASI's C++ source. Most `mw_*.h` headers are tables generated from Most Wanted's data by
  `tools/gen_*.py`. `tools/` also holds the asset converters, speech tools and Ghidra helper scripts. `data/` holds
  the marked pursuit breakers and hiding spots.
## Contributing

Pull requests are welcome; the author reviews them and decides what goes into the mod.

- One fix or feature per pull request, with a short description of what it changes and how you tested it.
- The mod's rule is to **port Most Wanted's own behaviour**, not to recreate it: take the logic and numbers from
  Most Wanted's code and data and cite the source (an address such as `0x430E60`, an attribute name, a decompiled
  function). Where Underground 2 needs a different solution, say so in a comment and explain why.
- Keep the existing code style and check that `build.bat noinstall` builds.
- Don't include game files, extracted game assets, decompiled game code or screenshots.

By submitting a pull request you confirm the work is your own and allow the author to include, change and
distribute it as part of the mod. Contributors are credited in the release notes.

## License

All rights reserved. You may read the source, use the official releases and build the mod for your own use. You
may not redistribute it or publish modified versions without the author's permission. Pull requests to this
repository are welcome (see Contributing).

Need for Speed: Most Wanted and Need for Speed: Underground 2 are © Electronic Arts. This is an unofficial fan
project, not affiliated with or endorsed by EA.

## Thanks

- Orsall's [MW Pursuit System Info](https://github.com/Orsall/NFSMW-Documentation-VltEd-Pursuit-Parameters).
- The [nfsmw](https://github.com/dbalatoni13/nfsmw) decompilation project.
- nlgxzef's [NFSU2 Unlimiter](https://github.com/nlgxzef/NFSU2Unlimiter), a reference for U2's data layouts.
- ThirteenAG's [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader).
