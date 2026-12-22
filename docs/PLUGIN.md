# Textura as a desktop plugin

The FM-1 firmware as a CLAP, VST3 and Audio Unit (v2) instrument for macOS, and a CLAP and VST3 instrument for
Windows (x64) and Linux (x86_64, aarch64), built on a Mac (Windows cross-built, Linux in Docker) and on GitHub
([CI](#ci): each system on its own runner, macOS signed for a release). The plugin is the app itself, `firmware/src/textura.c`
compiled over the browser emulator's platform (`web/web_hal.c`), so it plays what the FM-1 plays: the same engines,
parameters, presets and scenes. A desktop has no CPU limit like the FM-1's, so the plugin is the HQ build: the CPU
governor never thins a lane and the grain delay plays every grain (`LN_HQ` in `firmware/src/lanes.c`).

The plugin has up to 16 lanes where the FM-1 has 4: the build option `TX_MIX_SLOTS` (`engines/tx_core_mix.h`,
default 4; `plugin/cmake/slots.cmake` sets `TXP_LANES 16`). The FM-1 and the browser builds keep 4 lanes, and their
binaries do not change.

The plugin has its own window (below); hosts can still show their generic parameter view.

**The user manual** is [PLUGIN-MANUAL.md](PLUGIN-MANUAL.md): install, the window, MIDI, lanes, saving, the
differences from the FM-1. `make plugin-manual` prints it to `build/plugin/pkg/Textura-Plugin-Manual.pdf`
(`tools/plugin_manual_pdf.sh`: pandoc or python3's markdown, then a headless Chromium); the zips carry it when it has
been made first. Its pictures (`docs/plugin/img`) are the gate's window pictures: `make plugin-manual-shots`.

## Build

Needs Xcode's command line tools and CMake 3.21 or newer (Ninja is used when installed). The third-party sources
(CLAP, clap-wrapper, the VST3 SDK, AudioUnitSDK) and the test tools (clap-validator, pluginval) download into the
project (`.local/plugin-deps`, never committed), pinned by commit or checksum and checked at configure time
(`plugin/deps.lock`).

    make plugin-deps          # the pinned sources and test tools
    make plugin               # build/plugin/bundles/Textura.clap, Textura.vst3, Textura.component
    make test-plugin          # the coroutine and tools/plugin_gate.py (below)

The bundles are universal (Apple silicon and Intel, about 9 MB each); `make plugin PLUGIN_ARCH=arm64` in a fresh
build folder builds arm64 only, faster. The architectures are fixed when a build folder is first configured. The
build runs at low priority with 2 jobs (`PLUGIN_J`, `PLUGIN_NICE`). `make plugin` installs nothing.

### Windows and Linux

    make plugin-win           # build/plugin/win-x86_64/bundles/CLAP/Textura.clap, VST3/Textura.vst3, checked, zipped
    make plugin-linux         # build/plugin/linux-x86_64/bundles/Textura.clap, Textura.vst3, checked, zipped
    make plugin-all           # macOS, Windows and Linux
    make test-plugin-linux    # in Docker: the coroutine, tools/plugin_gate.py, the window pictures, both validators
    make test-plugin-win      # under wine in Docker: the coroutine, tools/plugin_gate.py --wine, clap-validator

**Windows** is cross-built here with clang-cl and lld-link (`plugin/cmake/win-x64-clangcl.cmake`) against the
Windows SDK and the MSVC C runtime, linked statically: the binaries need only Windows' own DLLs. `bash
tools/plugin_win.sh setup` installs the toolchain once (Homebrew `llvm@20` and `lld@20`, `xwin` 0.10.0 and its copy of
the SDK in `.local/win-toolchain`, about 630 MB; xwin accepts Microsoft's SDK licence for you, so read it first). On a
Windows machine: `cmake -S plugin -B build/plugin -G Ninja -DCMAKE_TOOLCHAIN_FILE=plugin/cmake/win-x64-clangcl.cmake`
from a Visual Studio x64 prompt with LLVM installed. `tools/plugin_win.sh check` checks the files are x86_64 PE,
export the entry points and import only `kernel32`, `user32`, `gdi32` (and `ole32`, `shell32` for the VST3).

**Linux** builds in Docker (`plugin/tests/docker/linux.Dockerfile`: Ubuntu 20.04, clang 12, lld, CMake 3.28.3), so
the binaries run on glibc 2.31 and newer. They need only libc, libm, libpthread, libdl and libX11, and export only
their entry points. `tools/plugin_linux.sh check` checks this, and that the stack is not executable.
`TXP_LINUX_ARCH=aarch64` (or `make plugin-linux LINUX_ARCH=aarch64`) builds for 64-bit Arm. When Ubuntu's own mirrors
fail, `TXP_APT_MIRROR=http://mirrors.edge.kernel.org/ubuntu/` builds the images from another one.

### Packages

`tools/plugin_pack.sh` (the `pack` step of the two scripts) writes `build/plugin/pkg/textura-plugin-windows-x64.zip`
and `textura-plugin-linux-<arch>.zip`. Each holds the bundles, `INSTALL.txt` (where the files go), the GPL, the
font's licence, the source offer and the third-party notices.

    make plugin-pack          # macOS: build/plugin/pkg/textura-plugin-macos-universal.pkg and .zip

On macOS it writes an installer, `textura-plugin-macos-universal.pkg`, and `textura-plugin-macos-universal.zip` with
the same bundles and files (`Textura/CLAP`, `VST3`, `Components`). The installer has one package a format, each one
optional, and installs into the user's own `~/Library/Audio/Plug-Ins` only: no administrator password; after the
Audio Unit it runs `killall -9 AudioComponentRegistrar`. Every macOS bundle also carries the licences in
`Contents/Resources`. Both are signed and notarized when the Developer ID is set up ([Signing](#signing-macos)).

### Signing (macOS)

`tools/plugin_pack.sh macos` signs by itself when this Mac has the Apple Developer ID set up:

- a **Developer ID Application** identity in the keychain (the bundles) and a **Developer ID Installer** identity
  (the `.pkg`), from the Apple Developer Program account;
- a `notarytool` keychain profile named `textura-notary`, stored once with an app-specific password of the Apple ID
  (appleid.apple.com > Sign-In and Security):
  `xcrun notarytool store-credentials textura-notary --apple-id <id> --team-id <TEAMID> --password <app password>`.

Each bundle is then signed with the hardened runtime and a secure timestamp (any inner binary first, then the
bundle), the `.pkg` is signed by productbuild, the `.pkg` and the zip go to Apple's notary service and wait for its
answer (the script stops, with Apple's log, unless it is Accepted), the tickets are stapled to the `.pkg` and to every
bundle, and the zip is made again with the stapled bundles. Last it checks them as a user gets them: `pkgutil
--check-signature` and `spctl -a -vv -t install` on the `.pkg`, and on every bundle of the zip `codesign --verify
--deep --strict`, the hardened runtime and the timestamp, `xcrun stapler validate` and Gatekeeper's verdict.

Without the identities or the profile the packages come out as before, and the script says so: the bundles signed
ad hoc, the `.pkg` unsigned. macOS then treats them as coming from an unidentified developer (the installer opens
from System Settings > Privacy & Security > Open Anyway; the zip's bundles need `xattr -dr com.apple.quarantine`), and
`INSTALL.txt` says so. The environment chooses:

| Variable | Meaning |
| --- | --- |
| `TX_SIGN` | `0`: never sign; `1`: sign, or stop when something is missing (for a release); unset: sign when everything is there |
| `TX_SIGN_ID` | the bundles' identity, `Developer ID Application: <Name> (<TEAMID>)` (default: the first one in the keychain) |
| `TX_INSTALLER_ID` | the `.pkg`'s identity, `Developer ID Installer: <Name> (<TEAMID>)` (default: the first one in the keychain) |
| `TX_NOTARY_PROFILE` | the `notarytool` keychain profile (default `textura-notary`) |
| `TX_NOTARY_KEYCHAIN` | the keychain file that holds that profile (default: the keychain search list; the CI's temporary keychain) |

A release makes the signed packages with `TX_SIGN=1 make plugin-pack`, after the build folder is configured with
the release's version (`cmake -S plugin -B build/plugin -DTXP_VERSION=X.Y.Z`, or `make plugin PLUGIN_VER=X.Y.Z` in a
fresh build folder); the keychain holds every credential, nothing is kept in the repository. The CI signs with
the same script from the repository's secrets ([CI](#ci)). Check a package by hand with `pkgutil
--check-signature textura-plugin-macos-universal.pkg`, `spctl -a -vv -t install textura-plugin-macos-universal.pkg`,
`codesign -dv --verbose=4 Textura.component` and `xcrun stapler validate`.

Windows binaries are not code-signed (Windows may mark the files as downloaded: Properties > Unblock). Linux needs no
signing.

### CI

`.github/workflows/plugin.yml` (as Frodhes') builds, tests, packages and validates the plugin on GitHub: on every
pull request and push to main that touches the plugin or what it compiles (`plugin/`, `engines/`, `firmware/src/`,
`web/web_hal.c`, the plugin's tools, the manual), by hand (Actions > plugin > Run workflow), and for a release through
`plugin-attach.yml`. Its jobs:

| Job | Runner | What it does |
| --- | --- | --- |
| `manual` | macOS | `Textura-Plugin-Manual.pdf` (`tools/plugin_manual_pdf.sh`: pandoc, Chrome); every zip below carries it |
| `macos` | macOS (arm64) | `make plugin` (universal), `make test-plugin GATE_ARGS=--quick`, `tools/plugin_pack.sh macos`; the `.pkg` installed into the runner's home with `installer`, then clap-validator, the VST3 SDK's validator, pluginval (strictness 10, editor tests included) and `auval -strict`; the zip's bundles compared with the installed ones |
| `windows` | Windows Server 2022 | the same CMake tree natively (clang-cl + lld-link from the installed LLVM, the Visual Studio environment, the static CRT), `tools/plugin_win.sh check`, the zip, the coroutine 21 times, a render with the state read back (`txp_clap_render --state-check`), clap-validator, pluginval (strictness 10, no editor tests) |
| `linux` | Ubuntu x86_64 and Ubuntu arm64 | `tools/plugin_linux.sh` build, check, test (`GATE_ARGS=--quick`), validate (clap-validator on x86_64, the VST3 SDK's validator on both), pack: the same Docker images as locally |
| `linux-validate` | Ubuntu | the x86_64 zip on a current Ubuntu: clap-validator, then pluginval (not blocking) |

Each job's packages are its artifact (`plugin-manual`, `plugin-macos`, `plugin-windows`, `plugin-linux-x86_64`,
`plugin-linux-aarch64`), under the names the releases use: `textura-plugin-macos-universal.pkg` and `.zip`,
`textura-plugin-windows-x64.zip`, `textura-plugin-linux-<x86_64|aarch64>.zip`, `Textura-Plugin-Manual.pdf`.

No job may be flaky. Every download is pinned (a commit, a sha256, an image digest) and retried: the dependencies
(`tools/plugin_deps.sh`), the fonts, the Docker images' apt and pip, brew and pip on the runner, and when signing every
call to Apple (the timestamp server, the notary service, stapling; `tools/plugin_pack.sh`). The dependency caches are
keyed on `plugin/deps.lock` and `tools/plugin_deps.sh`. No check waits a fixed time: `auval` runs once macOS lists the
Audio Unit. Every job has a time limit, and `runner-retry.yml` reruns the jobs GitHub never started (no step run);
a job that ran and failed is never rerun.

**Signing in CI.** Only a run that asks for it signs (`sign: true`, which `plugin-attach.yml` passes; by hand,
`gh workflow run plugin.yml -f sign=true` signs, notarizes and staples the artifacts and touches no release), and only
with every one of these repository secrets set (Settings > Secrets and variables > Actions):

| Secret | What it holds |
| --- | --- |
| `MACOS_DEVID_P12_BASE64` | the Developer ID Application and Installer certificates with their private keys, exported together as one `.p12`, base64-encoded |
| `MACOS_DEVID_P12_PASSWORD` | that `.p12`'s password |
| `MACOS_SIGN_ID` | `Developer ID Application: <Name> (<TEAMID>)` |
| `MACOS_INSTALLER_ID` | `Developer ID Installer: <Name> (<TEAMID>)` |
| `MACOS_NOTARY_APPLE_ID` | the Apple ID the notary service is used with |
| `MACOS_NOTARY_TEAM_ID` | the team id |
| `MACOS_NOTARY_APP_PASSWORD` | an app-specific password of that Apple ID |

The job imports the `.p12` into a temporary keychain, stores the notary credentials in it as the profile
`textura-notary`, and runs `tools/plugin_pack.sh macos` with `TX_SIGN=1`, `TX_SIGN_ID`, `TX_INSTALLER_ID`,
`TX_NOTARY_PROFILE` and `TX_NOTARY_KEYCHAIN` (the keychain holding the profile): the same code path as a local
signed build, with every check it makes. The keychain is deleted at the end of the job. Without the secrets, or
when signing is not asked, the job says so in a notice or a warning and builds the ad-hoc-signed packages; it never
fails for that.

**A release.** `release.yml` makes the release from its `textura-vX.Y.Z` tag as before (the FM-1 app). Then, by
hand, `plugin-attach.yml` builds the plugin from that tag (its version, signed) and attaches the five packages and
the manual to that release, replacing any of the same name:

    gh workflow run plugin-attach.yml -f tag=textura-vX.Y.Z

It needs the release to exist and stops otherwise. It never creates a tag or a release and changes nothing of the
release but its assets (a draft stays a draft). The packages built on the Mac (`make plugin-pack`, `plugin-win`,
`plugin-linux`) remain the way to make them without GitHub.

## Try it in a DAW

Copy the bundle your host uses into your plug-in folder, clear the download flag, and rescan:

    cp -R build/plugin/bundles/Textura.clap      ~/Library/Audio/Plug-Ins/CLAP/
    cp -R build/plugin/bundles/Textura.vst3      ~/Library/Audio/Plug-Ins/VST3/
    cp -R build/plugin/bundles/Textura.component ~/Library/Audio/Plug-Ins/Components/
    xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/*/Textura.*

For the Audio Unit, `killall -9 AudioComponentRegistrar` makes macOS see it at once; `auval -v aumu Txt1 Txtr`
checks it. To remove the plugin, delete the three bundles again.

On Windows, copy `Textura.clap` into `C:\Program Files\Common Files\CLAP\` and the whole `Textura.vst3` folder into
`C:\Program Files\Common Files\VST3\` (the files are not code-signed: Properties, Unblock if Windows marks them as
downloaded). On Linux, copy `Textura.clap` into `~/.clap/` and `Textura.vst3` into `~/.vst3/`. Each zip's
`INSTALL.txt` says the same.

The plugin appears as **Textura** (vendor Textura), an instrument with a stereo output and a note input (MIDI or
CLAP notes). Play it from a MIDI track as you would play the FM-1 over USB MIDI (docs/MANUAL.md, section 12):

| MIDI | What it reaches |
| --- | --- |
| Channel 1 notes | the selected lane (SELECTED CH) |
| Channel n notes, CCs (n = 1 .. 16) | lane n |
| Channel 5 CCs | the effects, the tempo, the groove and the scale (FX CHANNEL) |
| Channel 1 program change | 0 .. 99 load F001 .. F100, 100 .. 115 load U01 .. U16, 116 .. 125 load F101 .. F110 |

Each lane's channel is a parameter: OFF or 1 .. 16, lane n on channel n by default (LANE 1 .. 4 CHANNEL as on the
FM-1, LANE 5 .. 16 CHANNEL new). Lanes on one channel layer: its notes and CCs reach all of them. The effects'
channel is FX CHANNEL, 5 by default as on the FM-1: lane 5 is on channel 5 too, and both work there, because the
effects' CCs and the lanes' CCs share no number (MIDI IN: docs/MANUAL.md, section 12).

The transport (the tempo panel's RUN / STOP, `txp_ui_run`, `TXP_EV_RUN`; the snapshot's `run`, tempo.c `tm_running`):
the app's own as on the FM-1's TEMPO page (`tempo_transport`: bar 1 from its start), only while the own tempo leads.
While the host's leads, its transport's start (`set_beat`) runs it and its stop (`set_beat(TXP_BEAT_STOP)`) stops it,
so LFO RESTART ON START and ENV START fire at each start of the DAW.

FOLLOW, the tempo's source (the window's tempo key, `txp_ui_follow`, `TXP_EV_FOLLOW`; `TXP_FOLLOW_*`, kept in the
state as `"follow"` once chosen), chooses the tempo. AUTO (never chosen: a fresh instance, a state of before; the
window lights HOST): the host's tempo when it gives one, else a MIDI clock in, else the app's own. HOST: the host's
tempo leads whenever it gives one (CLAP's transport; VST3 and AU through clap-wrapper's own transport). CLOCK (not
in the window): a MIDI clock in. OWN and HOST set the app's CLOCK to INT, AUTO and CLOCK to AUTO, every
pass. The snapshot says the choice (`follow`), the source that leads now (`tsrc`, `TXP_TSRC_*`) and the host's tempo
(`host10`). While the host's leads the app's own tempo is kept aside (`sb_tempo`: `sbx.own10`) and comes back with OWN or when the host stops
giving one, and a state captured meanwhile records the own tempo, not the host's. The transport's start, and a jump of
more than a quarter beat from where the plugin expects it, puts the app's beat on the host's (`txp_inst_transport`,
the slot's `set_beat`: `beat_t0`, `beat_k0`, `gr_rephase`), so the groove and the synced LFOs and delays fall on the
host's beats. OWN: the app's own tempo always.

## Lanes

LANES (1 .. 16, a parameter) is the number of lanes in use. A lane past it is empty: no engine, no CPU.
Raising LANES adds empty lanes; an ENGINE set on lane n (from the host or by CC 20 on its channel) raises it to n.
Lowering it empties the lanes past it: each stops, its cards go back, and its engine rings out and is let go.

A factory preset, a landscape's start or an FM-1 scene fills lanes 1 .. 4 exactly as the FM-1 does and sets LANES to
4. A plugin scene keeps all its lanes.

## The window

One resizable window, 1200 x 720 points by default, any shape from 840 to 2400 points wide and 504 to 1800 high,
drawn at the screen's own resolution (Retina: twice the points). The layout scales evenly by the smaller of width /
1200 and height / 720 and gives the rest to the lanes, so the MAP stays round at any size. Dark and nearly
monochrome: red marks only the selection, what is on (the solo) and what a modulation source moves; each engine has a
colour of its own (bone until you choose one). The macOS view is built and tested; the Windows and Linux views (`plugin/gui_win.c`,
`plugin/gui_x11.c`) are built and their pictures checked headless, not yet tried on a real desktop.

Every host parameter has a place in the window (nothing is automation only), and every value there works one way:
drag (up or right raises; shift: fine), the wheel, a double-click for the default (a card: its engine's own), a click
steps a choice. An amount is drawn as a fader (track, filled part, handle; the rows' VOL's look; bipolar ones from the
middle; moved by sources: a red name, their combined reach as a faint red band, their live place as a red tick, a red
tag per link under it); a choice as its value between < > steppers (`TXG_W_STEP`). A value's text is the app's own
(its page's: `4.2 kHz`, `229 ms`); the host is told every write, with a gesture around a drag.

**LFO** (links between sources and controls) uses the app's own matrix, nothing new: its 16 slots (SOURCE,
TARGET, DEPTH 0 .. 200 with 100 none, SPREAD; host ids `7 << 8 | slot x 4 + q`) and its one target list. The bridge's
catalog carries the target list (`txp_catalog_t` `nmt`, `mt_lane`: a lane 0 .. 3, 4 ALL LANES, 5 global, 6 .. 17 lanes
5 .. 16 (each its own, appended); `mt_id`: the
host parameter a target moves on each lane; `mt_learn`: not a legacy entry; filled by `slot_bridge.h` `sb_catalog`
from `mod.c`), and the snapshot the envelopes' and followers' values (`txp_ui_snap_t` `envf`) and VELOCITY, MOD WHEEL, AFTERTOUCH, CC
and RANDOM's (`ext`, `TXP_EXT_N`), so a link's live value follows any source (ACTIVE: the lane's `asrc`, its HOW ACTIVE as set, a global's
the selected lane's). A control's target is
the one the app's own MOD learn would pick; a link is a slot with a source, a target and a depth. The window's 12
sources are LFO 1 .. 8, ENV 1 .. 2 and FOLLOW 1 .. 2, each with a tile (`src_tile_draw`: its name and kind, **MAP**, its live
trace, `moves N controls` / `not connected`). A click on a tile or its MAP (`map_button`, `TXG_W_GRIP`: the label measured, red while armed) enters the source's **mode** (`g->msrc`): a red bar
under the top bar (`draw_mbar`: CLEAR <SOURCE>, DONE; the content moves down by `MB_H`, `g->ct`), the controls the
source can move outlined, the others dimmed and refused (`mode_marks`, `TXG_W_NOMOVE`; a choice), and a drag on a control sets the source's amount instead of the
value (`mamt_at`: the reach's end where the pointer is on the control's own track, `wid_t` `t0`, `tw`; the wheel 4 %,
shift 1 %; a double-click removes; ~0 at release frees the slot; a plain click on a control the source has no link to makes one at +25 %, `g->mv_click`, MAP staying armed). Outside the mode: a control's tags enter their
source's mode (`TXG_W_TAG`), a tile's MAP dragged onto a control makes a link at +25 % and opens the mode
(`TXG_W_GRIP`), the right-click menu offers Move with each source and Remove LFO link (`draw_menu`, `TXG_W_MENU`),
and CLEAR ALL LFO LINKS asks once (`TXG_W_CLRALL`, `TXG_W_CLRYES`, `TXG_W_CLRNO`). Every change is a host parameter's
write (a new link in the first empty slot, spread 0; a full matrix: a message, nothing written); the window keeps the
matrix before each change (`lh_push`, 32 back) and UNDO undoes those first (`lh_undo`), then the app's own; a matrix
change from anywhere else (a preset, the host) forgets them.

- **Top bar**: TEXTURA, HELP (`?` alone), the previous / next factory scene and the scene's name (`*` when edited; a
  name too wide a size down to 10.5 px, never cut; click it for the presets browser), **SAVE** (the scene into a user
  scene U01 .. U16, named; kept in the project's state), **UNDO** (the app's: the last load or engine kept; again:
  redo), the **tempo key** (`tempo_key`, `TXG_W_TKEY`: the tempo and BPM; HOST and a red LED while the host's leads;
  a hollow LED when FOLLOW is HOST and the host gives none). It opens its panel (`draw_tempo`, `OV_TEMPO`, 640 px, under
  the key; a click outside or Esc closes it): TEMPO (- + 1 BPM, Shift 0.1, the wheel on the tempo, TAP as the FM-1's,
  FOLLOW OWN | HOST, the host's line) and GROOVE (TYPE, AMOUNT, SHIFT, then a row per lane in use: its role stepper,
  `role_box`, and its pulse, `pulse_strip`, from the app's groove as published: `txp_ui_lane_t` grole, gpart, gwl,
  gbeats, the slots `gpos` / `gw` from `tx_groove_slots`, the cursor `gcur`; the rows scroll with the wheel). A role
  sets PART and CYCLE as the FM-1's GROOVE LANES page does (`role_set`, `ui_role`). **PLAY ALL / STOP ALL** (the FM-1's REC, `sc_all_toggle`;
  white while every lane is stopped; the selected lane kept), LANES - / +, the output's peak (dB), SETTINGS.
- **The place** (left, about a third of the width): **MAP**, **SPACE** or **M/S** (its tabs, `v` in turn), the
  selected lane's number, family, engine,
  a small square swap-icon button (the engine browser) and colour dot (the picker) at its head. MAP: a half circle, the listener at its centre, L, R
  and FAR inside the place; a dot's angle is the lane's PAN, its distance the engine's **DIST card** (a hollow dot
  when it has none: then a drag moves PAN only). Lanes on one spot fan out a few pixels and share a label
  (`1 Rain on water · 2 · 3 · 4`); a label goes to the first place clear of the dots, the other labels and the edges,
  or is left out (the selected lane's always shows). SPACE: the same place in perspective, each lane's events of the
  last 6 seconds drifting toward the horizon; a drag on the ground moves a lane. M/S: the mix's stereo picture as
  the M/S drawer has it (its goniometer's points and meters, `txg_tick`): a half-circle scope (up the middle, L and R
  at 45 degrees, +S and -S at the sides; a frame under the middle folded up), L R MID SIDE in dB with bars and the
  correlation; it only shows, and the head's lane is left out.
- **Lanes** (right, scrolling): one row a lane in use, ADD LANE under them. A row: number and colour dot (solid red
  for the selected lane), engine and family (cut with `...` before the button) with a small square swap-icon button right after the
  text (22 x 22, as M and S: it selects the lane and opens the engine browser; the same on an empty lane; `TXG_W_SND`,
  the one engine button of a row) and the lane's dice after it (`dice_button`, `TXG_W_DICE`: `txp_ui_roll`, a random
  engine on the lane; on an empty lane one playing sparse, near the centre, `sb_dice_empty` in `plugin/src/slot_bridge.h`,
  the undo a load's), the **event line**, a square **STOP / PLAY** button (`TXG_W_LRUN`, no header; see
  below), **HOW MANY** (six blocks, 1 2 4 10 19 32, none lit OFF; a click on a block
  sets that many, on the top lit one one less), **HOW ACTIVE** (nine blocks), PAN, CH (OFF, 1 .. 16), **VOL**, **M**,
  **S**. A stopped lane reads STOPPED across its event line; a landscape's start (all four stopped, as on the FM-1)
  adds ALL LANES STOPPED under the rows. HOW MANY or HOW ACTIVE starts a lane (the app's own: `sc_count`, `sc_step`).
  After STOP ALL a lane shows what PLAY ALL brings back (the app's `sc.mem_cnt` / `mem_step`, published as
  `txp_ui_lane_t` `mcnt` / `mact`) as outlined blocks. A scene applied with lanes stopped that have a HOW MANY of their
  own (a project or user scene saved after STOP ALL) gets that memory back (`slot_bridge.h` `sb_scene_mem`: the app
  clears it on a load), so PLAY ALL brings them back; with none anywhere PLAY ALL is the FM-1's landscape start
  (lanes 1 .. 3 at HOW MANY 2 / 1 / 1, the rarest HOW ACTIVE). The row's **STOP / PLAY** button (a stop square in ink
  while the lane plays, a red play triangle while it is stopped, dim and inert on an empty lane) is STOP ALL / PLAY
  ALL for one lane: `TXP_EV_LANERUN`, handled in `slot_bridge.h` with the app's own `sc_count` / `sc_step` and the
  same memory (`sc.mem_cnt` / `mem_step`): a stop remembers the lane's HOW MANY and HOW ACTIVE, a play restores them,
  or with none does what PLAY ALL does for a lane with no values (lanes 1 .. 3 at 2 / 1 / 1, any other lane 1, at the
  rarest HOW ACTIVE). STOP ALL keeps what a lane's own stop remembered (the app would overwrite it with OFF), so PLAY
  ALL brings that lane back as it was. The button selects its lane, as M and S do; on an empty lane it does nothing.
  A click anywhere on a row selects its lane (the name
  too: it does not open the browser); the row's controls (STOP / PLAY, HOW MANY, HOW ACTIVE, PAN, CH, VOL, M, S) select it as
  well; only the engine button opens the browser.
- **Drawer** (the selected lane), the SOUND zone: a lifted ground (`C_SND` #221F1E, cards `C_SNDCARD`, lines
  `C_SNDLINE`, its top edge `C_SNDHI`), a 3 px red rail at its left (`SND_RAIL`), the tag SOUND · LANE n · FAMILY
  (`snd_tag`) and at its right the sound's dice (`sdice_button`, `TXG_W_SDICE`, the rows' dice's box and glyph: a click
  sends `TXP_EV_SDICE`, `txp_ui_roll_cards`, which the slot hands to `dice_lane_snd` in `firmware/src/dice.c`: the
  lane's cards rolled as RANDOM's SOUND rolls them, nothing else, the undo a load's; dim and inert on an empty lane,
  whose drawer reads EMPTY over a SOUND key (the engine browser) and a dice beside it, `edice_button`, `TXG_W_EDICE`: the row's dice's roll;
  the left column is as wide as the widest tag, LANE 16 and the widest family, and the dice need, 214 px at least,
  CHANGE ENGINE and STOP LANE sharing the rest, so the dice's right edge is STOP LANE's); its engine (a size down, to
  15 px, when too long; never cut), colour, MANY / ACTIVE / VOL and channel, CHANGE ENGINE and beside it **STOP LANE** / **PLAY LANE** (`TXG_W_DRUN`, the
  row button's twin); **every card** of the engine (up
  to `SCD_MAX`, 8) with its name, its value in its unit, and its hint (the FM-1 manual's line for that card:
  `plugin/card_hints.h`, made from `docs/MANUAL.md` section 5 by `tools/plugin_card_hints.py`; wrapped to the lines that fit above the fader, the last cut with `...`,
  a longer one whole on hover, `TXG_W_TIP`; 11 px in `C_DESC`, two lines), DIST among them; PAN, LEVEL, GROOVE (the
  role stepper, `role_box`: PART and CYCLE in one list) and the lane's pulse under it. A value the modulation moves now
  is red with a `~`. `pcell` draws in the zone set by `g->zone` (1 SOUND, 2 EFFECTS: its colours, the card's sizes).
- **Strip** (bottom), the EFFECTS zone: sunk (`C_FX` #090808, sections `C_FXSEC`, LFO's `C_FXMOV`), a 6 px
  dark gap over it (`C_GAP`) and a 20 px title bar (`C_FXBAND`, its top edge `C_FXBANDHI`: EFFECTS set as the SOUND tag,
  then THE WHOLE MIX, AFTER ALL LANES, LEFT TO RIGHT; `FX_GAP`, `FX_BAND`, in the strip's 150 px; the zones part by
  structure and tone, neutral warm greys, red only on SOUND's rail; at its right end OUTPUT, `out_switch`: its name and a
  switch reading HEADPHONES or SPEAKERS in full, sized by the wider word, a click the other; its arrow, `TXG_W_BINMENU`,
  opens BINAURAL's panel, `draw_bin`, `OV_BIN`: OUTPUT, AMOUNT's slider, HEAD SIZE, two lines of help, over the strip's
  right end, a click outside closes it; SETTINGS has the same three in its BINAURAL group, the last column's top, over
  SOURCE COLOURS), a small › between COMP .. M/S; COMP, DRIVE, FILTER,
  DELAY, REVERB, M/S in the mix's order, each with its picture (COMP's meters:
  IN, OUT and GR read off the app's compressor every app block, `tx_comp_t` `ef` / `es`, `g`, `gr`, their most since
  the last publication, with a VU's ballistics in `txg_tick`; the expanded COMP adds its curve), drive curve, the filter's response with HIGH PASS then LOW PASS marked, the echoes, the tail) and its main values;
  then LFO, two source tiles (the connected ones first; `+n` more). A section's header (or ALL ›) opens its
  **drawer** in place of the lane's drawer, sized to its content (`fxd_h`); the place and the rows stay above it and
  work (they scroll). The open section has a red top edge and reads CLOSE ×; another section switches it, CLOSE or
  Esc closes it. Inside: a large live picture at the left (COMP: big IN / OUT / GR meters and its transfer curve;
  DRIVE: its curve; FILTER: HIGH PASS then LOW PASS over 20 Hz .. 20 kHz (`fr_curve`, each edge peaking by its own resonance), a dot and `176 Hz  64` at each cutoff; its cells CUTOFF (HIGH PASS, LOW PASS) | SHAPE (HP RESONANCE over LP RESONANCE, SLOPE); DELAY: echoes from
  TIME, FEEDBACK and GRAINS; REVERB: its tail), at the right every parameter in small titled groups (`grp_t`,
  `groups`). LFO's drawer has the tabs LFO 1 .. 8 (the LFO's tile, NOW, what it moves, its ten parameters), ENV ·
  FOLLOW (a tile over each of ENV 1 and 2, FOLLOW 1 and 2, their parameters) and MATRIX (MOD 1 .. 16: SOURCE, TARGET,
  DEPTH, SPREAD; MOD CC), and CLEAR ALL LFO LINKS at the right of the tabs.
- **Engine browser** (the header reads ENGINE FOR LANE n): the families and their engines from the app's own tables, each with its source. Type to search;
  arrows, left / right for the family. The engine under the cursor (a click, the arrows once they rest, ▶ PREVIEW)
  **always plays on the lane**, a stopped one too: the window sends `TXP_EV_PREVIEW` (`txp_ui_preview`), and the slot
  (`slot_bridge.h` `sb_pv_play`) saves the lane's state once (engine, HOW MANY / ACTIVE, PLAY ALL's memory, mute,
  cards), sets the engine and, when the lane is stopped, starts it at the preview's MANY / ACTIVE (2 / 4; steppers in
  the panel). **CLOSE** (`txp_ui_preview_end`) puts it all back, the cards once the old engine is in (`sb_pv_cards`);
  **KEEP** keeps the engine and the lane's own state (stopped stays stopped unless the preview's MANY / ACTIVE were
  set). The right panel: the engine's one line (`TXH_ENG` in `plugin/card_hints.h`, the first sentence of each
  engine's text in `docs/MANUAL.md` section 5), the lane's live event line and level, the preview controls. ▶ marks
  the row the lane plays. A project saved during a preview saves the preview's state.
- **Presets browser**: USER (when any), the factory presets by category, the landscapes. The preview shows the
  preset's lanes and plan; **LOAD** loads it the FM-1's way. EFFECTS ON LOAD and PRESETS CHANGE TEMPO under it.
- **SETTINGS**: MIDI IN (each lane's channel; FX CHANNEL; SELECTED CH; MOD CC; **KEYS**: PLAY or FM-1 KEYS), SCALE
  (MODE, SCALE, ROOT, TRANSPOSE), TIMING (the app's tempo, a BPM and a 0.1 BPM step, the host's leading; GROOVE, its
  AMOUNT and SHIFT), LOADING (EFFECTS ON LOAD, PRESETS CHANGE TEMPO, LANES), WINDOW (SIZE 100 .. 200 %, the view),
  BINAURAL (OUTPUT, its AMOUNT, HEAD SIZE: the last column's top) and SOURCE COLOURS under it (in two columns, closer,
  when the sources would not fit in one).
- **KEYS** (a plugin parameter, `MIDI KEYS`, 0x10001, not automatable): **PLAY** (default) leaves SELECTED CH's notes
  to the app (`nt_midi`: the selected lane plays them as sent). **FM-1 KEYS** takes F3 .. G5 on SELECTED CH as the
  FM-1's 27 keys (`fm1_in.notes`, read by `nt_poll` in its LANDSCAPE mode): black groups select lanes 1 .. 4 (held
  600 ms: mute), F#5 MUTE ALL, white F3 .. E4 set HOW MANY, F4 .. G5 HOW ACTIVE; the black keys above G5 select lanes
  5 .. 16. PLAY
  is the default because a DAW's notes are music: tracks and older projects keep playing the selected lane, and the
  FM-1 itself plays USB MIDI notes as sent (its LANDSCAPE keys are its own keys).
- **MUTE ALL**: the rows' **M** header (white while on, ALL MUTED shown, rows dimmed) or F#5 with FM-1 KEYS toggles
  the app's `sc_mute_all`, as the FM-1's F#5; no parameter, never saved, off when a project opens.
- **The selected lane** is the app's own (`sc.sel`): the window shows it and sets it (an event the slot applies), so
  a lane picked by the keys is the window's too, and the state saves it.
- **Colours**: eleven, none red. A colour belongs to a source (the physical model engines run on), not a lane.

The window reads what the audio side last published (each lane's events and peak per app block, the lanes' names,
channels and cards, each parameter's text, the modulation's state, the output's peak) and never waits on the audio
thread; its writes go to the audio thread through a queue, and every parameter it sets is told to the host. It draws
the whole picture into a canvas (`plugin/ui/frui_*`, from Frodhes) and the platform view only shows it, so all three
systems look the same. Activity repaints only the place, the event lines, the drawer and strip and the meter.

The font is Inter Tight (SIL Open Font License 1.1, `assets/fonts/OFL-InterTight.txt`). `make plugin` fetches it
into `.local/fonts` (`tools/get_fonts.sh`, checksum-checked) and embeds it in the plugin; it is never committed. The
licence goes into every bundle's `Contents/Resources` (Windows / Linux: next to the CLAP, in the VST3's Resources).

## Parameters

486 host parameters, by the app's own stable ids, so automation stays put across versions. An id is the
scope times 256 plus the index (`firmware/src/params.c`): lanes 1 .. 4 are scopes 0 .. 3, the FM-1's own; lanes
5 .. 16 are scopes 16 .. 27 (ids 0x1000 .. 0x1BFF). The new globals take indices after the FM-1's (LANE 5 .. 16
CHANNEL 68 .. 79, FX CHANNEL 80, LANES 81). No FM-1 id moved, so NRPN numbers and FM-1 scenes stay valid.

- **PRESET**: F001 .. F110 (not automatable: it loads a whole scene, as a program change does).
- **MIDI KEYS** (0x10001, the plugin's own): PLAY or FM-1 KEYS ([the window](#the-window)); not automatable.
- **Lane 1 .. 16**: ENGINE, HOW MANY, HOW ACTIVE, LEVEL, PAN, CARD 1 .. 8, GROOVE PART, GROOVE CYCLE. A card's meaning
  depends on the lane's engine; its host value is 0 .. 127 onto the card's own range, as its CC. A card the user has
  not set shows its default to the host. An empty lane shows neutral values (LEVEL 100, PAN centre, the rest 0).
  LEVEL is the engine's, as on the FM-1: lanes playing one engine share it.
- **LANES**.
- **Effects**: the grain delay, reverb, compressor, drive and filter, as on their pages.
- **Groove, keys (scale), MIDI IN channels (lanes 1 .. 16, FX CHANNEL), EFFECTS ON LOAD**.
- **LFO 1 .. 8, the envelopes and followers, the matrix (MOD 1 .. 16) and MOD CC**. A modulation target names
  lane 1 .. 4 or ALL LANES, as on the FM-1; ALL LANES reaches lanes 5 .. 16 too.
- **M/S**, appended (0x460 .. 0x463): MID, SIDE, WIDTH (0 .. 100: 0 .. 200 %, 50 = 100 %; the sides' gain after
  SIDE, its own: none of the three moves another) and MONO.
- **OUTPUT**, appended (0x42D, group Output): 0 SPEAKERS, 1 HEADPHONES (the plugin's default; the FM-1's is
  SPEAKERS). How the mix pans its lanes: HEADPHONES places each lane by the delay between the ears and the head's
  shadow (the far ear later and darker), for headphones; SPEAKERS by level alone, for speakers and mixers. At the
  centre the two are the same. A setting, not a sound: in the state, never a scene's, never rolled by the dice.
- **BINAURAL AMOUNT** and **HEAD SIZE**, appended last (0x42E, 0x42F, group Output): HEADPHONES' binaural placing,
  0 .. 100 % of its cues (the far ear's delay, its shadow, the level softening; 100 the default, 0 as SPEAKERS bit for
  bit) and the head it is worked out for, 0 SMALL, 1 MEDIUM (the default), 2 LARGE (a spherical head of radius 7.6,
  8.8, 10.0 cm: the far ear up to 25, 29, 33 samples late at 44.1 kHz below a crossover at a quarter cycle of that
  delay, 1.5 kHz at most, its highs on time so the pair stays whole in mono; its shadow from 2.08, 1.8, 1.58 kHz). Settings,
  as OUTPUT: in the state, never a scene's, never rolled.

The FM-1's tempo, clock, screen and status settings are not host parameters.

A change the app makes itself (a CC, a program change, a scene load) goes back to the host as a parameter change.
Set ENGINE and a card of the new engine in separate steps: a new engine starts from its own cards, so a card value sent
together with the ENGINE change is replaced by the new engine's default (as on the FM-1).

## State

A host project keeps what a user scene keeps (the landscape, each lane's engine, HOW MANY, HOW ACTIVE, level, pan,
mute and cards, the effects, the modulation, the groove, the tempo), the scene loaded last, and the settings that are
parameters (scale, MIDI IN, EFFECTS ON LOAD, PRESETS CHANGE TEMPO, OUTPUT, BINAURAL AMOUNT, HEAD SIZE; a state saved
before them leaves HEADPHONES, 100 %, MEDIUM). It loads as a scene with its effects. Nothing is
written to disk by the plugin: the user scene bank (U01 .. U16, the window's SAVE) is kept in the state.

The state is version 2: the scene record of this build, 2040 bytes with its lane count and all 16 lanes. A project
saved by the 4-lane plugin (version 1, the FM-1's scene record) still loads: lanes 1 .. 4 as saved, the others
empty, LANES 4. The state also keeps the solo (`"solo"`, the lanes soloed as a bit mask), KEYS (`"keys"`), FOLLOW (`"follow"`:
1 OWN, 2 HOST, 3 CLOCK; written once chosen; none: AUTO), the
app's selected lane (`"sel"`), the user scenes (`"umask"`, the slots saved as a bit mask, and `"user"`, each saved
slot's record in hex, in slot order: the FM-1's own scene records, written back into the session's bank on load),
the window's size (`"win"` and `"winh"`, 0 when at the default), the place's view (`"view"`, 1 for SPACE, 2 for M/S) and the
sources' colours (`"col"`, `"source name:colour;..."` for the sources not bone; a source a build has not is
skipped). These keys are optional: a state without them (an older project) loads with no solo, KEYS PLAY, lane 1, no
user scenes, the default window, the MAP and all sources bone. The state stays version 2.

## Sample rates and latency

The app always runs at 44.1 kHz in 256-frame blocks. At 44.1 kHz the output is the app's own; 48 kHz and the
multiples of both (88.2, 96, 176.4, 192, 352.8, 384 kHz) go through an oversampler (a 160/147 polyphase stage, then
half-bands); any other rate from 1 to 1536 kHz through a windowed sinc. The latency is constant per rate: one app
block (256 frames, 5.8 ms) plus the oversampler's delay, 258 frames at 44.1 kHz, 325 at 48 kHz. An event acts from
the start of the app block that holds it, as every event does on the FM-1 (notes are not placed inside a block).

Up to 16 instances play in one process (each holds one of 16 independent copies of the app; the bundle's static data
is about 15 MB for the 16); more play silence and say so in the host's log.

## Tests

`make test-plugin` runs `tools/plugin_gate.py`:

- **equal**: at 44.1 kHz, in the test time (`TEXTURA_PLUGIN_TEST=ms`: the host build's order of events per
  millisecond), the plugin's render of a MIDI script is the host build's (`tests/host.c`, built with `LN_HQ`) sample
  for sample: a lane stopped, notes and CCs on every lane and channel 5 with two presets, a heavy 4-lane scene, and
  every factory preset (`--quick` skips the presets). The plugin has 16 lanes, the host build 4, so this also shows
  that 4-lane content plays in a 16-lane instance exactly as on the FM-1. `lanes16`: the plugin against the 16-lane
  host build (`textura-host-hq16`): sixteen lanes given engines by MIDI, each on its own channel, notes on all
  sixteen channels, an NRPN on lane 12, the effects on channel 5, then a factory preset over them (lanes 5 .. 16
  emptied, LANES back to 4).
- **hq**: the host build with `LN_HQ` plays the heavy scene with the governor's pool unlimited and no lane cut.
- **rates**: at 48, 96 and 88.2 kHz (the oversampler) and 32 kHz (the sinc) the plugin's render equals the host
  build's taken to that rate offline: the residual under -90 dB in the band both resamplers keep.
- **state**: a render's state saved, loaded into a second instance: every parameter reads back the same, and it
  saves the same again, with 4 lanes and with 16 lanes playing; a 4-lane plugin's state (version 1,
  `plugin/tests/fixtures/state_v1.json`) loads into the 16-lane instance (lanes, effects, records, settings); also
  for instances never activated, every parameter set at random by a flush. OUTPUT: HEADPHONES at the start; set to
  SPEAKERS it stays through a preset's load and comes back from the state; a state without it leaves HEADPHONES.
  BINAURAL AMOUNT and HEAD SIZE the same: 100 and MEDIUM at the start, set to 40 and LARGE they stay through the load
  and come back from the state; a state without them leaves the defaults. gui4's second run opens BINAURAL's panel
  (OUTPUT's arrow), sets its HEAD SIZE, drags its AMOUNT, switches its OUTPUT, closes it by a click outside; the dice
  leave them; SETTINGS' BINAURAL sets them too; every text of the panel in its room.
- **cpu**: the time per 512-frame process call at 48 kHz for heavy 4-lane scenes and for 16 heavy lanes (the heavy
  presets' lanes in one state), printed, not judged. On an Apple M-series machine: 4 heavy lanes about 110 .. 130 us
  a call on average (1.0 .. 1.2 % of the 10.7 ms the call has), 16 heavy lanes about 280 us (2.6 %), the worst call
  under 400 us (3.7 %).
- **tempo** (with **state**): a fresh instance (FOLLOW AUTO) with a transport at 96 BPM plays 96.0 (the own 120.0
  kept), without one the own; its state keeps the own tempo, not the host's, and no FOLLOW; a state with FOLLOW OWN
  plays the own though the host sends 96 and saves OWN again; one with HOST plays 96 and saves HOST.
- **gui**: the window without a native view (headless): `plugin/tests/scripts/gui4.txt` (four lanes) and `gui16.txt`
  (sixteen) played, then the window painted to a PNG in two separate runs. Both runs must give the same bytes, and
  the picture must not be empty. Each run also paints SPACE, the M/S view, the engine browser, the presets browser, SETTINGS and
  the colour picker, LFO (LFO 1's mode, a drag in it, the links at rest, the right-click menu), the effect
  drawers (DELAY, COMP, FILTER, REVERB, LFO 1, ENV · FOLLOW, MATRIX), SAVE, a preview on
  a stopped lane and the rows with lane 3 selected (`OUT-space.png`, `OUT-ms-tab.png` ...; all
  must be the same bytes twice too; `gui4.txt` routes three LFOs so the red shows: a lane's PAN, a card, LOW PASS). At each size the tempo key's panel opens under its key inside
  the window (`OUT-tempo.png`): FOLLOW's two keys, - + TAP while the own tempo plays and none while the host's does,
  each lane's GROOVE role the one its PART and CYCLE make, the rows inside the panel with their pulse, every text
  whole; the FILTER card's and drawer's curves show each edge's peak over the 0 dB line where the response peaks there
  and under it where it dips, the drawer's cells CUTOFF | HP RESONANCE over LP RESONANCE, SLOPE beside. A run with a
  host transport at 96 BPM (`--transport 96`, FILTER 40 / 90 / HP RESONANCE 64 / LP RESONANCE 100) must show HOST
  synced and both peaks; the `--gui-test` run turns FOLLOW to OWN (the own tempo plays, + raises it) and back, and
  steps a lane's role in the panel and the selected lane's in the drawer (PART and CYCLE follow).
  Then the window's controls are used (M, S, VOL, a map dot, LANES +, a preset loaded from the browser, an engine kept
  from the engine browser, a lane's channel and EFFECTS ON LOAD in SETTINGS, a colour, a drag in SPACE, HOW MANY and
  HOW ACTIVE blocks, a card dragged and double-clicked back, the strip's HIGH PASS, a parameter in each
  expanded tab, a matrix SOURCE click, MOD CC, KEYS, a SAVE into U01, a row; each effect drawer with all its
  parameters, the rows usable above it, switching and closing; a preview on a stopped lane, its MANY step, CLOSE
  restoring engine, HOW MANY and a card, KEEP keeping the engine with the lane stopped, PLAY ALL's memory intact; a click
  on a row's name and event line selecting, M selecting, the M header's MUTE ALL on and off (the lanes' own M kept), a row's one ENGINE icon button selecting its lane and opening the browser; each lane's STOP / PLAY, in its row and in the drawer, sharing STOP ALL / PLAY ALL's memory, and nothing on an empty lane; LFO: a tile entering its source's mode, a drag setting the amount with the value kept, the wheel, a double-click removing, a control no source moves dimmed and refusing, CLEAR <SOURCE>, DONE, Esc, the tile again, the right-click menu's Move with and Remove LFO link, a tag entering its mode, MAP arming the mode and a plain click on LEVEL linking it at +25 % (the value kept, still armed), MAP again disarming, MAP dropped on a control, the SOUND zone's dice rolling the selected lane's cards alone (UNDO taking them back, none to click on an empty lane), an empty lane's dice beside the drawer's SOUND key (`TXG_W_EDICE`) and its row's giving it an engine, playing, the other lanes, their cards, the effects and the LFO links kept, UNDO emptying it again, CLEAR ALL then UNDO, a full matrix refused with a message, a link kept through the state) and checked against the parameters,
  the events sent to the host, the lane's engine, the mute and solo masks and the saved state (solo, lane, view,
  colour, keys, the user scene). The window at 1200 x 720, 1950 x 1210, 1440 x 1080, 960 x 600 and 840 x 504 (the smallest): the MAP a half
  circle (one scale both ways) with its labels inside the place; MAP | SPACE | M/S in one row with the place's head
  after them, its names whole (the widest sound name at its smallest size too); the M/S view's half circle round
  inside the place under the tabs, its levels and correlation under it, no lane's dot, every text in its room, and
  the view saved (`"view":"2"`); the top bar's items in order and apart, every text in
  its box at its widest (the scene's box at the widest preset name); the two zones (`gui zones`: the drawer's cards
  above the strip's gap, the seven section heads in order 8 px apart under the band, their controls under their heads,
  and every text of the drawer and the strip inside its room, `txg_fits` 5: the tag, every catalogue sound's name and
  family, the left column's lines, the buttons' labels, each name clear of its widest value, the band, the heads, also
  with COMP's drawer open; checked again in every view pictured); HELP's one click, the tour's eight steps
  (each card inside the window and off the part it lights, NEXT, BACK, DONE, SKIP, MANUAL on the last, the keys) and its first-run flag
  (none: it starts; there, or a test run: it does not; it never starts by itself in the tests). KEYS = FM-1 KEYS (`plugin/tests/scripts/keys.txt`):
  the black keys pick a lane, the white keys set its HOW MANY and HOW ACTIVE, G#5 picks lane 5. The card hints must
  be `docs/MANUAL.md`'s (`tools/plugin_card_hints.py --check`). `--shots DIR` keeps a copy of every picture.

On Linux and Windows the same gate runs on that system's CLAP (`make test-plugin-linux`, `make test-plugin-win`;
Windows under wine, which is not Windows: a pass there is a smoke test). The window pictures are then compared with
macOS's (`make plugin-shots` makes those, `tools/plugin_shots_cmp.py` compares): each must be byte-identical, or at
most 2 levels apart on at most 0.01 % of its pixels, since each system's C library may round `sinf` or `powf` in the
last bit. These pictures are taken with `--freeze` (`TEXTURA_PLUGIN_SHOT_FREEZE`, `gui_core.h` `txg_freeze`): what
the audio draws (EVENTS, the meters, the goniometer, FOLLOW's traces) is held empty, since the sound's own last bits
differ between systems too.

The headless host is `build/plugin/txp_clap_render PLUGIN.clap SCRIPT OUT.wav [--rate HZ] [--block N]
[--state-check] [--fuzz SEED] [--inactive] [--cpu-from MS] [--state-in FILE] [--state-out FILE] [--shot OUT.png]
[--shot-w PX] [--shot-h PX] [--gui-test] [--param ID=V] [--get ID] [--list]`; it plays a host-build script's MIDI
lines; `--state-in` loads a state before the activation, `--state-out` saves one after the render; `--param` sets a
parameter before the activation, `--get` prints one after the render, `--list` prints every parameter; `--shot`
paints the window after the render (through a test extension the plugin offers only with `TEXTURA_PLUGIN_GUI_SHOT`
set; the other views next to it), `--gui-test` then uses its controls.

Validators (after `make plugin-deps`):

    .local/plugin-deps/clap-validator/binaries/clap-validator validate build/plugin/bundles/Textura.clap
    sh tools/plugin_vst3_validator.sh                        # the VST3 SDK's own validator (built from the SDK)
    .local/plugin-deps/pluginval/pluginval.app/Contents/MacOS/pluginval --strictness-level 10 \
        --validate build/plugin/bundles/Textura.vst3
    auval -strict -v aumu Txt1 Txtr                          # the Audio Unit, once installed (above)

The VST3 validator passes its 47 tests on macOS and Linux (x86_64 and aarch64), and pluginval at strictness 10
passes on the VST3 (editor tests included). The Audio Unit's checks (`auval -strict`, pluginval) need it installed;
`auval` gives one warning, "Preset name is not retained in retrieved class data", from clap-wrapper's Audio Unit,
which names the class data from its own field.

clap-validator (its Linux build is x86_64 only) passes 35 tests and skips 9 (extensions the plugin does not have) on
macOS; under wine (`tools/plugin_win.sh validate` gives it the `bcryptprimitives.dll` wine 8 lacks) one more is
skipped. `param-set-events` and `param-set-no-cookies` send one random value to every parameter at once, PRESET last,
once by a flush to an instance never activated and once in a process call, then compare what the parameters read: a
modulated card whose route ends while the lane's source switches to another sound gets the sound now's own value back
(mod.c mod_card_back), never the last sound's base, so the two paths agree whatever order the load, the engine switch
and the modulation meet in.

## How it is built

| File | What it does |
| --- | --- |
| `plugin/src/engine_unit.c` | one copy of the app: `firmware/src/textura.c` over `web/web_hal.c`, compiled 16 times (`-DTXP_SLOT=0..15`, `-DTX_MIX_SLOTS=16u`); every symbol static but its table `txp_slot_<n>`, which `plugin/cmake/nm_check.cmake` checks |
| `plugin/src/slot_bridge.h` | a slot's glue: the time (one step a millisecond), the event queue, the audio FIFO, the host parameters, the state |
| `plugin/src/bridge.c` | an instance: the slot it holds, the host's frames onto the app's, the oversampler (`txp_os.h`) and the sinc |
| `plugin/src/textura_clap.c` | the CLAP plugin; clap-wrapper makes the VST3 and the Audio Unit from it |
| `plugin/src/txp_ui.h` | what the window may ask of its instance: the published snapshot, parameter writes with gestures, mute, solo |
| `plugin/gui_core.c` | the window: layout, drawing, input (any platform) |
| `plugin/gui_clap.c` | the CLAP gui extension, and the test extension (`plugin/gui_shot.h`) |
| `plugin/gui_mac.m`, `gui_win.c`, `gui_x11.c` | the platform views behind `plugin/gui_platform.h` (from Frodhes); `plugin/ui/`: frui's canvas and font (from Frodhes) |
| `plugin/src/coro/` | the coroutine the app's main loop runs in (arm64 and x86_64 assembly; Windows: Fibers) |
| `plugin/compat/` | `emscripten.h` for `web_hal.c`, and the Windows shims |
| `tools/plugin_win.sh`, `tools/plugin_linux.sh`, `tools/plugin_pack.sh` | the Windows and Linux builds, checks, tests and zips, and the macOS installer and zip, signed and notarized (from Frodhes); `plugin/tests/docker/`: the Linux build, wine and clap-validator images |
| `.github/workflows/plugin.yml`, `plugin-attach.yml` | the CI build, tests, packages and validators on macOS, Windows and Linux, signed for a release; the packages attached to a release by hand (from Frodhes) |

The engines (`engines/`) are linked once and shared by the 16 copies: they keep no state outside the instances the
app hands them.
