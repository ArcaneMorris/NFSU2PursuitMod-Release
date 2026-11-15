# NFSU2 Pursuit Mod

Need for Speed: Most Wanted (2005) police pursuits in Need for Speed: Underground 2's free roam.

The mod ports Most Wanted's pursuit system into Underground 2 PC v1.2: its cop cars, heat levels, cop AI,
roadblocks, Rhino SUVs, pursuit breakers, hiding spots, bust and evade rules, HUD, music and police radio. Where
possible it ports Most Wanted's own code and data directly; every place where Underground 2 needs an adaptation is
named in the source.

**Status: work in progress.** Expect bugs.

## Requirements

- Need for Speed: Underground 2 for PC, patched to **v1.2**.
- Need for Speed: Most Wanted (2005 or Black Edition) installed on the same PC. The mod reads Most Wanted's
  music, police radio, HUD and engine sounds from it.
- Your own copies of both games. This repository contains no game files.

## Install

Download the zip from [Releases](../../releases) and follow `installation.txt` inside it. The same guide is in
[INSTALL.txt](INSTALL.txt).

## Report a bug

Open an [issue](../../issues). Say what happened and what you expected, and attach `scripts\NFSU2Pursuit.log` from
your Underground 2 folder (it is rewritten on every game start, so copy it right after the problem).

## Build from source

- Visual Studio 2022 with "Desktop development with C++" (32-bit MSVC).
- Run `build.bat noinstall` to build `build\NFSU2Pursuit.asi`. Without `noinstall` it also copies the ASI into
  `..\Need for Speed - Underground 2\scripts\` (the game folder next to this one).
- The ASI is loaded by the [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) (`dinput8.dll`).
- The converted Most Wanted assets the mod needs in the game folder (cop cars, textures, scenes) come with the
  release zip. The Python scripts in `tools/` convert and generate them from your own Most Wanted install.

## Layout

| Path | What |
|---|---|
| `src/` | The ASI's C++ source. `mw_*.h` are tables generated from Most Wanted's data by `tools/gen_*.py`. |
| `tools/` | Asset converters and generators, speech tools, Ghidra helper scripts. |
| `data/` | The author's marked pursuit breakers and hiding spots. |

## Contributing and rights

Pull requests are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md). The mod is **not open source**: all rights are
reserved, see [NOTICE.md](NOTICE.md) for what you may and may not do.

## Credits

- Electronic Arts and Black Box / EA Canada made Need for Speed: Most Wanted and Underground 2. This is an
  unofficial fan project, not affiliated with or endorsed by EA.
- Orsall's [MW Pursuit System Info](https://github.com/Orsall/NFSMW-Documentation-VltEd-Pursuit-Parameters).
- The [nfsmw](https://github.com/dbalatoni13/nfsmw) decompilation project.
- ThirteenAG's [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader).
