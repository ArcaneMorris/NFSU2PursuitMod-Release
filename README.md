# NFSU2 Pursuit Mod

Need for Speed: Most Wanted (2005) police pursuits in Need for Speed: Underground 2's free roam.

The mod ports Most Wanted's pursuit system into Underground 2 PC v1.2. Where possible it ports Most Wanted's own
code and data directly; every place where Underground 2 needs an adaptation is named in the source.

**Status: work in progress.** Expect bugs. Most of the mod is playtested; each release's notes say what changed and
what hasn't been fully playtested yet. The latest version is on the [Releases](../../releases) page.

## Features

- Most Wanted's cop cars with their drivers and cabins, heat levels and cop AI, including Rhino SUVs. At heat 6, late
  in the career, federal Corvettes, supercharged K-9 SUVs and Sergeant Cross join the chase. Corvette units use nitrous.
- Heat that follows your Underground 2 career: it tops out at 2 in stage 1 and at 6 in stage 5. In free roam, the text
  under the Bank box shows your stage, bounty and heat limit, and what the next stage needs.
- Each car keeps its own heat. New visual parts cool a car down, and so do race wins and escapes in another car. The
  shops show Most Wanted's heat meter with your heat before and after the parts you're looking at.
- Cop cars with Most Wanted's paint, chrome and glass, reflections of the city and a shadow on the road.
- Police light bars, sirens and flashing headlights. Damaged cop cars smoke from the engine; wrecks smoke heavily.
- The police are Bayview's: BPD shield and lettering on the cop cars, the arrest-scene officers, the ticket and the
  texts.
- Roadblocks and spike strips, and Most Wanted's support strategies (Rhino rams, heavy roadblocks).
- 19 pursuit breakers around Bayview: ram their supports to drop them on the cops behind you; the loose pieces block
  cars.
- 17 hiding spots: wait in one, out of sight, during cooldown to escape faster. The HUD shows HIDING while you're in one.
- Most Wanted's bust and evade rules, infractions, bounty and fines, with the arrest scene and the results screens.
- Most Wanted's pursuit HUD, music and police radio, read from your Most Wanted install if you have it. The radio describes your car
  by colour and make. An optional pursuit HUD of the mod's own (`MostWantedLayout = 0`) lays it out Carbon-style in Underground
  2's colours.
- Most Wanted's screen effects: the flash when a chase starts or the heat rises, and the Speedbreaker's look.
- Most Wanted's Speedbreaker, which also slows down and deepens the sounds around you, and its radar detector.
- Most Wanted's curved rear-view mirror in bumper and hood view (turn on Rearview in Underground 2's options).
- Photo mode: the world stops, the HUD hides and a free camera flies around your car.
- Optional upscaled UI pack (separate download): Underground 2's HUD, menus, minimap and world map, AI-upscaled.

## Screenshots

| | |
|---|---|
| ![Cop cruisers chasing on the highway](screenshots/pursuit-highway.jpg) | ![A pack of pursuit units](screenshots/pursuit-pack.jpg) |
| ![Most Wanted cop cars around the player](screenshots/cop-cars.jpg) | ![A roadblock ahead](screenshots/roadblock-ahead.jpg) |
| ![Chase through an underpass](screenshots/chase-underpass.jpg) | ![A cop formation seen from above in photo mode](screenshots/formation-from-above.jpg) |
| ![Spike strip roadblock in town](screenshots/spike-strip-roadblock.jpg) | ![Cop roadblock with the chase closing in](screenshots/roadblock-closing-in.jpg) |

All taken in game with the mod's photo mode. Below, the mod's own HUD (`MostWantedLayout = 0`) and the rear-view mirror:

| | |
|---|---|
| ![The mod's own pursuit HUD](screenshots/custom-hud.jpg) | ![Most Wanted's rear-view mirror in hood view](screenshots/rearview-mirror.jpg) |

## Requirements

