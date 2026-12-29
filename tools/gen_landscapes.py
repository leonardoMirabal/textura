#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""The firmware's landscapes (firmware/src/landscapes.h) from the audition player's (audition/app.js), so the two
never drift: the player is the development view, the firmware plays the same sounds on the same keys.

  gen_landscapes.py           write firmware/src/landscapes.h
  gen_landscapes.py --check   fail (exit 1) if firmware/src/landscapes.h is not what app.js gives (make fw-test)

Read from app.js: FAMILIES (each landscape's sounds: a SOURCE preset and TYPE, with up to 3 of its hosted engine's own
parameters as {"NAME": value} after them (the hosted engine and its parameter ids read from engines/: LS_OVR), or
"#engine" a classic engine, or [name, "#engine"] a classic engine under a name of its own),
QUICK (a classic engine's activity map: its parameters from C4 to C6, a one-shot engine's gap between presses, a turned
engine's gap between turns, a caller's call length, a chord held, a measured curve; the FM-1 keeps only its lanes'
classic engines, the others under LS_QUICK_ALL for the host audit),
COUNT_V, COUNT_N, NCNT, NACT (the HOW MANY and HOW ACTIVE keys)."""
import ast
import math
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "audition" / "app.js"
OUT = ROOT / "firmware" / "src" / "landscapes.h"
ENG = ROOT / "engines"
SND_OVR = 3                                         # TX_SND_OVR (tx_engine.h)


def entries(body):
    """The top-level {...} entries of a C initializer body (comments stripped): each one's text."""
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    out, depth, start, instr = [], 0, 0, False
    for i, ch in enumerate(body):
        if ch == '"' and body[i - 1] != "\\":
            instr = not instr
        if instr:
            continue
        if ch == "{":
            depth += 1
            if depth == 1:
                start = i + 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                out.append(body[start:i])
    return out


def c_table(src, decl):
    i = src.index(decl)
    i = src.index("{", i)
    depth = 0
    for j in range(i, len(src)):
        depth += src[j] == "{"
        depth -= src[j] == "}"
        if depth == 0:
            return src[i + 1:j]
    raise ValueError(decl)


def first_str(e):
    return re.search(r'"([^"]*)"', e).group(1)


def host_params(preset, type_):
    """The engine the source hosts for its preset (by name) and TYPE (tx_eng_source.c host_for), and its parameter
    names in id order."""
    s = (ENG / "tx_eng_source.c").read_text()
    names = re.search(r'"PRESET", NPRE - 1, 0, "the source: ([^"]*)"', s).group(1)
    pre = {m.group(2).strip(): int(m.group(1)) for m in re.finditer(r"(\d+) ([^|]+)", names)}[preset]
    prs = re.search(r"enum \{ (PR_RAIN[^}]*)\}", s).group(1).replace("\n", " ").split(",")
    prs = [x.strip() for x in prs if x.strip()]
    hm = int(re.search(r"#define H_MEMBER (\d+)u", s).group(1))
    fam = [(prs.index(m.group(1)), int(m.group(2)), hm + int(m.group(3)))
           for m in re.finditer(r"\{(PR_\w+), (\d+), H_MEMBER \+ (\d+),", c_table(s, "static const fam_t FAM[]"))]
    host = [first_str(e) for e in entries(c_table(s, "static const host_t HOST[]"))]
    mem = [f for f in fam if f[0] == pre and type_ >= f[1]]
    if mem:
        eng = host[max(mem, key=lambda f: f[1])[2]]
    else:
        row = [int(x) for x in entries(c_table(s, "static const preset_t PRE[NPRE]"))[pre].split(",")[:2]]
        assert row[0] == 2, f"{preset} TYPE {type_}: no hosted engine to set"
        eng = host[row[1]]
    for f in sorted(ENG.glob("tx_eng_*.c")):
        e = f.read_text()
        m = re.search(r'const tx_engine_t tx_eng_\w+ = \{\s*"([^"]+)"', e)
        if m and m.group(1) == eng:
            return eng, [first_str(x) for x in entries(c_table(e, "static const tx_param_t PARAMS"))]
    raise ValueError(eng)


