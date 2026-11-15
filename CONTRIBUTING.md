# Contributing

Thanks for helping. Bug reports, findings and pull requests are welcome; the author reviews them and decides what
goes into the mod.

## Bug reports

Open an issue with what happened, what you expected, your heat level if it matters, and `scripts\NFSU2Pursuit.log`
from your Underground 2 folder (copied right after the problem: the game rewrites it on every start).

## Pull requests

- One fix or feature per pull request, with a short description of what it changes and how you tested it.
- The mod's rule is to **port Most Wanted's own behaviour**, not to recreate it: take the logic and numbers from
  Most Wanted's code and data and cite the addresses or source (e.g. `0x430E60`, an attribute name, a decompiled
  function). Where Underground 2 needs a different solution, say so in a comment and explain why.
- Keep the existing code style. The project builds with `build.bat noinstall` (Visual Studio 2022, 32-bit).
- Don't include game files, extracted game assets, decompiled game code or screenshots.

## Your rights in contributions

By submitting a pull request you confirm the work is your own, and you allow the author to include, change and
distribute it as part of the mod under the terms in the [README's License section](README.md#license). Contributors are credited in the
release notes.