- Need for Speed: Underground 2 for PC, patched to **v1.2**.
- Optional: Need for Speed: Most Wanted (2005 or Black Edition) installed on the same PC, for the full experience.
- Your own copies of the games. This repository contains no game files.

### With and without Most Wanted

The pursuits are the same either way: cop cars, cop AI, heat levels, roadblocks, spike strips, pursuit breakers, hiding
spots, arrest scenes, bounty and fines. Without Most Wanted:

| | With Most Wanted | Without |
|---|---|---|
| Pursuit music, police radio | yes | no (only two short radio lines, as text) |
| Cop engine, Speedbreaker, arrest and menu sounds | yes | no (sirens play) |
| Pursuit HUD, results and ticket pages | Most Wanted's or the mod's own | the mod's own |
| Screen effects, radar detector, curved mirror | yes | no |
| Pursuit breakers and roadblock barriers | textured | plain grey |

The mod finds Most Wanted by itself. You can install it later; nothing else needs changing.

## Install

1. Download the zip from [Releases](../../releases).
2. Back up the files listed in its `installation.txt`.
3. Copy the zip's `Need for Speed - Underground 2` folder into your game folder.
4. Optional: for sharper HUD, menu and map art, also download `NFSU2PursuitMod-UpscaledUI.zip` from the
   release and copy its `Need for Speed - Underground 2` folder into your game folder too. It adds 784 of
   Underground 2's own textures, AI-upscaled (same art and colours, only crisper; about 35 MB more memory in game).
   Turn it off with `UpscaledUI = 0` or by deleting `scripts\NFSU2UI`.

The full guide, with uninstall steps, is also in [INSTALL.txt](INSTALL.txt). The zip includes the
[Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) as `dinput8.dll`. If you already have
one, for example from WidescreenFix, keep yours.

## Play

Start Career and drive in free roam. Break the law near a police car to start a pursuit. Shops and garages are
closed while you're chased; in cooldown, entering one ends the pursuit. F9 turns the mod on and off in game.

## Settings

The mod uses four ini files, all in your Underground 2 `scripts` folder. Edit them with the game closed.