def overrides(snd):
    """A source sound's own values: [(id, value)] for its hosted engine (empty: none)."""
    if len(snd) < 4:
        return []
    eng, names = host_params(snd[1], int(snd[2]))
    assert 1 <= len(snd[3]) <= SND_OVR, (snd[0], f"1 .. {SND_OVR} values of its own")
    out = []
    for n, v in snd[3].items():
        assert n in names and names.index(n) < 64, (snd[0], f"{eng} has no parameter {n}")
        assert n not in ("COUNT", "FIELD"), (snd[0], "COUNT and FIELD are the source's own")
        assert 0 <= int(v) <= 127, (snd[0], n)
        out.append((names.index(n), int(v)))
    return out


def block(src, start, end):
    i = src.index(start) + len(start)
    return src[i:src.index(end, i)]


def families(src):
    t = "[" + block(src, "const FAMILIES = [", "\n];") + "]"
    t = re.sub(r"\[([^\[\]]*)\]\.map\(n => \[n, n, 0\]\)",
               lambda m: repr([[n, n, 0] for n in ast.literal_eval("[" + m.group(1) + "]")]), t)
    return ast.literal_eval(t)


def quick(src):
    t = "{" + block(src, "const QUICK = {", "\n};") + "}"
    t = re.sub(r"(?m)([{,]\s*)([a-z_]+):", r'\1"\2":', t)
    return ast.literal_eval(t)


def level_db(src):
    return ast.literal_eval("{" + block(src, "const LEVEL_DB = {", "\n};") + "}")


def key_db(src):
    return ast.literal_eval("{" + block(src, "const KEY_DB = {", "\n};") + "}")


def trim_q12(db):
    return round(4096 * 10 ** (db / 20))   # (as app.js trimQ12: Math.round)


def const(src, name):
    return ast.literal_eval(re.search(r"\b" + name + r" = ([^,;\n]+(?:\[[^\]]*\])?)", src).group(1))


