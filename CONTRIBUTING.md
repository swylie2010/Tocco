# Working on Tocco: forks, extensions and contributions

Short version: **you may fork, change, build and redistribute Tocco under the AGPLv3,
today, without asking anyone.** What Tocco does not currently do is accept code back into
this repository. Those are two different things, and this page keeps them apart.

## 1. Forking and redistributing (open to everyone)

Tocco is licensed under the [GNU Affero General Public License v3](LICENSE). Under it you may:

- clone or fork the repository, build it (`developer/BUILDING.md`) and change anything;
- use it, including commercially, for making and selling music;
- give copies of it, changed or unchanged, to anyone.

The conditions that come with distributing it, in plain words (the [LICENSE](LICENSE) is
what actually binds; read it):

- **Give the source with it.** Anyone you give Tocco (or your changed version) to must be
  able to get the complete corresponding source, under the AGPLv3.
- **The network clause.** If people use your modified Tocco over a network, for example by
  driving its built-in MCP server remotely, you must offer them that source too. This is
  the difference between the AGPL and the ordinary GPL, and it is deliberate.
- **Keep the notices.** Keep `LICENSE`, `THIRD-PARTY-NOTICES.txt` and the copyright lines.
  Say clearly that your version is changed, and how.
- **Third-party parts keep their own licences.** JUCE is AGPLv3 or commercial; Verovio is
  LGPLv3; the bundled sounds and loops are CC0, except 125 drum samples under
  GPL-2.0-or-later with a sampling exception (Hydrogen kits), as listed per file in
  `assets/PROVENANCE.json` and `THIRD-PARTY-NOTICES.txt`. Attribution those licences
  require must travel with your copy. `developer/MANIFEST.md` lists every dependency.
- **The name.** Please give a fork its own name so nobody confuses it with this project.

### If you want to ship a closed-source product

The AGPLv3 does not allow that. A separate commercial licence for Tocco is available from
the copyright holder on negotiated terms (see "Licensing" in [README.md](README.md)).
**A commercial licence to Tocco grants no rights to JUCE**; you would need your own JUCE
licence from Raw Material Software.

## 2. Extending without changing the core

Two extension doors need no permission and no fork at all:

- **Style packs** are data: a folder with `pack.json` and the files it lists. Anyone can
  write one from `developer/style-packs/AUTHORING.md`, check it with Tocco's checker and
  share it as a ZIP. A pack you write is yours; choose its licence and put it in the pack.
- **Loop packs**: `developer/loop-pack-format.md`.

A new **native musical operation** needs C++ and a rebuild, so it lives in your fork:
`developer/EXTENDING.md` walks through one end to end.

## 3. Contributing code upstream (currently closed)

**This repository does not accept outside code contributions at present.** Pull requests
with code will be closed unmerged. That is not unfriendliness. Tocco is dual-licensed:
the AGPLv3 for everyone, plus commercial licences sold by the copyright holder. A merged
patch would make its author a copyright holder of part of Tocco, and the commercial door
could then no longer be offered for that part.

Opening contributions would need a Contributor Licence Agreement, and choosing one is a
decision for the copyright holder alone. Nothing in this document creates one, implies
one, or changes Tocco's copyright arrangements.

What is welcome now:

- **Bug reports and reproduction cases**: see `developer/ISSUES.md`. A precise report
  with a log is the most useful thing an outsider can give.
- **Style packs and loop packs**, shared on your own terms.
- **Forks**: if you build something, say so. Ideas may be re-implemented independently
  upstream; your code is not copied in.

## 4. If you maintain a fork

- `tools/public-files.txt` lists exactly what the public repository contains, and
  `tools/clean_checkout.ps1` plus `tools/prove_clean_checkout.ps1` prove that a fresh copy
  builds from it.
- Run your changes through `run.ps1`, the project's one door for builds and tests, and
  read `CONVENTIONS.md`. The rules there, such as nothing waiting without a deadline,
  nothing allocating on the audio thread, and every gate shipping with a fixture that
  makes it fail, exist because each one was learned from a real failure.
- `developer/RELEASING.md` is the checklist this project uses before a release.
