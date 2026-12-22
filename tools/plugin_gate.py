#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""The desktop plugin plays what the FM-1 plays (make test-plugin).

The plugin is the app compiled unchanged (plugin/src/engine_unit.c) with 16 lanes (plugin/cmake/slots.cmake
TXP_LANES), so its render of a MIDI script must be the host build's render of the same script (tests/host.c), built
with the same switch (LN_HQ: no CPU limit, nothing thinned): four-lane content against the four-lane host build (the
FM-1's app: the 16-lane plugin plays it sample for sample), sixteen-lane content against the 16-lane host build.

  equal   44.1 kHz, the plugin's test time (TEXTURA_PLUGIN_TEST=ms: the host build's events-per-millisecond order):
          after the latency, the plugin's output is the host build's, sample for sample (the host writes 16 bits with
          a clip: the plugin's float x 32768, clipped the same way, must be equal). stop, lanes, hq, presets (every
          factory preset, not with --quick): against the four-lane build; lanes16 (sixteen lanes playing, every
          channel, then a factory preset over them: lanes 5 .. 16 empty again), against the 16-lane build, whose
          expects must pass too; then the 16-lane build alone: dice16 (a roll fills the empty lanes) and diceimage16
          (120 rolls, each one's stereo image: tools/gen_dice_image.py)
  rates   48, 96 and 88.2 kHz (the oversampler) and 32 kHz (the sinc), the test time: the host build's render taken to
          that rate offline (a long polyphase filter) against the plugin's: the residual under -90 dB of the signal
          below 12 kHz (or a quarter of the rate; the two resamplers' own filters differ in their transition bands)
          (stop: a lane stopped; lanes: notes, CCs and presets on every lane and channel 5; hq: a heavy 4-lane scene;
          without --quick also presets: every factory preset by program change)
  hq      the host build with LN_HQ plays plugin/tests/scripts/hq.txt: the governor's pool has no end, nothing is cut
  state   the shipped time (exact): a render, its state saved and loaded into a second instance, every parameter
          reads back the same and the state saves the same again (four lanes, and sixteen lanes playing); an instance
          never activated, every parameter set at random by a flush (as clap-validator does), the same; and a state
          of the four-lane plugin (plugin/tests/fixtures/state_v1.json: version 1, the FM-1's scene record) loads into
          lanes 1 .. 4, the others empty, LANES 4, its records and settings as they were; OUTPUT (HEADPHONES at
          first) set to SPEAKERS stays through a preset's load and comes back from the state; a state without it
          leaves HEADPHONES; its BINAURAL AMOUNT and HEAD SIZE (100, MEDIUM at first) the same; MUTE ALL by F#5
          (FM-1 KEYS) silent through a preset's load, F#5 again heard; never in the state, a "muteall" key ignored
  cpu     the shipped time at 48 kHz, 512-frame buffers: average and worst time per process call for heavy 4-lane
          scenes (every lane at HOW MANY and HOW ACTIVE 127, the grain delay at all its grains, the reverb up), and
          for sixteen heavy lanes (the four heaviest presets' lanes side by side, by a state)
  gui     the window, headless (no native view): plugin/tests/scripts/gui4.txt (four lanes) and gui16.txt (sixteen)
          played, then the window painted as a PNG twice from two runs (the same bytes: stable), not empty; and the
          window's controls used (M, S, VOL, a map dot, LANES +, a row, MUTE ALL) and checked against the parameters, the events
          to the host, the masks and the saved state (txp_clap_render --shot, --gui-test). --shots DIR keeps a copy of
          the two pictures there.

  tools/plugin_gate.py [--build build/plugin] [--quick] [--only equal,hq,rates,state,cpu,gui] [--shots DIR] [--wine]
                       [--freeze]
--freeze: the window's pictures with what the audio draws held empty (EVENTS, the meters, the goniometer, FOLLOW's
traces: gui_core.h txg_freeze), so the systems' pictures compare exactly (make plugin-shots, the Windows and Linux
tests).
--wine: the Windows build under wine (tools/plugin_win.sh test, in its container): BUILD/txp_clap_render.exe and
BUILD/bundles/CLAP/Textura.clap, every path handed to them as Z:/... (the host build stays native).
Exit 0 when every check passes. Needs numpy and scipy for the rates (skipped without them)."""
import argparse
import hashlib
import json
import math
import os
import shutil
import re
import subprocess
import sys
import wave
from array import array

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPTS = ["tests/scripts/stop.txt", "plugin/tests/scripts/lanes.txt", "plugin/tests/scripts/hq.txt"]
SCRIPTS16 = ["plugin/tests/scripts/lanes16.txt"]   # (against the 16-lane host build)
DICE16 = "plugin/tests/scripts/dice16.txt"   # (the 16-lane host build alone: its expects)
MODL16 = "plugin/tests/scripts/modlanes16.txt"   # (the same: lanes 5 .. 16's own modulation targets)
IMAGE16 = "plugin/tests/scripts/diceimage16.txt"   # (the same: 120 rolls, each one's stereo image; tools/gen_dice_image.py)
V1_STATE = "plugin/tests/fixtures/state_v1.json"   # (the four-lane plugin's state: F034 WATERFALL, a card, effects)
LONG = ["tests/scripts/presets.txt"]   # (not with --quick: every factory preset, 400 s)
HOST_SRC = ["firmware/src/textura.c"]
CFLAGS = ["-O2", "-Wall", "-Wno-unused-function", "-DDINGHY_HOST", "-DLN_HQ", '-DAPP_VER="dev"',
          "-Ifirmware/src", "-Ifirmware/gen", "-Iengines"]
HEAVY = [11, 33, 73, 14]   # the program numbers of 4-lane presets: F012 STORM NEARS, F034 WATERFALL, F074 FOREST
                           # FIRE, F015 HAILSTORM


def run(cmd, env=None, check=True):
    r = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True, text=True)
    if check and r.returncode != 0:
        sys.stderr.write(r.stdout + r.stderr)
        raise SystemExit("failed: " + " ".join(cmd))
    return r


def host_build(out, lanes=4):
    eng = sorted(os.path.join("engines", f) for f in os.listdir(os.path.join(ROOT, "engines")) if f.endswith(".c"))
    deps = [os.path.join(ROOT, d) for d in eng + ["tests/host.c", "web/web_hal.c"]]
    for d in ("firmware/src", "firmware/gen", "engines"):
        deps += [os.path.join(ROOT, d, f) for f in os.listdir(os.path.join(ROOT, d)) if f.endswith((".c", ".h"))]
    if os.path.exists(out) and os.path.getmtime(out) > max(os.path.getmtime(d) for d in deps):
        return
    cc = os.environ.get("CC", "cc")
    lanes_def = [] if lanes == 4 else ["-DTX_MIX_SLOTS=%du" % lanes]
    lanes_def += ["-DSCN_FX_DEF=SCN_FX_ALWAYS"]   # (EFFECTS ON LOAD at the plugin's default, not the FM-1's)
    lanes_def += ["-DOUTPUT_DEF=1u"]               # (OUTPUT at the plugin's default, HEADPHONES, not the FM-1's)
    run(["nice", "-n", "15", cc] + CFLAGS + lanes_def + ["-o", out] + HOST_SRC + eng + ["-lm"])


def read_wav(path):
    with wave.open(path, "rb") as w:
        n, ch, sw = w.getnframes(), w.getnchannels(), w.getsampwidth()
        raw = w.readframes(n)
    return raw, ch, sw, n


def read_float_wav(path):   # 32-bit float, stereo (wave cannot read format 3: read the data chunk directly)
    with open(path, "rb") as f:
        b = f.read()
    at = b.index(b"data") + 8
    a = array("f")
    a.frombytes(b[at:])
    return a


def host_render(host, script, out):
    r = run([host, out, os.path.join(ROOT, script)], check=False)   # (its exit: the script's failed expects)
    raw, ch, sw, n = read_wav(out + ".wav")
    a = array("h")
    a.frombytes(raw)
    return a, r.returncode


WINE = False   # (--wine: the Windows test host under wine, its paths as Z:/...)
FREEZE = False   # (--freeze: the window's pictures with the parts the audio draws held empty, gui_core.h txg_freeze)


def plug_render(exe, bundle, script, out, rate, test=True, extra=()):
    env = dict(os.environ)
    if test:
        env["TEXTURA_PLUGIN_TEST"] = "ms"
    else:
        env.pop("TEXTURA_PLUGIN_TEST", None)
    if FREEZE and "--shot" in extra:
        env["TEXTURA_PLUGIN_SHOT_FREEZE"] = "1"
    else:   # (a shell's export never freezes the manual's pictures)
        env.pop("TEXTURA_PLUGIN_SHOT_FREEZE", None)
    cmd = [exe, bundle, os.path.join(ROOT, script), out, "--rate", str(rate)] + list(extra)
    if WINE:   # (wine passes the environment on: TEXTURA_PLUGIN_TEST reaches the plugin)
        cmd = ["wine"] + [("Z:" + a) if a.startswith("/") else a for a in cmd]
    r = run(cmd, env=env, check=False)
    if r.returncode not in (0, 4):   # (4: --state-check's saved text differs; check_state looks closer)
        sys.stderr.write(r.stdout + r.stderr)
    return r


def compare(h, p):
    """(samples, samples that differ, the first that does, the host's peak): the plugin's float x 32768, clipped
    as the host build writes its 16 bits"""
    try:
        import numpy as np
        hh = np.frombuffer(h.tobytes(), dtype=np.int16).astype(np.int32)
        pp = np.clip(np.rint(np.frombuffer(p.tobytes(), dtype=np.float32).astype(np.float64) * 32768.0),
                     -32767, 32767).astype(np.int32)
        n = min(len(hh), len(pp))
        d = np.nonzero(hh[:n] != pp[:n])[0]
        return n, len(d), int(d[0]) if len(d) else -1, int(np.max(np.abs(hh[:n]))) if n else 0
    except ImportError:
        n = min(len(h), len(p))
        diff, first, peak = 0, -1, 0
        for i in range(n):
            v = int(round(p[i] * 32768.0))
            v = 32767 if v > 32767 else -32767 if v < -32767 else v
            peak = max(peak, abs(h[i]))
            if v != h[i]:
                diff += 1
                first = i if first < 0 else first
        return n, diff, first, peak


def check_equal(args, host, host16, exe, bundle, tmp):
    ok = True
    for s in SCRIPTS + SCRIPTS16 + ([] if args.quick else LONG):
        name = os.path.basename(s)[:-4]
        h, hrc = host_render(host16 if s in SCRIPTS16 else host, s, os.path.join(tmp, "host-" + name))
        if s in SCRIPTS16 and hrc != 0:
            print("FAIL  equal %s: the 16-lane host build failed %d of the script's expects" % (name, hrc))
            ok = False
        r = plug_render(exe, bundle, s, os.path.join(tmp, "plug-" + name + ".wav"), 44100)
        if r.returncode != 0:
            print("FAIL  equal %s: the plugin's render exited %d" % (name, r.returncode))
            ok = False
            continue
        p = read_float_wav(os.path.join(tmp, "plug-" + name + ".wav"))
        n, diff, first, peak = compare(h, p)
        lat = re.search(r"latency (\d+)", r.stdout)
        good = diff == 0 and n > 44100 and peak > 0
        line = "%s  equal %-7s %d frames (latency %s), peak %d, %d samples differ%s" % (
            "ok  " if good else "FAIL", name, n // 2, lat.group(1) if lat else "?", peak, diff,
            " (16 lanes; the host build's expects passed)" if s in SCRIPTS16 and hrc == 0 else "")
        if first >= 0:
            line += ", the first at frame %d" % (first // 2)
        print(line)
        ok = ok and good
    return ok


def check_hq(args, host, tmp):
    r = run([host, os.path.join(tmp, "host-hqx"), os.path.join(ROOT, "plugin/tests/scripts/hq.txt")], check=False)
    n = len(re.findall(r" ok   expect", r.stdout))
    good = r.returncode == 0 and n >= 5
    print("%s  hq: the host build with LN_HQ, %d expects passed (the pool has no end, no lane cut)%s" % (
        "ok  " if good else "FAIL", n, "" if good else "\n" + r.stdout[-2000:]))
    return good


def check_rates(args, host, exe, bundle, tmp):
    try:
        import numpy as np
        from scipy.signal import resample_poly
    except ImportError:
        print("skip  rates: no numpy / scipy")
        return True
    ok = True
    s = SCRIPTS[1]
    name = os.path.basename(s)[:-4]
    h, _ = host_render(host, s, os.path.join(tmp, "host-" + name))
    hs = np.array(h, dtype=np.float64).reshape(-1, 2) / 32768.0
    rates = [48000, 96000] if args.quick else [48000, 96000, 88200, 32000]
    for rate in rates:
        out = os.path.join(tmp, "plug-%s-%d.wav" % (name, rate))
        r = plug_render(exe, bundle, s, out, rate)
        if r.returncode != 0:
            print("FAIL  rate %d: the plugin's render exited %d" % (rate, r.returncode))
            ok = False
            continue
        p = np.array(read_float_wav(out), dtype=np.float64).reshape(-1, 2)
        from math import gcd
        g = gcd(rate, 44100)
        ref = resample_poly(hs, rate // g, 44100 // g, axis=0, window=("kaiser", 12.0))
        n = min(len(ref), len(p)) - rate // 10
        a, b = ref[rate // 10:n], p[rate // 10:n]   # (the edges: the offline filter's own start and end)
        # the band both keep: the two resamplers' transition bands differ (above ~12 kHz, the plugin keeps more of the top octave)
        top = min(12000.0, 0.25 * rate)
        f = np.fft.rfftfreq(len(a), 1.0 / rate)
        keep = f < top
        A, B = np.fft.rfft(a, axis=0)[keep], np.fft.rfft(b, axis=0)[keep]
        res = 10 * np.log10((np.sum(np.abs(B - A) ** 2) + 1e-30) / (np.sum(np.abs(A) ** 2) + 1e-30))
        lim = -90.0
        good = bool(res < lim)
        print("%s  rate %6d: residual %.1f dB of the signal under %.1f kHz (limit %.0f dB)" % (
            "ok  " if good else "FAIL", rate, res, top / 1000.0, lim))
        ok = ok and good
    return ok


SCN_LANES = 16                # the plugin's lanes (plugin/cmake/slots.cmake TXP_LANES)
SCN_STEP, SCN_RUN = 16 + 2 * SCN_LANES, 16 + 3 * SCN_LANES   # scenes.c scn_t (version 2): step[] (HOW ACTIVE), run[]


def scene_bytes(path):
    t = open(path).read()
    m = re.search(r'"scene":"([0-9a-f]+)"', t)
    return bytes.fromhex(m.group(1)) if m else b"", t[:t.index('"scene"')] if '"scene"' in t else t


def state_ok(r, out):
    """the harness's --state-check: (passed, a note). Exit 4: the values read back the same but the state saved again
    differs; a stopped lane's HOW ACTIVE may read 0 then (a stopped lane loads with its step cleared: scenes.c
    scn_apply, scape.c), which plays nothing either way; any other byte is a failure"""
    if r.returncode == 0:
        return True, ""
    if r.returncode != 4:
        return False, ""
    a, ha = scene_bytes(out + ".state1")
    b, hb = scene_bytes(out + ".state2")
    bad = [i for i in range(max(len(a), len(b))) if i >= len(a) or i >= len(b) or a[i] != b[i]]
    ok_i = [i for i in bad if SCN_STEP <= i < SCN_STEP + SCN_LANES and a[SCN_RUN + i - SCN_STEP] == 0
            and b[SCN_RUN + i - SCN_STEP] == 0]
    good = ha == hb and len(a) == len(b) and len(ok_i) == len(bad)
    return good, " (saved again: %d bytes differ, %d of them a stopped lane's HOW ACTIVE)" % (len(bad), len(ok_i))


def lanes16_hold(tmp):
    """lanes16.txt up to its factory preset: sixteen lanes playing when it ends (its state saves sixteen)"""
    sp = os.path.join(tmp, "lanes16-hold.txt")
    with open(os.path.join(ROOT, SCRIPTS16[0])) as f, open(sp, "w") as o:
        for line in f:
            w = line.split()
            if len(w) >= 3 and w[1] == "midi" and w[2] == "0xC0" and int(w[0]) > 2000:
                o.write("%d end\n" % (int(w[0]) - 100))
                break
            o.write(line)
    return sp


def check_state(args, exe, bundle, tmp):
    good = True
    for what, script in (("state", SCRIPTS[1]), ("state, 16 lanes playing", lanes16_hold(tmp))):
        out = os.path.join(tmp, "plug-state.wav" if what == "state" else "plug-state16.wav")
        r = plug_render(exe, bundle, script, out, 48000, test=False, extra=["--state-check"])
        m = re.search(r"state (\d+) bytes, saved again \w+( \w+)?, (\d+) parameters, (\d+) differ", r.stdout)
        g, note = state_ok(r, out)
        print("%s  %s: %s%s" % ("ok  " if g else "FAIL", what, m.group(0) if m else (r.stdout + r.stderr).strip(), note))
        good = good and g
    good = check_v1(exe, bundle, tmp) and good
    good = check_old_cur(exe, bundle, tmp) and good
    end = os.path.join(tmp, "end.txt")
    with open(end, "w") as f:
        f.write("100 end\n")
    for seed in ((1, 2) if args.quick else range(1, 11)):
        out = os.path.join(tmp, "fuzz.wav")
        r = plug_render(exe, bundle, end, out, 48000, test=False,
                        extra=["--state-check", "--inactive", "--fuzz", str(seed)])
        m = re.search(r"state .*", r.stdout)
        g, note = state_ok(r, out)
        print("%s  state, never activated, every parameter at random (seed %d): %s%s" % (
            "ok  " if g else "FAIL", seed, m.group(0) if m else (r.stdout + r.stderr).strip(), note))
        good = good and g
    return good


V1 = dict(snd=16, cnt=20, step=24, run=28, vol=32, pan=36, nrec=40, lfam=42, rec=44)   # scenes.c scn_v1_t (4 lanes)
V2 = dict(snd=16, cnt=16 + SCN_LANES, step=16 + 2 * SCN_LANES, run=16 + 3 * SCN_LANES, vol=16 + 4 * SCN_LANES,
          pan=16 + 5 * SCN_LANES, lf=16 + 6 * SCN_LANES, mute=16 + 7 * SCN_LANES, nrec=20 + 7 * SCN_LANES,
          rec=24 + 7 * SCN_LANES)    # scenes.c scn_t, version 2


def records(b, at, n):
    return sorted((b[at + 4 * i] | b[at + 4 * i + 1] << 8, int.from_bytes(b[at + 4 * i + 2:at + 4 * i + 4], "little", signed=True))
                  for i in range(n))


def check_old_cur(exe, bundle, tmp):
    """a state saved before F101 (no "nf": 100 factory scenes, then the user's) with U05 current ("cur" 104) loads
    with U05 current: saved again, its "cur" is U05's in this build (nf + 4)"""
    end = os.path.join(tmp, "end3000.txt")
    with open(end, "w") as f:
        f.write("3000 end\n")
    base, old, out = (os.path.join(tmp, "plug-oldcur-%s.json" % n) for n in ("base", "old", "out"))
    plug_render(exe, bundle, end, os.path.join(tmp, "plug-oldcur.wav"), 48000, test=False, extra=["--state-out", base])
    try:
        st = json.load(open(base))
        st.pop("nf", None)
        st.update(cur="104", umask="16", user=st["scene"])   # (U05 holds the scene that plays)
        json.dump(st, open(old, "w"), separators=(",", ":"))   # (the plugin reads its own compact form)
        plug_render(exe, bundle, end, os.path.join(tmp, "plug-oldcur2.wav"), 48000, test=False,
                    extra=["--state-in", old, "--state-out", out])
        st2 = json.load(open(out))
        cur, nf = int(st2["cur"]), int(st2["nf"])
        good = cur == nf + 4
        note = "cur %d, nf %d: %s" % (cur, nf, "U%02d" % (cur - nf + 1) if cur >= nf else "F%03d" % (cur + 1))
    except (OSError, ValueError, KeyError) as e:
        good, note = False, str(e)
    print("%s  state saved before F101 (100 factory scenes) with U05 current loads with U05: %s" % ("ok  " if good else "FAIL", note))
    return good


def check_v1(exe, bundle, tmp):
    """the four-lane plugin's state (version 1) into the 16-lane plugin: lanes 1 .. 4 as it had them, the others
    empty, LANES 4, the same records and settings; then saved, it loads and saves the same again"""
    out = os.path.join(tmp, "plug-v1.wav")
    st = os.path.join(tmp, "plug-v1.json")
    end = os.path.join(tmp, "end3000.txt")
    with open(end, "w") as f:
        f.write("3000 end\n")
    r = plug_render(exe, bundle, end, out, 48000, test=False,
                    extra=["--state-in", os.path.join(ROOT, V1_STATE), "--state-out", st, "--state-check"])
    g_rt, note = state_ok(r, out)
    a, ha = scene_bytes(os.path.join(ROOT, V1_STATE))
    try:
        b, hb = scene_bytes(st)
    except (OSError, ValueError):
        b, hb = b"", ""
    bad = []
    if len(a) != 1020 or a[0] != 1:
        bad.append("the fixture is not a version 1 record")
    elif len(b) != 2040 or b[0] != 2:
        bad.append("saved: not a version 2 record (%d bytes)" % len(b))
    else:
        if b[2] != a[2]:
            bad.append("landscape %d, not %d" % (b[2], a[2]))
        if b[3] != 4:
            bad.append("LANES %d, not 4" % (b[3] + 0))
        mute = int.from_bytes(b[V2["mute"]:V2["mute"] + 4], "little")
        lfam = a[V1["lfam"]] | a[V1["lfam"] + 1] << 8
        for k in range(SCN_LANES):
            snd = b[V2["snd"] + k] - 256 if b[V2["snd"] + k] > 127 else b[V2["snd"] + k]
            if k >= 4:
                if snd != -1 or b[V2["run"] + k] or mute >> k & 1:
                    bad.append("lane %d not empty" % (k + 1))
                continue
            for f in ("snd", "run", "vol", "pan") + (("cnt", "step") if a[V1["run"] + k] else ()):
                if b[V2[f] + k] != a[V1[f] + k]:
                    bad.append("lane %d %s %d, not %d" % (k + 1, f, b[V2[f] + k], a[V1[f] + k]))
            if snd >= 0 and b[V2["lf"] + k] != (lfam >> 4 * k & 15):
                bad.append("lane %d family %d, not %d" % (k + 1, b[V2["lf"] + k], lfam >> 4 * k & 15))
            if (mute >> k & 1) != (a[3] >> k & 1):
                bad.append("lane %d mute" % (k + 1))
        ra = records(a, V1["rec"], a[V1["nrec"]] | a[V1["nrec"] + 1] << 8)
        rb = records(b, V2["rec"], b[V2["nrec"]] | b[V2["nrec"] + 1] << 8)
        if ra != rb:
            bad.append("records: %d, not the fixture's %d (%s)" % (len(rb), len(ra), sorted(set(ra) ^ set(rb))[:4]))
        sa = dict(x.split("=") for x in re.search(r'"set":"([^"]*)"', ha).group(1).split(","))
        sb = dict(x.split("=") for x in re.search(r'"set":"([^"]*)"', hb).group(1).split(","))
        if any(sb.get(k) != v for k, v in sa.items()):
            bad.append("settings: %s" % [k for k, v in sa.items() if sb.get(k) != v])
        if '"textura":"2"' not in hb:
            bad.append("saved: not \"textura\":\"2\"")
    good = not bad and g_rt
    print("%s  state of before (version 1, four lanes) into 16 lanes: %s%s" % (
        "ok  " if good else "FAIL", "lanes 1 .. 4 as saved, 5 .. 16 empty, LANES 4, %d records, settings kept" % (
            len(records(a, V1["rec"], a[V1["nrec"]] | a[V1["nrec"] + 1] << 8)) if len(a) == 1020 else 0)
        if not bad else "; ".join(bad[:6]), "" if g_rt else ", saved again: " + (r.stdout + r.stderr).strip()[-300:] + note))
    return good


def check_param_ids(exe, bundle, tmp):
    """the host parameters' ids, ranges and modules are as they were (automation and saved projects hold ids; the
    names are free to change): plugin/tests/fixtures/param_ids.txt, from --list"""
    keys = os.path.join(tmp, "end3000.txt")
    with open(keys, "w") as f:
        f.write("3000 end\n")
    r = plug_render(exe, bundle, keys, os.path.join(tmp, "plug-list.wav"), 48000, extra=["--list"])
    now = [ln.split("\t")[:3] for ln in r.stdout.splitlines() if ln.count("\t") >= 3]
    with open(os.path.join(ROOT, "plugin/tests/fixtures/param_ids.txt")) as f:
        was = [ln.rstrip("\n").split("\t") for ln in f if ln.strip()]
    good = r.returncode == 0 and now == was
    print("%s  host parameter ids, ranges and modules unchanged (%d of %d)" % (
        "ok  " if good else "FAIL", sum(a == b for a, b in zip(now, was)), len(was)))
    return good


OUTPUT_ID = 0x42D   # (params.c PG_OUTPUT: OUTPUT, 0 SPEAKERS, 1 HEADPHONES)
BINAMT_ID, BINHEAD_ID = 0x42E, 0x42F   # (PG_BINAMT, PG_BINHEAD: its BINAURAL AMOUNT 0 .. 100, HEAD SIZE 0 .. 2)


def check_output(exe, bundle, tmp):
    """OUTPUT: HEADPHONES at the start; set to SPEAKERS, it stays through a preset's load (EFFECTS ON LOAD at ALWAYS,
    the plugin's default), goes with the state and comes back from it in another instance; a state without it (saved
    before OUTPUT) leaves the default. Its BINAURAL AMOUNT and HEAD SIZE the same: 100 and MEDIUM at the start, set to
    40 and LARGE they stay through the load and come back from the state; a state without them leaves the defaults"""
    def get(script, extra, pid=OUTPUT_ID):
        r = plug_render(exe, bundle, script, os.path.join(tmp, "plug-out.wav"), 48000, test=False,
                        extra=list(extra) + ["--get", hex(pid)])
        m = re.search(r"param %#x = (\S+)" % pid, r.stdout)
        return float(m.group(1)) if m else None
    end, pc = os.path.join(tmp, "end3000.txt"), os.path.join(tmp, "out-pc.txt")
    with open(end, "w") as f:
        f.write("3000 end\n")
    with open(pc, "w") as f:
        f.write("200 midi 0xC0 11 0\n2500 end\n")
    st, old = os.path.join(tmp, "plug-out.json"), os.path.join(tmp, "plug-out-old.json")
    vals = [get(end, []), get(pc, ["--param", "%#x=0" % OUTPUT_ID, "--state-out", st])]
    vals.append(get(end, ["--state-in", st]))
    try:
        js = json.load(open(st))
        js["set"] = ",".join(x for x in js["set"].split(",") if not x.startswith("%d=" % OUTPUT_ID))
        json.dump(js, open(old, "w"), separators=(",", ":"))
        vals.append(get(end, ["--state-in", old]))
    except (OSError, ValueError, KeyError):
        vals.append(None)
    good = vals == [1.0, 0.0, 0.0, 1.0]
    print("%s  OUTPUT: %s at the start, %s after SPEAKERS and a preset's load, %s from that state, %s from a state "
          "without it" % (("ok  " if good else "FAIL",) + tuple("-" if v is None else ("HEADPHONES" if v else "SPEAKERS")
                                                             for v in vals)))
    st2, old2 = os.path.join(tmp, "plug-bin.json"), os.path.join(tmp, "plug-bin-old.json")
    setb = ["--param", "%#x=40" % BINAMT_ID, "--param", "%#x=2" % BINHEAD_ID]
    bv = [(get(end, [], BINAMT_ID), get(end, [], BINHEAD_ID)),
          (get(pc, setb, BINAMT_ID), get(pc, setb + ["--state-out", st2], BINHEAD_ID)),
          (get(end, ["--state-in", st2], BINAMT_ID), get(end, ["--state-in", st2], BINHEAD_ID))]
    try:
        js = json.load(open(st2))
        js["set"] = ",".join(x for x in js["set"].split(",")
                             if not x.startswith(("%d=" % BINAMT_ID, "%d=" % BINHEAD_ID)))
        json.dump(js, open(old2, "w"), separators=(",", ":"))
        bv.append((get(end, ["--state-in", old2], BINAMT_ID), get(end, ["--state-in", old2], BINHEAD_ID)))
    except (OSError, ValueError, KeyError):
        bv.append((None, None))
    goodb = bv == [(100.0, 1.0), (40.0, 2.0), (40.0, 2.0), (100.0, 1.0)]
    print("%s  OUTPUT's BINAURAL AMOUNT, HEAD SIZE: %s at the start, %s set and after a preset's load, %s from that "
          "state, %s from a state without them" % (("ok  " if goodb else "FAIL",) +
                                                   tuple("%s %s" % (a, ("-" if h is None else ("SMALL", "MEDIUM", "LARGE")[int(h)]))
                                                         for a, h in bv)))
    return good and goodb


HRESO_ID, LRESO_ID = 0x464, 0x436   # (params.c PG_MFHR: the FILTER's HP RESO, appended; 54: its LP RESO, the one RESONANCE of before)


def check_two_reso(exe, bundle, tmp):
    """the FILTER's two resonances: HP RESO 100 and LP RESO 64 go with the state and come back from it, each its own; a
    state whose scene keeps one RESONANCE value (both at 50: one record, LP RESO's, as a scene saved before HP RESO)
    loads it into both"""
    def get(extra, pid):
        r = plug_render(exe, bundle, end, os.path.join(tmp, "plug-reso.wav"), 48000, test=False,
                        extra=list(extra) + ["--get", hex(pid)])
        m = re.search(r"param %#x = (\S+)" % pid, r.stdout)
        return float(m.group(1)) if m else None
    end = os.path.join(tmp, "end3000.txt")
    with open(end, "w") as f:
        f.write("3000 end\n")
    vals = []
    for h, l, n in ((100, 64, "two"), (50, 50, "one")):
        st = os.path.join(tmp, "plug-reso-%s.json" % n)
        sets = ["--param", "%#x=%d" % (HRESO_ID, h), "--param", "%#x=%d" % (LRESO_ID, l), "--param", "0x434=40"]
        vals.append((get(sets + ["--state-out", st], HRESO_ID), get(sets, LRESO_ID)))
        vals.append((get(["--state-in", st], HRESO_ID), get(["--state-in", st], LRESO_ID)))
    good = vals == [(100.0, 64.0), (100.0, 64.0), (50.0, 50.0), (50.0, 50.0)]
    print("%s  FILTER HP RESO / LP RESO: set %s, from the state %s; one value saved %s, from the state %s" % (
        ("ok  " if good else "FAIL",) + tuple("-" if a is None or b is None else "%g / %g" % (a, b) for a, b in vals)))
    return good


def check_tempo(exe, bundle, tmp):
    """the tempo key's FOLLOW (bridge.h TXP_FOLLOW_*: 0 AUTO, never chosen; 1 OWN; 2 HOST): a fresh instance (AUTO)
    with a host transport at 96 BPM plays 96, the own tempo kept (the state's scene keeps the own, not the host's; no
    "follow" in it); without a transport the own plays; a state with FOLLOW OWN plays the own though the host sends 96
    and saves OWN again; one with HOST plays the host's and saves HOST; one with CLOCK (3: a MIDI clock in, none comes)
    plays the own though the host sends 96, saves CLOCK again, and the tempo panel lights OWN for it (AUTO and HOST:
    HOST; gui_core.h txg_follow_lit)"""
    end = os.path.join(tmp, "end3000.txt")
    with open(end, "w") as f:
        f.write("3000 end\n")

    def tempo(extra):
        r = plug_render(exe, bundle, end, os.path.join(tmp, "plug-tempo.wav"), 48000, test=False, extra=list(extra) + ["--tempo"])
        m = re.search(r"tempo (\d+) own (\d+) host (\d+) follow (\d+) synced (\d+) lit (\d+)", r.stdout)
        if not m or r.returncode:
            return None
        v = tuple(int(x) for x in m.groups())
        lit[v[3]] = v[5]
        return v[:5]

    def rd(path):
        return open(path).read() if os.path.exists(path) else ""
    lit = {}
    st = os.path.join(tmp, "plug-tempo-auto.json")
    a = tempo(["--transport", "96", "--state-out", st])
    b = tempo([])
    c = tempo(["--state-in", st])
    txt = rd(st)
    out = {}
    for fol in (1, 2, 3):   # (OWN, HOST, CLOCK written into the state, then saved again)
        si, so = (os.path.join(tmp, "plug-tempo-%d-%s.json" % (fol, n)) for n in ("in", "out"))
        with open(si, "w") as f:
            f.write(txt.replace('"user":"', '"follow":"%d","user":"' % fol, 1))
        out[fol] = (tempo(["--state-in", si, "--transport", "96", "--state-out", so]), '"follow":"%d"' % fol in rd(so))
    own = b[0] if b else -1
    good = (a == (960, own, 960, 0, 1) and b == (own, own, 0, 0, 0) and c is not None and c[0] == own and not c[4] and
            '"follow"' not in txt and out[1] == ((own, own, 960, 1, 0), True) and out[2] == ((960, own, 960, 2, 1), True) and
            out[3] == ((own, own, 960, 3, 0), True) and lit == {0: 2, 1: 1, 2: 2, 3: 1})
    print("%s  tempo FOLLOW: AUTO + transport 96 %s; no transport %s; its state %s (no FOLLOW saved: %s); OWN from a "
          "state + 96 %s (saved again: %s); HOST %s (saved again: %s); CLOCK %s (saved again: %s); the panel's segment lit "
          "(1 OWN, 2 HOST) %s" % (
              "ok  " if good else "FAIL", a, b, c, '"follow"' not in txt, out[1][0], out[1][1], out[2][0], out[2][1],
              out[3][0], out[3][1], lit))
    return good


def check_solo_pc(exe, bundle, tmp):
    """a MIDI program change that loads a scene ends the SOLO, as the window's loads do: a state with lane 3 soloed
    keeps it without one and after a program change onto an empty user scene (U01: nothing loads); a program change
    onto F012 ends it (the state saved after it: no lane soloed)"""
    end = os.path.join(tmp, "solo-end.txt")
    with open(end, "w") as f:
        f.write("3000 end\n")
    base = os.path.join(tmp, "solo-base.json")
    plug_render(exe, bundle, end, os.path.join(tmp, "plug-solo.wav"), 48000, test=False, extra=["--state-out", base])
    try:
        txt = open(base).read()
    except OSError:
        txt = ""
    si = os.path.join(tmp, "solo-in.json")
    with open(si, "w") as f:
        f.write(re.sub(r'"solo":"\d+"', '"solo":"4"', txt, count=1))
    res = {}
    for n, pc in (("none", None), ("empty user", 100), ("F012", 11)):
        sp, so = os.path.join(tmp, "solo-%d.txt" % (pc or 0)), os.path.join(tmp, "solo-out-%d.json" % (pc or 0))
        with open(sp, "w") as f:
            f.write(("500 midi 0xC0 %d 0\n" % pc if pc is not None else "") + "4000 end\n")
        r = plug_render(exe, bundle, sp, os.path.join(tmp, "plug-solo.wav"), 48000, test=False,
                        extra=["--state-in", si, "--state-out", so])
        m = re.search(r'"solo":"(\d+)"', open(so).read()) if r.returncode == 0 and os.path.exists(so) else None
        res[n] = int(m.group(1)) if m else None
    good = '"solo":"' in txt and res == {"none": 4, "empty user": 4, "F012": 0}
    print("%s  SOLO and a MIDI program change: lane 3 soloed from the state, then %s" % ("ok  " if good else "FAIL", res))
    return good


def check_restart(exe, bundle, tmp):
    """the host's transport stopped then playing again starts the app's again: LFO 1 (sine, free, about 0.7 Hz) with
    RESTART ON START, the host playing from 0, stopped from 1 s to 2 s, playing again to 3 s: LFO 1 at the end is where
    it is 1 s after a start (a run that plays 1 s from 0), not 3 s (a run that never stops; the restart at 2 s missed)"""
    def lfo1(end, extra):
        sp = os.path.join(tmp, "rs-%d.txt" % end)
        with open(sp, "w") as f:
            f.write("%d end\n" % end)
        r = plug_render(exe, bundle, sp, os.path.join(tmp, "plug-rs.wav"), 48000, test=False,
                        extra=["--param", "0x500=0", "--param", "0x501=87", "--param", "0x502=0", "--param", "0x508=1",
                               "--transport", "120", "--lfo"] + extra)
        m = re.search(r"lfo (-?\d+)", r.stdout)
        return int(m.group(1)) if m and r.returncode == 0 else None
    a, b, c = lfo1(3000, ["--transport-stop", "1000:2000"]), lfo1(1000, []), lfo1(3000, [])

    def run(extra):   # (the snapshot's transport: txp_snap_t run)
        r = plug_render(exe, bundle, os.path.join(tmp, "rs-3000.txt"), os.path.join(tmp, "plug-rs.wav"), 48000, test=False,
                        extra=extra + ["--tempo"])
        m = re.search(r" run (\d)", r.stdout)
        return int(m.group(1)) if m and r.returncode == 0 else None
    rp, rs = run(["--transport", "120"]), run(["--transport", "120", "--transport-stop", "1000:4000"])
    good = None not in (a, b, c) and abs(a - b) < 2000 and abs(b - c) > 8000 and (rp, rs) == (1, 0)
    print("%s  host transport play, stop, play: LFO 1 (RESTART ON START) at the end %s; 1 s after a start %s; never "
          "stopped %s; the transport the window reads: host playing %s, stopped %s" % ("ok  " if good else "FAIL", a, b, c, rp, rs))
    return good


def check_transport_edges(exe, bundle, tmp):
    """the host's transport edges (bridge.c txp_inst_transport, slot_bridge.h sb_tempo): a host playing without a song
    position for a while (no beats timeline) is not a stop, the app's transport runs on; a stop and a start inside one
    app pass (64-frame blocks, stopped for one of them) still restart LFO 1 (RESTART ON START): at the end it is where
    it is about 2 s after a start, not 3 s; FOLLOW set to OWN while the host plays, then the host stopping: the own
    transport runs on (the host's stop no longer the app's)"""
    sp = os.path.join(tmp, "te-3000.txt")
    with open(sp, "w") as f:
        f.write("3000 end\n")

    def tempo(extra):
        r = plug_render(exe, bundle, sp, os.path.join(tmp, "plug-te.wav"), 48000, test=False, extra=extra + ["--tempo"])
        m = re.search(r"follow (\d+) synced \d+ lit \d+ run (\d)", r.stdout)
        return (int(m.group(1)), int(m.group(2))) if m and r.returncode == 0 else None

    def lfo1(end, extra):
        p2 = os.path.join(tmp, "te-l%d.txt" % end)
        with open(p2, "w") as f:
            f.write("%d end\n" % end)
        r = plug_render(exe, bundle, p2, os.path.join(tmp, "plug-te.wav"), 48000, test=False,
                        extra=["--block", "64", "--param", "0x500=0", "--param", "0x501=87", "--param", "0x502=0",
                               "--param", "0x508=1", "--transport", "120", "--lfo"] + extra)
        m = re.search(r"lfo (-?\d+)", r.stdout)
        return int(m.group(1)) if m and r.returncode == 0 else None
    nob = tempo(["--transport", "120", "--transport-nobeats", "1000:4000"])
    one = [lfo1(3000, ["--transport-stop", "%s:%s" % (a, a + 1)]) for a in (1000, 1004, 1008)]
    ref, never = lfo1(1999, []), lfo1(3000, [])
    own = tempo(["--transport", "120", "--follow-at", "1000:1", "--transport-stop", "2000:5000"])
    good = (nob == (0, 1) and None not in one + [ref, never] and all(abs(x - ref) < 2000 for x in one) and
            abs(ref - never) > 8000 and own == (1, 1))
    print("%s  host transport edges: playing without beats, the transport runs %s; stopped for one 64-frame block: LFO 1 "
          "at the end %s, 2 s after a start %s, never stopped %s; FOLLOW OWN then the host stopped: (FOLLOW, run) %s" % (
              "ok  " if good else "FAIL", nob and nob[1], one, ref, never, own))
    return good


def check_link_live(exe, bundle, tmp):
    """a link from a MIDI source or ACTIVE moves the value the window draws (bridge.h txp_ui_snap_t ext, gui_core.c src_now): MOD 1
    on DRIVE AMOUNT (0x430, at 0) at +50 %, from CC (MOD CC 2) at 0 then 127, and from VELOCITY at a note's 1 then
    127: the drawn live place goes from about 0 to 0.5 (the published values: without them it stays at 0)"""
    def livex(src, line, extra=()):
        sp = os.path.join(tmp, "lx.txt")
        with open(sp, "w") as f:
            f.write("300 midi %s\n1000 end\n" % line)
        r = plug_render(exe, bundle, sp, os.path.join(tmp, "plug-lx.wav"), 48000, test=False,
                        extra=["--param", "0x700=%d" % src, "--param", "0x701=131", "--param", "0x702=150", "--livex", "0x430"] +
                        list(extra))
        m = re.search(r"livex 0x430 ([0-9.]+)", r.stdout)
        return float(m.group(1)) if m and r.returncode == 0 else None
    cc = (livex(12, "0xB0 2 0"), livex(12, "0xB0 2 127"))
    vel = (livex(9, "0x90 60 1"), livex(9, "0x90 60 127"))
    # ACTIVE (a global's: the selected lane's HOW ACTIVE, scape.c sc_act_val): lane 1 stopped; started at HOW ACTIVE 5
    # (ACTIVITY 64) and 9 (127); lane 2 alone at 9 (lane 1, the selected one, stopped)
    act = (livex(13, "0xB0 2 0"), livex(13, "0xB0 21 64\n300 midi 0xB0 22 64"), livex(13, "0xB0 21 64\n300 midi 0xB0 22 127"),
           livex(13, "0xB1 21 64\n300 midi 0xB1 22 127"),
           # lane 1 at 9, its HOW ACTIVE moved down to 1 by MOD 2 (CONSTANT, -100 %): the source stays its own 9
           livex(13, "0xB0 21 64\n300 midi 0xB0 22 127", ["--param", "0x704=15", "--param", "0x705=4", "--param", "0x706=0"]))
    good = (None not in cc + vel + act and all(a < 0.05 and abs(b - 0.5) < 0.02 for a, b in (cc, vel)) and
            act[0] < 0.01 and abs(act[1] - 64 * 258 / 32767 / 2) < 0.01 and abs(act[2] - 0.5) < 0.01 and act[3] < 0.01 and
            abs(act[4] - 0.5) < 0.01)
    print("%s  a link's live value from MIDI (DRIVE AMOUNT, +50 %%): CC 0 / 127 %s; VELOCITY 1 / 127 %s; ACTIVE lane 1 "
          "stopped, HOW ACTIVE 5, 9, lane 2 alone, 9 moved to 1 by a route %s" % ("ok  " if good else "FAIL", cc, vel, act))
    return good


def check_live(exe, bundle, tmp):
    """the lanes' LEVEL, HOW MANY and HOW ACTIVE as the modulation has them now, published per lane (bridge.h
    txp_ui_lane_t llevel, lcnt, lact): LFO 1 (sine, fast) on ALL LANES' three at -50 %, the four lanes started over MIDI;
    SPREAD 0: every lane the same values; SPREAD 32: each lane its own lag, so the lanes' values differ (each moved:
    TXP_MOD_LEVEL | COUNT | ACTIVE)"""
    scr = os.path.join(tmp, "live.txt")
    with open(scr, "w") as f:
        for ch in range(4):
            f.write("300 midi 0x%X 21 64\n300 midi 0x%X 22 64\n" % (0xB0 + ch, 0xB0 + ch))
        f.write("4000 end\n")

    def live(spread):
        extra = ["--param", "0x500=0", "--param", "0x501=100", "--param", "0x509=127"]
        for s, tgt in enumerate((77, 79, 80)):   # (mod.c: ALL LANES' LEVEL, HOW MANY, HOW ACTIVE)
            extra += ["--param", "%#x=1" % (0x700 + 4 * s), "--param", "%#x=%d" % (0x701 + 4 * s, tgt),
                      "--param", "%#x=50" % (0x702 + 4 * s), "--param", "%#x=%d" % (0x703 + 4 * s, spread)]
        r = plug_render(exe, bundle, scr, os.path.join(tmp, "plug-live.wav"), 48000, test=False, extra=extra + ["--live"])
        return [tuple(int(x) for x in m) for m in
                re.findall(r"live (\d+) mod (\d+) level (\d+) many (\d+) active (\d+) pan \d+", r.stdout)] if r.returncode == 0 else []
    a, b = live(0), live(32)
    moved = lambda v: len(v) == 4 and all(x[1] & 13 == 13 for x in v)
    good = (moved(a) and moved(b) and len(set(x[2:] for x in a)) == 1 and len(set(x[2] for x in b)) > 1 and
            len(set(x[3] for x in b)) > 1 and len(set(x[4] for x in b)) > 1)
    print("%s  live LEVEL / HOW MANY / HOW ACTIVE per lane (LFO 1 on ALL LANES): SPREAD 0 %s; SPREAD 32 %s" % (
        "ok  " if good else "FAIL", [x[2:] for x in a], [x[2:] for x in b]))
    return good


def check_muteall(exe, bundle, tmp):
    """MUTE ALL (the FM-1's F#5, no parameter): F#5 over MIDI with FM-1 KEYS mutes every lane, a preset's load keeps
    it (the output silent), F#5 again brings them back; the state never saves it, and a state with a "muteall" key
    still loads, heard"""
    def peak_db(path, a_ms, b_ms):
        try:
            a = read_float_wav(path)
        except (OSError, ValueError):
            return None
        s = a[2 * (a_ms * 441 // 10):2 * (b_ms * 441 // 10)]
        pk = max((abs(x) for x in s), default=0.0)
        return 20.0 * math.log10(pk) if pk > 0 else -200.0
    keys = ["--param", "0x10001=1"]
    head = "200 midi 0xC0 11 0\n1500 midi 0x90 78 100\n1550 midi 0x80 78 0\n2500 midi 0xC0 12 0\n"
    scripts = {"plain": "200 midi 0xC0 11 0\n2500 midi 0xC0 12 0\n9000 end\n", "on": head + "9000 end\n",
               "back": head + "7000 midi 0x90 78 100\n7050 midi 0x80 78 0\n9000 end\n", "end": "3000 end\n"}
    paths = {}
    for n, t in scripts.items():
        paths[n] = os.path.join(tmp, "ma-%s.txt" % n)
        with open(paths[n], "w") as f:
            f.write(t)
    st, new = os.path.join(tmp, "plug-ma.json"), os.path.join(tmp, "plug-ma-new.json")
    rc = []
    for n, extra in (("plain", keys), ("on", keys + ["--state-out", st]), ("back", keys)):
        rc.append(plug_render(exe, bundle, paths[n], os.path.join(tmp, "plug-ma-%s.wav" % n), 44100, test=False,
                              extra=extra).returncode)
    p0, p1, p2 = (peak_db(os.path.join(tmp, "plug-ma-%s.wav" % n), 7500, 9000) for n in ("plain", "on", "back"))
    saved, p3 = None, None
    try:
        txt = open(st).read()
        saved = '"muteall"' in txt
        js = json.loads(txt)
        js["muteall"] = "1"
        json.dump(js, open(new, "w"), separators=(",", ":"))
        out = os.path.join(tmp, "plug-ma-new.wav")
        rc.append(plug_render(exe, bundle, paths["end"], out, 44100, test=False, extra=["--state-in", new]).returncode)
        p3 = peak_db(out, 2000, 3000)
    except (OSError, ValueError, KeyError):
        rc.append(-1)
    good = (rc == [0, 0, 0, 0] and saved is False and None not in (p0, p1, p2, p3) and p1 < p0 - 30.0 and
            p2 > p0 - 6.0 and p3 > -40.0)
    fmt = lambda v: "-" if v is None else "%.1f" % v
    print("%s  MUTE ALL: F#5 (FM-1 KEYS) then a preset's load: peak %s dB (unmuted %s); F#5 again: %s dB; the state "
          "%s it; a state with \"muteall\" loads, heard (%s dB)" % ("ok  " if good else "FAIL", fmt(p1), fmt(p0), fmt(p2),
                                                                   "-" if saved is None else ("SAVES" if saved else "never saves"), fmt(p3)))
    return good


def heavy16_state(exe, bundle, tmp):
    """a state with sixteen heavy lanes: the four heaviest presets' lanes side by side (each preset loaded and saved
    by the plugin, its lanes put at 4j .. 4j + 3), every one at HOW MANY and HOW ACTIVE their most, LANES 16"""
    scenes = []
    for prog in HEAVY:
        sp = os.path.join(tmp, "pc-%d.txt" % prog)
        with open(sp, "w") as f:
            f.write("200 midi 0xC0 %d 0\n2500 end\n" % prog)
        st = os.path.join(tmp, "pc-%d.json" % prog)
        plug_render(exe, bundle, sp, os.path.join(tmp, "pc-%d.wav" % prog), 48000, test=False, extra=["--state-out", st])
        scenes.append(scene_bytes(st))
    b = bytearray(scenes[0][0])
    for j, (s, _) in enumerate(scenes):
        for k in range(4):
            d = 4 * j + k
            for f in ("snd", "vol", "pan", "lf"):
                b[V2[f] + d] = s[V2[f] + k]
            on = s[V2["snd"] + k] < 128
            b[V2["cnt"] + d], b[V2["step"] + d], b[V2["run"] + d] = (6, 14, 1) if on else (0, 0, 0)
    b[3] = SCN_LANES
    b[V2["mute"]:V2["mute"] + 4] = bytes(4)
    n = b[V2["nrec"]] | b[V2["nrec"] + 1] << 8
    keep = [r for r in records(b, V2["rec"], n) if (r[0] >> 8) not in (0, 1, 2, 3)]   # (no lane's card: lanes moved)
    rec = bytearray()
    for i, v in keep:
        rec += i.to_bytes(2, "little") + v.to_bytes(2, "little", signed=True)
    b[V2["nrec"]:V2["nrec"] + 2] = len(keep).to_bytes(2, "little")
    b[V2["rec"]:] = bytes(rec) + bytes(len(b) - V2["rec"] - len(rec))
    path = os.path.join(tmp, "heavy16.json")
    hdr = scenes[0][1]
    with open(path, "w") as f:
        f.write(hdr + '"scene":"' + b.hex() + '"}')
    return path


def heavy_script(path, prog):
    with open(path, "w") as f:
        f.write("500 midi 0xC0 %d 0\n" % prog)
        for ch in range(4):
            f.write("3000 midi 0x%X 21 127\n3000 midi 0x%X 22 127\n" % (0xB0 + ch, 0xB0 + ch))
        for cc, v in ((102, 90), (105, 127), (104, 90), (91, 100), (86, 110)):
            f.write("3100 midi 0xB4 %d %d\n" % (cc, v))
        for k, ch in enumerate(range(4)):
            f.write("%d midi 0x%X %d 110\n" % (4000 + 300 * k, 0x90 + ch, 48 + 5 * k))
        f.write("%d end\n" % (14000 if args_quick else 24000))


args_quick = False


GUI = [("gui4", "plugin/tests/scripts/gui4.txt"), ("gui16", "plugin/tests/scripts/gui16.txt")]
GUI_COMP = ["--param", "0x41a=1", "--param", "0x41b=127", "--param", "0x41e=4", "--param", "0x426=2"]   # gui4: COMP
#                                         on, THR -40 dBFS, 6:1 (its meters live in the pictures; the gui test checks they
#                                         are fed); EFFECTS ON LOAD NEVER, so the script's preset keeps them


GUI_FILTER = ["--param", "0x434=40", "--param", "0x435=90", "--param", "0x464=64", "--param", "0x436=100"]   # FILTER:
#                                         HIGH PASS 40, LOW PASS 90, HP RESONANCE 64, LP RESONANCE 100 (both peaks)


GUI_VIEWS = ("", "space", "ms-tab", "sounds", "presets", "settings", "colour", "mode", "drag", "links", "menu", "fx", "comp", "filter", "reverb", "ms", "lfo",
             "env", "matrix", "tempo", "save", "random-list", "stopped", "preview", "replay", "rows", "lane-stopped", "rain") + tuple("tour-%d" % i for i in range(1, 9))   # clap_render
#                                        --shot: x.png, x-space.png, x-ms-tab.png ... (the movement: LFO 1's mode, a drag in it, the
#                                        links at rest, the right-click menu; the effects' drawers: DELAY, COMP, FILTER, REVERB, M/S,
#                                        MOVEMENT's LFO 1, ENV, the matrix; the tempo key's panel; STOP ALL, the sound browser's preview on a
#                                        stopped lane, PLAY ALL; the rows with lane 3 selected; a lane stopped by its own
#                                        button; Rain on a roof's drawer; RANDOM's list, the top bar's dice's arrow; the
#                                        tour's eight steps, HELP's one click)
GUI_TEST_VIEWS = ("dice-lane", "dice-sound", "random-none", "random", "save-replace", "save-full", "output", "output-speakers",
                  "binaural", "binaural-speakers")
#                                        clap_render --gui-test's (gui4's second run): a row's dice rolled (its hint hovered),
#                                        ROLL with nothing ticked, ROLL with all four; SAVE on a used preset (SAVE replaces
#                                        it), all 16 used; OUTPUT on HEADPHONES, then SPEAKERS; BINAURAL's panel, then on SPEAKERS
#                                        (kept with --shots)
GUI_SIZES = ((1200, 720), (1950, 1210), (1440, 1080), (960, 600), (840, 504))   # real DAW window sizes and the smallest
#                                        the window takes (gui_size.h): the MAP round in its place, the top bar, the tour


def check_gui(args, exe, bundle, tmp):
    ok = True
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "plugin_card_hints.py"), "--check"],
                       capture_output=True, text=True)
    print("%s  gui card hints: %s" % ("ok  " if r.returncode == 0 else "FAIL", (r.stdout + r.stderr).strip()))
    ok = ok and r.returncode == 0
    # KEYS = FM-1 KEYS: SELECTED CH's notes are the FM-1's keys (plugin/tests/scripts/keys.txt): lane 2 picked by its
    # black keys, its HOW MANY and HOW ACTIVE by the white ones, lane 5 by the first black key past G5; the app's
    # selected lane (the window's too) in the state
    st = os.path.join(tmp, "keys.json")
    r = plug_render(exe, bundle, "plugin/tests/scripts/keys.txt", os.path.join(tmp, "keys.wav"), 44100, test=False,
                    extra=["--param", "0x10001=1", "--param", "0x451=7", "--get", "0x101", "--get", "0x102",
                           "--state-out", st])
    got = dict(re.findall(r"param (0x[0-9a-f]+) = (\S+)", r.stdout))
    sel = re.search(r'"sel":"(\d+)"', open(st).read()).group(1) if os.path.exists(st) else "?"
    good = r.returncode == 0 and got.get("0x101") == "4" and got.get("0x102") == "3" and sel == "4"
    print("%s  gui KEYS = FM-1 KEYS: lane 2 HOW MANY %s, HOW ACTIVE %s, then lane %s selected" % (
        "ok  " if good else "FAIL", got.get("0x101"), got.get("0x102"), int(sel) + 1 if sel.isdigit() else sel))
    ok = ok and good
    for w, h in GUI_SIZES:   # every view at each size (the map's own check: clap_render's "gui map")
        png = os.path.join(tmp, "size-%dx%d.png" % (w, h))
        r = plug_render(exe, bundle, GUI[0][1], os.path.join(tmp, "size.wav"), 44100, test=False,
                        extra=GUI_COMP + ["--shot", png, "--shot-w", str(w), "--shot-h", str(h)])
        m = re.search(r"gui map: .*", r.stdout)
        good = r.returncode == 0 and os.path.exists(png) and m is not None
        print("%s  gui %d x %d: %s" % ("ok  " if good else "FAIL", w, h, m.group(0)[9:] if m else (r.stdout + r.stderr)[-300:]))
        ok = ok and good
        if good and args.shots:
            os.makedirs(args.shots, exist_ok=True)
            shutil.copy(png, os.path.join(args.shots, "textura-window-%dx%d.png" % (w, h)))
    # a host's tempo (FOLLOW HOST, synced: the key's red LED, the panel's HOST line) and FILTER's two peaks (HIGH PASS
    # 40 at HP RESONANCE 64, LOW PASS 90 at LP RESONANCE 100): the tempo panel, the FILTER card and drawer as they show them
    png = os.path.join(tmp, "host96.png")
    r = plug_render(exe, bundle, GUI[0][1], os.path.join(tmp, "host96.wav"), 44100, test=False,
                    extra=GUI_COMP + ["--transport", "96"] + GUI_FILTER + ["--shot", png])
    mt, mf = re.search(r"gui tempo: .*", r.stdout), re.search(r"gui filter: .*", r.stdout)
    good = (r.returncode == 0 and mt is not None and ", synced" in mt.group(0) and "host 96.0" in mt.group(0) and
            mf is not None and "right" in mf.group(0))
    print("%s  gui with a host at 96 BPM: %s; %s" % ("ok  " if good else "FAIL", mt.group(0)[4:] if mt else "?",
                                                     mf.group(0)[4:] if mf else (r.stdout + r.stderr)[-300:]))
    ok = ok and good
    if good and args.shots:
        os.makedirs(args.shots, exist_ok=True)
        for view in ("", "tempo", "filter"):
            shutil.copy(os.path.join(tmp, "host96" + ("-" + view if view else "") + ".png"),
                        os.path.join(args.shots, "textura-window-host96%s.png" % ("-" + view if view else "")))
    for name, script in GUI:
        shas = []
        for run_i in range(2):
            png = os.path.join(tmp, "%s-%d.png" % (name, run_i))
            r = plug_render(exe, bundle, script, os.path.join(tmp, name + ".wav"), 44100, test=False,
                            extra=(GUI_COMP if name == "gui4" else []) + ["--shot", png] +
                            (["--gui-test"] if run_i == 1 and name == "gui4" else []))
            good = r.returncode == 0 and os.path.exists(png)
            if not good:
                sys.stderr.write(r.stdout + r.stderr)
                ok = False
                break
            h = hashlib.sha256()
            for view in GUI_VIEWS:   # the map, then SPACE, the browsers, SETTINGS, the colour picker: all the same twice
                with open(png if not view else png[:-4] + "-" + view + ".png", "rb") as f:
                    h.update(f.read())
            shas.append(h.hexdigest())
            for line in r.stdout.splitlines():
                if line.startswith("gui ") and run_i == 1:
                    print("info  %s: %s" % (name, line[4:]))
        if len(shas) == 2:
            same = shas[0] == shas[1]
            print("%s  gui %s: the window and its views painted twice, %s (%s)" % ("ok  " if same else "FAIL", name,
                  "the same" if same else "DIFFERENT", shas[0][:12]))
            ok = ok and same
            if args.shots:
                os.makedirs(args.shots, exist_ok=True)
                for view in GUI_VIEWS:
                    shutil.copy(os.path.join(tmp, name + "-0" + ("-" + view if view else "") + ".png"),
                                os.path.join(args.shots, "textura-window-%s%s.png" % (name, "-" + view if view else "")))
                for view in GUI_TEST_VIEWS if name == "gui4" else ():
                    src = os.path.join(tmp, name + "-1-" + view + ".png")
                    if os.path.exists(src):
                        shutil.copy(src, os.path.join(args.shots, "textura-window-%s-%s.png" % (name, view)))
    return ok


def check_cpu(args, exe, bundle, tmp):
    progs = HEAVY[:2] if args.quick else HEAVY
    for prog in progs:
        sp = os.path.join(tmp, "heavy-%d.txt" % prog)
        heavy_script(sp, prog)
        r = plug_render(exe, bundle, sp, os.path.join(tmp, "heavy-%d.wav" % prog), 48000, test=False,
                        extra=["--block", "512", "--cpu-from", "5000"])
        m = re.search(r"cpu .*", r.stdout)
        print("info  cpu F%03d (4 lanes at 127, grain delay full): %s" % (prog + 1, m.group(0) if m else "?"))
    st = heavy16_state(exe, bundle, tmp)
    sp = os.path.join(tmp, "heavy16.txt")
    with open(sp, "w") as f:
        for cc, v in ((102, 90), (105, 127), (104, 90), (91, 100), (86, 110)):
            f.write("1000 midi 0xB4 %d %d\n" % (cc, v))
        for ch in range(16):
            f.write("%d midi 0x%X %d 110\n" % (2000 + 150 * ch, 0x90 + ch, 40 + 3 * ch))
        f.write("%d end\n" % (14000 if args.quick else 24000))
    r = plug_render(exe, bundle, sp, os.path.join(tmp, "heavy16.wav"), 48000, test=False,
                    extra=["--block", "512", "--cpu-from", "5000", "--state-in", st])
    m = re.search(r"cpu .*", r.stdout)
    print("info  cpu 16 heavy lanes (F012, F034, F074, F015 side by side, all at their most, grain delay full): %s" % (
        m.group(0) if m else "? " + (r.stdout + r.stderr)[-300:]))
    return True


def main():
    global args_quick, WINE, FREEZE
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default="build/plugin")
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--only", default="equal,hq,rates,state,cpu,gui")
    ap.add_argument("--shots", default="")
    ap.add_argument("--freeze", action="store_true")
    ap.add_argument("--wine", action="store_true")
    args = ap.parse_args()
    args_quick = args.quick
    WINE = args.wine
    FREEZE = args.freeze
    build = os.path.join(ROOT, args.build)
    exe = os.path.join(build, "txp_clap_render" + (".exe" if WINE else ""))
    bundle = os.path.join(build, "bundles", "CLAP" if WINE else "", "Textura.clap")
    tmp = os.path.join(build, "gate")
    os.makedirs(tmp, exist_ok=True)
    host = os.path.join(build, "textura-host-hq")
    host16 = os.path.join(build, "textura-host-hq16")
    only = args.only.split(",")
    if "equal" in only or "rates" in only or "hq" in only:
        host_build(host)
    if "equal" in only:
        host_build(host16, lanes=SCN_LANES)
    ok = True
    if "equal" in only:
        ok = check_equal(args, host, host16, exe, bundle, tmp) and ok
        r = run([host16, os.path.join(tmp, "dice16"), os.path.join(ROOT, DICE16)], check=False)   # (its expects)
        print("%s  dice16: a roll gives the empty lanes in use a sound, playing (%s)" % (
            "ok  " if r.returncode == 0 else "FAIL", DICE16))
        if r.returncode:
            sys.stderr.write(r.stdout[-800:])
        ok = ok and r.returncode == 0
        r = run([host16, os.path.join(tmp, "modlanes16"), os.path.join(ROOT, MODL16)], check=False)   # (its expects)
        print("%s  modlanes16: lanes 5 .. 16 each a modulation target of its own, moved within its range (%s)" % (
            "ok  " if r.returncode == 0 else "FAIL", MODL16))
        if r.returncode:
            sys.stderr.write("".join(l + "\n" for l in r.stdout.splitlines() if "FAIL" in l)[-1600:])
        ok = ok and r.returncode == 0
        r = run([host16, os.path.join(tmp, "diceimage16"), os.path.join(ROOT, IMAGE16)], check=False)   # (its expects)
        print("%s  diceimage16: after each of 120 rolls the stereo image balanced and whole in mono (%s)" % (
            "ok  " if r.returncode == 0 else "FAIL", IMAGE16))
        if r.returncode:
            sys.stderr.write("".join(l + "\n" for l in r.stdout.splitlines() if "FAIL" in l)[-1600:])
        ok = ok and r.returncode == 0
    if "hq" in only:
        ok = check_hq(args, host, tmp) and ok
    if "rates" in only:
        ok = check_rates(args, host, exe, bundle, tmp) and ok
    if "state" in only:
        ok = check_state(args, exe, bundle, tmp) and ok
        ok = check_param_ids(exe, bundle, tmp) and ok
        ok = check_output(exe, bundle, tmp) and ok
        ok = check_two_reso(exe, bundle, tmp) and ok
        ok = check_muteall(exe, bundle, tmp) and ok
        ok = check_tempo(exe, bundle, tmp) and ok
        ok = check_live(exe, bundle, tmp) and ok
        ok = check_restart(exe, bundle, tmp) and ok
        ok = check_transport_edges(exe, bundle, tmp) and ok
        ok = check_link_live(exe, bundle, tmp) and ok
        ok = check_solo_pc(exe, bundle, tmp) and ok
    if "gui" in only:
        ok = check_gui(args, exe, bundle, tmp) and ok
    if "cpu" in only:
        check_cpu(args, exe, bundle, tmp)
    print("plugin gate: " + ("ok" if ok else "FAILED"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