def c_str(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def generate():
    src = APP.read_text()
    fams, qk, lv, kd = families(src), quick(src), level_db(src), key_db(src)
    # QUICK rows the FM-1 reads: only a lane's classic engine (scape.c sc_quick: a sound's "#engine"); the rest (the
    # player's other quick lanes) after them under LS_QUICK_ALL, for the host audit's activity corners (txaudit -x);
    # "test" (no FM-1 engine) never
    classic = {s[0][1:] if s[0].startswith("#") else s[1][1:] for _, ss in fams for s in ss
               if s[0].startswith("#") or len(s) > 1 and s[1].startswith("#")}
    qk = {e: q for e, q in sorted((kv for kv in qk.items() if kv[0] != "test"), key=lambda kv: kv[0] not in classic)}
    nk_fm1 = sum(e in classic for e in qk)
    assert all(e in classic for e, q in qk.items() if q.get("lin") or q.get("chord")), "LS_LIN / LS_CHORD: FM-1 rows only"
    count_v = ast.literal_eval(re.search(r"const COUNT_V = (\[[^\]]*\])", src).group(1))
    count_n = ast.literal_eval(re.search(r"COUNT_N = (\[[^\]]*\])", src).group(1))
    ncnt = int(re.search(r"NCNT = (\d+)", src).group(1))
    nact = int(re.search(r"NACT = (\d+)", src).group(1))
    nmax = max(len(s) for _, s in fams)
    assert nmax <= 16, "a landscape holds 16 sounds at most (presets.c: the sound in 4 bits)"
    out = ["/* SPDX-License-Identifier: GPL-3.0-only */",
           "/* generated by tools/gen_landscapes.py from audition/app.js (FAMILIES, LEVEL_DB, KEY_DB, QUICK, COUNT_V, COUNT_N, NCNT, NACT): do not edit.",
           " * make fw-landscapes writes it again; make fw-test fails when it no longer matches app.js. */",
           "#ifndef TX_LANDSCAPES_H", "#define TX_LANDSCAPES_H", "#include <stdint.h>", "",
           f"#define LS_N {len(fams)}u                     /* landscapes */",
           f"#define LS_SND_MAX {nmax}u               /* sounds in a landscape at most (16: presets.c keeps one in 4 bits) */",
           f"#define LS_NCNT {ncnt}u                  /* HOW MANY: off, then 1, 2, 4, 10, 19, 32 (the source's COUNT: LS_COUNT_V; shown: LS_COUNT_N) */",
           f"#define LS_NACT {nact}u                  /* HOW ACTIVE: rare .. busy */",
           "typedef struct { const char *name, *src; uint8_t type : 7, eng : 1; uint8_t ovr; uint16_t trim; } ls_sound_t;   /* eng 1: src",
           " * is a classic engine's name; ovr: 1 + its own values' row in LS_OVR (0: none); trim: the sound's own level, Q12",
           " * (4096 = 0 dB: LEVEL_DB) */",
           "typedef struct { const char *name; uint8_t n; ls_sound_t s[LS_SND_MAX]; } ls_family_t;",
           "static const ls_family_t LS[LS_N] = {"]
    ovr = []
    for name, sounds in fams:
        items = []
        for snd in sounds:
            t = trim_q12(lv.get(name, {}).get(snd[0].lstrip("#"), 0))
            if snd[0].startswith("#"):
                items.append(f"{{{c_str(snd[0][1:])}, {c_str(snd[0][1:])}, 0, 1, 0, {t}}}")
            elif len(snd) > 1 and snd[1].startswith("#"):          # [name, "#engine"]: a classic engine, named
                items.append(f"{{{c_str(snd[0])}, {c_str(snd[1][1:])}, 0, 1, 0, {t}}}")
            else:
                o = overrides(snd)
                if o and o not in ovr:
                    ovr.append(o)
                assert 0 <= int(snd[2]) <= 127, snd[0]
                items.append(f"{{{c_str(snd[0])}, {c_str(snd[1])}, {int(snd[2])}, 0, {1 + ovr.index(o) if o else 0}, {t}}}")
        out.append(f"    {{{c_str(name)}, {len(sounds)}, {{" + ", ".join(items) + "}},")
    out.append("};")
    out += ["/* the sounds' own values for their hosted engines (FAMILIES' {\"NAME\": value}; scape.c sends them after the TYPE,",
            " * TX_PID_SND): its parameter id and value, TX_SND_OVR pairs a row (id 0xFF: none) */",
            f"#define LS_NOVR {max(1, len(ovr))}u",
            "static const uint8_t LS_OVR[LS_NOVR][6] = {"]
    for o in ovr or [[]]:
        o = o + [(0xFF, 0)] * (SND_OVR - len(o))
        out.append("    {" + ", ".join(f"{i}, {v}" for i, v in o) + "},")
    out.append("};")
    out += ["/* each sound's key curve (KEY_DB, tools/snd_level.py; scape.c sc_kc_want): a gain in half dB at HOW MANY 1, 3, 6 x",
            " * HOW ACTIVE rare, middle, busy (bilinear between them) */",
            "static const int8_t LS_KC[LS_N][LS_SND_MAX][9] = {"]
    for name, sounds in fams:
        rows = []
        for snd in sounds:
            c = kd.get(name, {}).get(snd[0].lstrip("#"), [0] * 9)
            assert len(c) == 9 and all(-64 <= 2 * v <= 63 for v in c), (name, snd[0])
            rows.append("{" + ", ".join(str(int(round(2 * v))) for v in c) + "}")
        out.append("    {" + ", ".join(rows) + "},")
    out += ["};", "static const uint16_t LS_EXP2[64] = {   /* 2^(i / 64), Q15 */",
            "    " + ", ".join(str(round(32768 * 2 ** (i / 64))) for i in range(64)) + ",", "};"]
    out.append(f"static const uint8_t LS_COUNT_V[LS_NCNT] = {{{', '.join(str(v) for v in count_v)}}};")
    out.append(f"static const uint8_t LS_COUNT_N[LS_NCNT] = {{{', '.join(str(v) for v in count_n)}}};   /* the count shown */")
    lins = [q["lin"] for q in qk.values() if q.get("lin")]
    chords = [q["chord"] for q in qk.values() if q.get("chord")]
    assert all(len(c) == 5 for c in chords), "a chord is 5 keys"
    out += ["/* a classic engine's activity map: each parameter from its value at C4 (lo) to C6 (hi), linear in the step;",
            " * a one-shot engine's presses: the mean gap at C4 (ms) and log2(gap at C6 / gap at C4) in Q16 (0 ms: held);",
            " * hold: 0 a 150 ms press, 1 held and turned over again at those gaps, 2 .. 255 a press (a call) of hold x 100 ms;",
            " * lin: 1 + its measured curve in LS_LIN (0: none); chord: 1 + the keys it holds in LS_CHORD (0: key 60);",
            " * its parameters: LS_QP_NAME / LS_QP_LH from p0, np of them; every_s: the gap at C4 in whole seconds */",
            "typedef struct { const char *eng; int32_t every_oct_q16; uint8_t np, lin, hold, chord, p0, every_s; } ls_quick_t;",
            "#define LS_EVERY_MS(q) ((uint32_t)(q)->every_s * 1000u)",
            "#define LS_CHORD_N 5u",
            f"#define LS_NCHORD {max(1, len(chords))}u",
            "static const uint8_t LS_CHORD[LS_NCHORD][LS_CHORD_N] = {   /* semitones over key 60 */",
            *["    {" + ", ".join(str(int(v)) for v in c) + "}," for c in (chords or [[0] * 5])],
            "};",
            f"#define LS_NLIN {max(1, len(lins))}u",
            "static const uint8_t LS_LIN[LS_NLIN][17] = {   /* the place (0 .. 127) at the keys' 0, 8 .. 120, 127 (tx_lin_tab) */"]
    for t in lins or [[0] * 17]:
        out.append("    {" + ", ".join(str(int(v)) for v in t) + "},")
    qps = [pp for q in qk.values() for pp in q.get("p", [])]
    assert all(0 <= int(lo) <= 255 and 0 <= int(hi) <= 255 for _, lo, hi in qps) and len(qps) < 256
    nq_fm1 = sum(len(q.get("p", [])) for e, q in qk.items() if e in classic)
    assert nq_fm1 >= 1 and nk_fm1 >= 1

    def split(items):                               # the FM-1's entries, then the others under LS_QUICK_ALL
        return ["    " + ", ".join(items[:nq_fm1]) + ",", "#ifdef LS_QUICK_ALL",
                "    " + ", ".join(items[nq_fm1:]) + ",", "#endif"]
    out += ["};", "#ifdef LS_QUICK_ALL   /* every quick lane of the player (the host audit); the FM-1: its lanes' classic engines */",
            f"#define LS_NQP {len(qps)}u", f"#define LS_NQUICK {len(qk)}u", "#else",
            f"#define LS_NQP {nq_fm1}u", f"#define LS_NQUICK {nk_fm1}u", "#endif",
            "static const char *const LS_QP_NAME[LS_NQP] = {", *split([c_str(n) for n, _, _ in qps]), "};",
            "static const uint8_t LS_QP_LH[LS_NQP][2] = {   /* each parameter's value at C4 (lo) and C6 (hi) */",
            *split([f"{{{int(lo)}, {int(hi)}}}" for _, lo, hi in qps]), "};"]
    out += ["static const ls_quick_t LS_QUICK[LS_NQUICK] = {"]
    p0 = 0
    for n, (eng, q) in enumerate(qk.items()):
        if n == nk_fm1:
            out.append("#ifdef LS_QUICK_ALL")
        ps = q.get("p", [])
        ev = q.get("every")
        ems, oct_ = (round(ev[0] * 1000), round(math.log2(ev[1] / ev[0]) * 65536)) if ev else (0, 0)
        assert ems % 1000 == 0 and ems // 1000 <= 255, eng
        li = 1 + lins.index(q["lin"]) if q.get("lin") else 0
        ch = 1 + chords.index(q["chord"]) if q.get("chord") else 0
        hold = 1 if q.get("turn") else round(q["press"] * 10) if q.get("press") else 0
        assert hold == 0 or 1 <= hold <= 255 and (hold == 1) == bool(q.get("turn")), eng
        out.append(f"    {{{c_str(eng)}, {oct_}, {len(ps)}, {li}, {hold}, {ch}, {p0 if ps else 0}, {ems // 1000}}},")
        p0 += len(ps)
    out += ["#endif", "};", "", "#endif", ""]
    return "\n".join(out)


def main():
    text = generate()
    if "--check" in sys.argv[1:]:
        if not OUT.exists() or OUT.read_text() != text:
            print("FAIL  landscapes: firmware/src/landscapes.h differs from audition/app.js (make fw-landscapes)")
            return 1
        print("ok    landscapes: firmware/src/landscapes.h = audition/app.js")
        return 0
    OUT.write_text(text)
    print(f"-> {OUT.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