| File | What it holds | Made by |
|---|---|---|
| `NFSU2Pursuit.ini` | Every setting, each with a comment | The mod, on the first start |
| `NFSU2PursuitStats_<profile>.ini` | Each U2 profile's pursuit career: heat, bounty, unpaid fines | The mod, when it first sees the profile |
| `NFSU2Breakers.ini` | Where the pursuit breakers stand | The release zip (the author's spots) |
| `NFSU2HidingSpots.ini` | Where the hiding spots are | The release zip (the author's spots) |

- **Updating the mod:** your `NFSU2Pursuit.ini` keeps your values; new options are added with their defaults and
  options the mod no longer uses are removed.
- **Starting over:** deleting `NFSU2Pursuit.ini` resets the settings only. Deleting a profile's
  `NFSU2PursuitStats_<profile>.ini` resets that career's heat, bounty and fines. A new U2 profile starts from nothing,
  like a new career in Most Wanted.
- Coming from a build with one `NFSU2PursuitStats.ini` for everything: the first profile you load takes it over.
- Coming from an older build that kept the career block (`[Stats]`) inside `NFSU2Pursuit.ini`: the first start
  moves it to `NFSU2PursuitStats.ini`.

### NFSU2Pursuit.ini

Key codes are Windows [virtual-key codes](https://learn.microsoft.com/windows/win32/inputdev/virtual-key-codes)
in decimal. Volumes go from 0 to 100; switches are 1 (on) or 0 (off).

**[General]**

| Setting | Default | What it does |
|---|---|---|
| `Enabled` | 1 | The mod on or off |
| `DebugLog` | 1 | Writes `NFSU2Pursuit.log`: 1 = full (attach it to bug reports), 2 = short, 0 = none |
| `RaceTypes` | 0 | Where pursuits can happen: 0 = career free roam, 1 = circuit races. For both, write `0, 1`. Getting busted in a race loses it |

**[Hotkeys]**

| Setting | Default | What it does |
|---|---|---|
| `ToggleMod` | 120 (F9) | Mod on / off in game |
| `Speedbreaker` | 71 (G) | Most Wanted's Speedbreaker. If G is also your headlights key, try 75 (K) |
| `Autopilot` | 117 (F6) | Underground 2's autopilot drives your car |
| `PhotoMode` | 80 (P) | Photo mode on / off: the world stops, the HUD hides and a free camera flies within 100 m of your car. W/A/S/D move, Q/E down / up, arrow keys look, Z/X zoom, Shift faster, Ctrl slower, H hides the help line |
| `PhotoShot` | 32 (Space) | In photo mode, saves a PNG to the game's `Photos` folder |
| `IncidentCapture` | 122 (F11) | Saves a screenshot and recent diagnostics for a bug report |
| `StartPursuit` | 119 (F8) | Starts a pursuit / raises the heat (debug menu only) |
| `DebugOverlay` | 118 (F7) | Opens the debug menu (needs `DebugMenu = 1`) |
| `TestMenuUp` / `Down` / `Left` / `Right` / `Apply` | numpad 8 / 2 / 4 / 6 / 5 | Debug menu keys. Without a numpad, e.g. 33 / 34 / 36 / 35 / 45 (Page Up / Page Down / Home / End / Insert) |

**[Pursuit]** (heat levels, cop rosters, line of sight, bust and evade rules are Most Wanted's own)

| Setting | Default | What it does |
|---|---|---|
| `MaxHeat` | 6 | Highest heat level, 1-6; your career stage can cap it lower (see `FixedBlacklistRank`) |
| `FixedBlacklistRank` | 0 | 0 = your Most Wanted Blacklist rank follows your career (U2 stage and total bounty): early on the heat rises slowly and stops at 2, late in the career it rises fast up to 6. 1-15 = always that rank (1 = endgame) |
| `HeatEscalationScale` | 1.0 | Multiplies the time per heat level |
| `LightBar` | 1 | Flashing roof lights on pursuit units |
| `CopEngine` | 1 | Most Wanted's cop engine sound |
| `CopMass` | 0 | Cop car mass in kg; 0 = Most Wanted's 2200. Underground 2's cars are lighter than Most Wanted's (average 1333 against about 1498), so cops hit harder here; 1958 gives the same weight difference as in Most Wanted |
| `MwCopRadar` | 1 | Most Wanted's radar detector: pings when a unit is ahead within 300 m |
| `Speedbreaker` | 1 | Most Wanted's Speedbreaker: the world slows to 1/4 while its charge lasts; it recharges above 100 mph |
| `ScreenFlash` | 100 | Strength of the screen flash when a chase starts or the heat rises, 0-100; 0 = off |
| `BustedScene` | 1 | The arrest scene when you are busted; 0 = straight to the results |
| `MwPursuitCamera` | 1 | The camera swings to a unit for 2 s when a pursuit starts |
| `CopTrafficCars` | 4 | How many of the ~16 traffic cars are police cruisers |
| `CopTopSpeedKmh` | 155 | Police top speed at heat 1 (km/h) |
| `CopTopSpeedPerHeat` | 18 | Extra km/h per heat level above 1 (capped at 225) |
| `LowHeatSightScale` | 1.0 | Police line of sight at heat 1-2, as a share of Most Wanted's |
| `SightBlockedByBuildings` | 1 | Buildings between roads block the cops' view |

**[Rewards]**

| Setting | Default | What it does |
|---|---|---|
| `Fines` | 1 | When busted you pay Most Wanted's fine for every infraction |
| `FinesPercent` | 100 | Size of those fines: 50 = half, 200 = double, 0 = none |
| `BountyCashPercent` | 10 | Bounty is reputation in Most Wanted; this also pays that share of it as cash when you escape |

**[Audio]**

| Setting | Default | What it does |
|---|---|---|
| `Siren` / `SirenVolume` | 1 / 100 | Police sirens |
| `Music` / `MusicVolume` | 1 / 70 | Most Wanted's interactive pursuit music, read from your Most Wanted install |
| `CopChatter` / `CopChatterVolume` | 1 / 80 | Most Wanted's police radio, read from your Most Wanted install |
| `RadioText` | 0 | Also prints radio lines on screen (with `CopChatter = 0` only two short lines are left) |
| `EngineRpmFollow` | 1 | Engine sound and rev needle follow the engine rpm; 0 = Underground 2's slow rate limit |
| `MWPath` | empty | Your Most Wanted folder; empty = found automatically |

**[Traffic]**

| Setting | Default | What it does |
|---|---|---|
| `ServiceVehicles` | 1 | Underground 2's unused ambulance, fire truck and bus join traffic |
| `CarPool` | 1 | Raises Underground 2's 22-car limit so the police get their own cars |
| `PoliceCars` | 8 | Police cars in the world (Most Wanted's cap on pursuit units is 8) |
| `MWTrafficManager` | 1 | Most Wanted's traffic manager in free roam; 0 = Underground 2's own |

**[HUD]**

| Setting | Default | What it does |
|---|---|---|
| `PursuitHUD` | 1 | 1 = the full pursuit HUD (heat meter, pursuit board, results pages), 0 = only a small plain panel. Was `MostWantedHUD` |
| `MostWantedLayout` | 1 | Look of the pursuit HUD: 1 = Most Wanted's, 0 = the mod's own (like Carbon's, in U2's colours). Was `MW_HUD` |
| `MostWantedLayoutU2Colours` | 0 | 1 = Most Wanted's look in U2's green instead of orange, with EVADE in blue |
| `UpscaledUI` | 1 | sharper HUD, menu and map art (AI-upscaled copies in `scripts\NFSU2UI`); 0 = Underground 2's own |
| `Minimap` | 1 | Police on Underground 2's minimap (bottom left) |
| `MinimapScale` | 0.0002366 | Minimap zoom: map pixels per metre, per pixel of screen height |

**[Debug]**

| Setting | Default | What it does |
|---|---|---|
| `DebugMenu` | 0 | 1 = the F7 debug menu. The game then runs on a throwaway copy of your career that is not saved; set 0 to play normally |

### `NFSU2PursuitStats_<profile>.ini`

`[Stats]`: `TotalBounty`, `Heat`, `HeatProgress` (the share towards the next heat level), `UnservedFines` and
`UnservedInfractions` (fines you didn't pay when busted). `[CarHeat]` keeps each of your career cars' own heat and
`[CarParts]` their looks, so new parts can cool a car down. The mod writes it after every pursuit; you don't need to
edit it.

### NFSU2Breakers.ini and NFSU2HidingSpots.ini

The places the debug menu marks (`DebugMenu = 1`, F7, rows BREAKER / BREAKER TYPE / HIDING SPOT / HIDING SPOT
RADIUS). Each mark is saved right away, so you rarely need to edit these by hand.

- `NFSU2Breakers.ini`: `[Breakers] Count`, then one `[BreakerN]` per breaker with `Sequencer` (the Most Wanted
  breaker type, e.g. `gazebo_seq`), `Record`, `Position` (Underground 2 world x y z) and `Heading` (degrees).
- `NFSU2HidingSpots.ini`: `[HidingSpots] Count`, then one `[SpotN]` per spot with `Position` (x y z) and `Radius`
  (metres).

## Known limitations

- No police helicopter yet.
- The results screens show bounty and infractions, but no Blacklist milestones.
- Some police radio lines are missing: location and off-road call-outs, gas station explosions and helicopter
  lines. They need Most Wanted map data or features that Underground 2 doesn't have.
- Most Wanted's radio has no word for some makes (Honda, Acura, Toyota except the Supra, Ford Focus, Hyundai, Infiniti,
  Peugeot, Hummer, Lincoln). Those cars are called a "sports car", as Most Wanted does for its own such cars.
- A few Most Wanted pursuit breakers are missing (gas station roof, drive-in, fishing house, strip mall sign). Some that
  are in, such as the Hinkley sign, the sailboat and the amphitheatre light truss, have no spot in Bayview yet: you can
  place them yourself with the debug menu.
- The arrest scene plays where you were busted. Most Wanted moves it to a set spot on its own map, and Underground 2's
  map has no such spots. Arrest scene police vehicles that interact with the player or cop are buggy.
- Pursuit units often hit each other and traffic.
- Rhino rams end almost at once, a Most Wanted bug the mod keeps. Rhinos can also start from side streets, as in Most
  Wanted, and may hit a wall now and then.
- A roadblock can stay where it is after the pursuit ends until you drive out of view, as in Most Wanted.

## Troubleshooting

- **The mod does nothing:** check that the game is v1.2 and that `scripts\NFSU2Pursuit.asi` and `dinput8.dll` are
  in place. `scripts\NFSU2Pursuit.log` should appear after a game start.
- **No Most Wanted music, radio or HUD:** the mod didn't find Most Wanted. If it is installed, set `MWPath` in the ini to your
  Most Wanted folder.

## Bugs and crashes

Please [open an issue](../../issues). Say what happened and what you expected, and attach
`scripts\NFSU2Pursuit.log` from your Underground 2 folder. The game rewrites the log on every start, so copy it
right after the problem. Its first line names the mod version and build.

## Mod compatibility

| Mod | Status |
|---|---|
| [WidescreenFix](https://github.com/ThirteenAG/WidescreenFixesPack/releases/tag/nfsu2) | used during development; the pursuit HUD follows its HUD layout and field of view |
| [FusionFix](https://github.com/ThirteenAG/WidescreenFixesPack) (the successor of WidescreenFix, by the same author) | supported since v0.8.1; the pursuit HUD follows its layout and its HUD aspect ratio option |
| [NFSU2 Extra Options](https://github.com/ExOptsTeam/NFSU2ExOpts) | used during development |
| NFSU2Fix | used during development |
| [NFSU2 Unlimiter](https://github.com/nlgxzef/NFSU2Unlimiter) | supported since v0.8.6 (tested with v4.0.0.1002); with its `CarSoundTuner` on, police cars have no engine sound |
| Other mods | not tested; mods that change cops, traffic or the HUD may conflict |

## For developers

- Build with Visual Studio 2022 ("Desktop development with C++", 32-bit). `build.bat noinstall` builds
  `build\NFSU2Pursuit.asi`. Without `noinstall` it also copies the ASI to `..\Need for Speed - Underground 2\scripts\`.
- The release zip brings the converted Most Wanted assets (cop cars, textures, scenes). If you build from source,
  install the latest release first, then copy your build over it.
- `src/` is the ASI's C++ source. Most `mw_*.h` headers are tables generated from Most Wanted's data by
  `tools/gen_*.py`. `tools/` also holds the asset converters, speech tools and Ghidra helper scripts. `data/` holds
  the marked pursuit breakers and hiding spots.
- `NFSU2Pursuit.ini` also reads developer switches that the mod doesn't write for players (`[Test]` and a few
  experimental `[Pursuit]` / `[HUD]` keys); see `src/config.cpp`.

## Contributing

Pull requests are welcome; the author reviews them and decides what goes into the mod.

- One fix or feature per pull request, with a short description of what it changes and how you tested it.
- Don't include game files or extracted game assets.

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
- [Wandering-Watcher](https://github.com/Wandering-Watcher) for the new police radio transcripts and the FusionFix report (v0.8.1), and for the pursuit breaker reports and new
  settings (v0.8.5).
