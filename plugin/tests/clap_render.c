/* SPDX-License-Identifier: GPL-3.0-only */
/* A headless CLAP host for the plugin's tests: loads a .clap, plays a host-build script's MIDI lines through it
 * (tests/host.c's format: "T midi ST D1 D2", "T end"; and "T param ID V": a host parameter's value at T, as a host's
 * automation; every other line is ignored) and writes the output as a 32-bit
 * float WAV, the latency's frames dropped (the output starts at the app's own frame 0).
 *
 *   txp_clap_render PLUGIN.clap SCRIPT OUT.wav [--rate HZ] [--block N] [--keep-latency] [--state-check] [--cpu-from MS]
 *                   [--fuzz SEED] [--inactive] [--state-in FILE] [--state-out FILE] [--shot OUT.png] [--shot-w PX]
 *                   [--gui-test] [--transport BPM] [--transport-stop A:B] [--transport-nobeats A:B] [--follow-at MS:SRC]
 *                   [--tempo] [--live] [--lfo] [--livex ID]
 *
 * --rate     the host's rate (44100 by default); --block  frames a process call (512)
 * --fuzz SEED  before the activation, every automatable parameter at a random value (one flush)
 * --inactive  no activation and no render (with --state-check: the state of an instance never activated)
 * --cpu-from MS  time only the process calls from that millisecond on (after a scene's load)
 * --state-in FILE  a state loaded before the activation (and the fuzz), as a host restoring a project
 * --state-out FILE  the state saved after the render (or without one, --inactive)
 * --shot OUT.png  after the render: the window (a headless one, no native view) painted at --shot-w pixels wide (1200
 *            by default) as a PNG; exit 5 when it looks empty
 *            and the top bar's items apart, their texts whole; HELP's menu and the tour (every step's card inside the
 *            window and off the part it lights; NEXT, BACK, DONE, SKIP, the keys; the first-run flag), their pictures
 * --gui-test  with --shot, after it: clicks and drags in the window (M, S, VOL, a map dot, LANES +, a row), checked
 *            against the parameters, the host's events, the masks and the saved state (exit 5 when one fails)
 * --transport BPM  a host transport in every process call: playing from frame 0 at BPM, 4/4, its beats and seconds
 * --transport-stop A:B  with --transport: stopped from A to B ms (its song position held), then playing on from there
 * --transport-nobeats A:B  with --transport: playing from A to B ms without a song position (no beats timeline)
 * --follow-at MS:SRC  the tempo key's FOLLOW set to SRC (bridge.h TXP_FOLLOW_*) at MS, as its panel sets it
 * --livex ID  after the render: parameter ID's live place on its fader as the window draws it (0 .. 1; none: not moved)
 * --tempo    after the render: the tempo as the app published it (playing, own, the host's, FOLLOW, synced; BPM x 10)
 * --live     after the render: each used lane's values as the modulation has them now, as the app published them
 *            (what it moves, LEVEL, HOW MANY, HOW ACTIVE, PAN)
 * --lfo      after the render: LFO 1 .. 8's values as the app published them (Q15)
 * --state-check  after the render: save the state, load it into a second instance, check every parameter reads
 *            back the same (exit 3 when not) and that it saves the same text again (exit 4 when not: both kept as
 *            OUT.wav.state1, .state2)
 * It prints the latency, and the time each process call took: average and worst, in microseconds and as a share of the
 * buffer's own duration (the CPU the plugin needs on this machine; tools/plugin_gate.py). */
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <clap/clap.h>

#include "gui_shot.h"

typedef struct { uint32_t t; uint8_t st, d1, d2, param; uint32_t pid; double pv; } sev_t;   /* (param: a "param" line) */
static sev_t ev[16384];
static uint32_t nev, end_ms = 6500;

static void read_script(const char *path)
{
    char line[256], what[16];
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); exit(1); }
    while (fgets(line, sizeof line, f) && nev < 16384u) {
        unsigned t = 0, a = 0, b = 0, c = 0;
        if (line[0] == '#' || sscanf(line, "%u %15s", &t, what) != 2) continue;
        if (!strcmp(what, "end")) { end_ms = t; continue; }
        if (!strcmp(what, "param")) {
            unsigned id = 0;
            double v = 0.0;
            if (sscanf(line, "%*u %*s %i %lf", (int *)&id, &v) != 2) continue;
            memset(&ev[nev], 0, sizeof ev[nev]);
            ev[nev].t = t; ev[nev].param = 1; ev[nev].pid = id; ev[nev].pv = v;
            nev++;
            continue;
        }
        if (strcmp(what, "midi")) continue;
        sscanf(line, "%*u %*s %i %u %u", (int *)&a, &b, &c);
        memset(&ev[nev], 0, sizeof ev[nev]);
        ev[nev].t = t; ev[nev].st = (uint8_t)a; ev[nev].d1 = (uint8_t)b; ev[nev].d2 = (uint8_t)c;
        nev++;
    }
    fclose(f);
}

/* ---- the host */
static void h_log(const clap_host_t *h, clap_log_severity s, const char *m) { (void)h; fprintf(stderr, "plugin log %d: %s\n", (int)s, m); }
static const clap_host_log_t H_LOG = { h_log };
static const void *h_ext(const clap_host_t *h, const char *id) { (void)h; return !strcmp(id, CLAP_EXT_LOG) ? &H_LOG : 0; }
static void h_nop(const clap_host_t *h) { (void)h; }
static const clap_host_t HOST = { CLAP_VERSION_INIT, 0, "txp_clap_render", "Textura", "", "1", h_ext, h_nop, h_nop, h_nop };

/* the block's events */
typedef union { clap_event_header_t header; clap_event_midi_t m; clap_event_param_value_t p; } evu_t;
typedef struct { evu_t e[512]; uint32_t n; } evl_t;
static uint32_t el_size(const clap_input_events_t *l) { return ((const evl_t *)l->ctx)->n; }
static const clap_event_header_t *el_get(const clap_input_events_t *l, uint32_t i) { return &((const evl_t *)l->ctx)->e[i].header; }
static uint32_t fz_n;                    /* --fuzz: the parameter events of one flush */
static uint32_t fz_size(const clap_input_events_t *l) { (void)l; return fz_n; }
static const clap_event_header_t *fz_get(const clap_input_events_t *l, uint32_t i) { return &((const clap_event_param_value_t *)l->ctx)[i].header; }
static uint32_t n_out[3];                /* the output events pushed: gesture begins, values, gesture ends */
static bool ol_push(const clap_output_events_t *l, const clap_event_header_t *e)
{
    (void)l;
    if (e->space_id == CLAP_CORE_EVENT_SPACE_ID) {
        if (e->type == CLAP_EVENT_PARAM_GESTURE_BEGIN) n_out[0]++;
        else if (e->type == CLAP_EVENT_PARAM_VALUE) n_out[1]++;
        else if (e->type == CLAP_EVENT_PARAM_GESTURE_END) n_out[2]++;
    }
    return true;
}

/* the state through memory */
typedef struct { char *b; size_t n, at; } mem_t;
static int64_t os_write(const clap_ostream_t *s, const void *p, uint64_t n)
{
    mem_t *m = s->ctx;
    m->b = realloc(m->b, m->n + n);
    memcpy(m->b + m->n, p, n);
    m->n += n;
    return (int64_t)n;
}
static int64_t is_read(const clap_istream_t *s, void *p, uint64_t n)
{
    mem_t *m = s->ctx;
    size_t k = m->n - m->at < n ? m->n - m->at : (size_t)n;
    memcpy(p, m->b + m->at, k);
    m->at += k;
    return (int64_t)k;
}

static double now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static void wav_write(const char *path, const float *lr, uint32_t n, uint32_t rate)
{
    FILE *f = fopen(path, "wb");
    uint32_t bytes = n * 8u, v[] = {16, 0x00020003u, rate, rate * 8u, 0x00200008u}, riff = bytes + 36u;
    if (!f) { perror(path); exit(1); }
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f); fwrite(v, 4, 5, f);
    fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
    fwrite(lr, 8, n, f);
    fclose(f);
}

/* ---- the window (--shot, --gui-test): a headless window core through the plugin's test extension (gui_shot.h) */
static uint32_t crc_tab[256];
static uint32_t crc32_of(uint32_t c, const uint8_t *p, size_t n)
{
    if (!crc_tab[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t x = i; for (int k = 0; k < 8; k++) x = x & 1 ? 0xEDB88320u ^ (x >> 1) : x >> 1; crc_tab[i] = x; }
    c = ~c;
    while (n--) c = crc_tab[(c ^ *p++) & 255u] ^ (c >> 8);
    return ~c;
}
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void png_chunk(FILE *f, const char *type, const uint8_t *d, uint32_t n)
{
    uint8_t h[8];
    uint32_t c;
    be32(h, n); memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (n) fwrite(d, 1, n, f);
    c = crc32_of(0, (const uint8_t *)type, 4);
    c = crc32_of(c, d, n);
    be32(h, c);
    fwrite(h, 1, 4, f);
}
static int png_write(const char *path, const uint32_t *px, int w, int h)   /* RGB, zlib stored blocks (no deflate) */
{
    size_t raw_n = (size_t)h * (size_t)(1 + 3 * w), nblk = (raw_n + 65534u) / 65535u, zn = 2 + raw_n + nblk * 5 + 4, at = 0, o = 0;
    uint8_t *raw = malloc(raw_n), *z = malloc(zn), ihdr[13];
    uint32_t a = 1, b = 0;
    FILE *f;
    if (!raw || !z) return -1;
    for (int y = 0; y < h; y++) {
        raw[at++] = 0;
        for (int x = 0; x < w; x++) {
            uint32_t p = px[(size_t)y * (size_t)w + (size_t)x];
            raw[at++] = (uint8_t)(p >> 16); raw[at++] = (uint8_t)(p >> 8); raw[at++] = (uint8_t)p;
        }
    }
    z[o++] = 0x78; z[o++] = 0x01;
    for (at = 0; at < raw_n;) {
        size_t n = raw_n - at < 65535u ? raw_n - at : 65535u;
        z[o++] = at + n == raw_n ? 1 : 0;
        z[o++] = (uint8_t)n; z[o++] = (uint8_t)(n >> 8); z[o++] = (uint8_t)~n; z[o++] = (uint8_t)(~n >> 8);
        memcpy(z + o, raw + at, n); o += n; at += n;
    }
    for (at = 0; at < raw_n; at++) { a = (a + raw[at]) % 65521u; b = (b + a) % 65521u; }
    be32(z + o, b << 16 | a); o += 4;
    if (!(f = fopen(path, "wb"))) { perror(path); return -1; }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    be32(ihdr, (uint32_t)w); be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    png_chunk(f, "IHDR", ihdr, 13);
    png_chunk(f, "IDAT", z, (uint32_t)o);
    png_chunk(f, "IEND", 0, 0);
    fclose(f);
    free(raw); free(z);
    return 0;
}
static void gui_flush(const clap_plugin_t *p)   /* as a host answers request_flush */
{
    const clap_plugin_params_t *xp = p->get_extension(p, CLAP_EXT_PARAMS);
    static evl_t none;
    clap_input_events_t in = { &none, el_size, el_get };
    clap_output_events_t on = { 0, ol_push };
    none.n = 0;
    xp->flush(p, &in, &on);
}
static void gui_key(const clap_plugin_t *p, const txg_gui_shot_t *xs, int key)
{
    frg_input e;
    memset(&e, 0, sizeof e);
    e.kind = FRG_KEY; e.key = key;
    xs->input(p, &e);
    gui_flush(p);
    xs->tick(p);
}
static void gui_click(const clap_plugin_t *p, const txg_gui_shot_t *xs, float x, float y, int mods)
{
    frg_input e;
    memset(&e, 0, sizeof e);
    e.kind = FRG_DOWN; e.button = FRG_LEFT; e.x = x; e.y = y; e.mods = mods;
    xs->input(p, &e);
    e.kind = FRG_UP;
    xs->input(p, &e);
    gui_flush(p);
    xs->tick(p);
}
static double gui_value(const clap_plugin_t *p, uint32_t id)
{
    const clap_plugin_params_t *xp = p->get_extension(p, CLAP_EXT_PARAMS);
    double v = -1.0;
    xp->get_value(p, id, &v);
    return v;
}
static void gui_wait(void) { struct timespec ts = { 0, 350000000 }; nanosleep(&ts, 0); }   /* (past the window's own
                                          * value's hold: what it shows then is the app's) */
#define LANE_ID(k, i) (((uint32_t)(k) < 4u ? (uint32_t)(k) : 12u + (uint32_t)(k)) << 8 | (uint32_t)(i))
#define ID_PRESET 0x10000u               /* (bridge.h TXP_ID_PRESET) */
/* gui_core.h's controls the tests click (its enum's values) */
enum { W_ROW = 1, W_VOL, W_MUTE, W_SOLO, W_DOT, W_LUP = 9, W_SET = 10, W_VMAP = 13, W_VSPACE, W_PRESET, W_SND, W_COLDOT,
       W_SWATCH, W_SEG = 26, W_FIELD = 27, W_PARAM = 30, W_MANY, W_ACT, W_REC, W_UNDO, W_SAVE, W_FXOPEN, W_FXTAB, W_SLOT,
       W_SAVEGO, W_NAME, W_TEMPO, W_ROWS, W_PLACE, W_MAPR, W_SELDOT, W_STEP, W_CMETER, W_TIP, W_PREVIEW, W_PVSTEP, W_FXD, W_SWAP, W_LRUN, W_DRUN,
       W_SRC, W_GRIP, W_TAG, W_MBAR, W_MCLEAR, W_MDONE, W_MENU, W_CLRALL, W_CLRYES, W_CLRNO, W_MSG, W_NOMOVE, W_MAMT, W_MSM,
       W_DICE, W_RND, W_RNDTICK, W_RNDGO, W_LVL, W_NAMEDICE, W_HELP, W_RNDMENU, W_TOUR, W_TOURLIT, W_TOURBTN, W_LOGO, W_VMS, W_BINMENU,
       W_SDICE, W_MUTEALL, W_EDICE, W_TKEY, W_TSTEP, W_TWELL, W_TAP, W_FOLLOW, W_GROLE, W_GPULSE, W_FPEAK, W_TRUN, W_PLABEL };
enum { W_PREV = 6, W_NEXT = 7, W_LDN = 8, W_CLOSE = 11, W_PICKER = 20, W_LIST = 23, W_KEEP = 24 };
#define ID_KEYS 0x10001u                 /* (bridge.h TXP_ID_KEYS) */
static int gui_hit(const clap_plugin_t *p, const txg_gui_shot_t *xs, int kind, int lane)   /* a click on a control */
{
    float r[4];
    if (!xs->find(p, kind, lane, r)) { fprintf(stderr, "gui: no control %d (%d)\n", kind, lane); return 0; }
    if (kind == W_FXOPEN) gui_click(p, xs, r[0] + r[2] - 24.f, r[1] + r[3] * 0.5f, 0);   /* (a section's head: at its ALL,
                                          * clear of COMP's own ON) */
    else gui_click(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0);
    return 1;
}
static int gui_png(const clap_plugin_t *p, const txg_gui_shot_t *xs, const char *png, const char *tag)   /* the window
                                          * now, as png with "-tag" before its ".png" */
{
    const uint32_t *px;
    int w, h;
    char path[1024];
    const char *dot = strrchr(png, '.');
    size_t n = dot ? (size_t)(dot - png) : strlen(png);
    xs->tick(p);
    if (!xs->grab(p, 0, &px, &w, &h)) return 5;
    if (xs->fits(p, 5) != 1) {           /* (every view pictured: the drawer's and the strip's texts in their room) */
        fprintf(stderr, "gui zones: a text of the drawer or the strip does not fit its room in the view \"%s\"\n", tag);
        return 5;
    }
    snprintf(path, sizeof path, "%.*s-%s.png", (int)n, png, tag);
    return png_write(path, px, w, h) ? 5 : 0;
}
/* SAVE's panel at this window size: inside the window, its 16 slots, the name, its dice and SAVE inside the panel and
 * none over another, every text inside its room (gui_core.c draw_save's own measure) */
static int save_layout(const clap_plugin_t *p, const txg_gui_shot_t *xs)
{
    const uint32_t *px;
    int w, h, slot, fit = 0, n = 0;
    char nm[12], line[128];
    float pn[4], a[19][4];
    double sc, W, H;
    if (!xs->grab(p, 0, &px, &w, &h) || !xs->find(p, W_PICKER, -2, pn) || !xs->save(p, &slot, nm, line, sizeof line, &fit)) {
        fprintf(stderr, "gui save panel: not open\n");
        return 5;
    }
    sc = (double)w / 1200.0 < (double)h / 720.0 ? (double)w / 1200.0 : (double)h / 720.0;
    W = w / sc; H = h / sc;
    for (int k = 0; k < 16; k++) if (xs->find(p, W_SLOT, k, a[n])) n++;
    if (xs->find(p, W_NAME, -1, a[n])) n++;
    if (xs->find(p, W_NAMEDICE, -1, a[n])) n++;
    if (xs->find(p, W_SAVEGO, -1, a[n])) n++;
    if (n != 19) { fprintf(stderr, "gui save panel: %d of its 19 controls\n", n); return 5; }
    if (pn[0] < 0.f || pn[1] < 0.f || pn[0] + pn[2] > W + 0.01 || pn[1] + pn[3] > H + 0.01) {
        fprintf(stderr, "gui save panel: outside the window (%.0f %.0f %.0f %.0f in %.0f x %.0f)\n", pn[0], pn[1], pn[2], pn[3], W, H);
        return 5;
    }
    for (int i = 0; i < n; i++) {
        if (a[i][0] < pn[0] + 8.f || a[i][1] < pn[1] + 8.f || a[i][0] + a[i][2] > pn[0] + pn[2] - 8.f ||
            a[i][1] + a[i][3] > pn[1] + pn[3] - 8.f) { fprintf(stderr, "gui save panel: control %d at its edge\n", i); return 5; }
        for (int j = 0; j < i; j++)
            if (a[i][0] < a[j][0] + a[j][2] && a[j][0] < a[i][0] + a[i][2] && a[i][1] < a[j][1] + a[j][3] && a[j][1] < a[i][1] + a[i][3]) {
                fprintf(stderr, "gui save panel: controls %d and %d overlap\n", j, i);
                return 5;
            }
    }
    printf("gui save panel: %d controls inside it, none over another, texts %s (%.0f x %.0f logical)\n", n,
           fit ? "all inside their room" : "CUT", W, H);
    return fit ? 0 : 5;
}
static void gui_wheel(const clap_plugin_t *p, const txg_gui_shot_t *xs, float x, float y, float d);
/* ---- step 5g's helpers: the movement (the matrix: 16 slots of SOURCE TARGET DEPTH SPREAD, 7 << 8 | slot x 4 + q) */
#define MAT_ID(s, q) (7u << 8 | (uint32_t)(s) * 4u | (uint32_t)(q))
static void gui_rclick(const clap_plugin_t *p, const txg_gui_shot_t *xs, float x, float y)   /* a right-click */
{
    frg_input e;
    memset(&e, 0, sizeof e);
    e.kind = FRG_DOWN; e.button = FRG_RIGHT; e.x = x; e.y = y;
    xs->input(p, &e);
    e.kind = FRG_UP;
    xs->input(p, &e);
    gui_flush(p);
    xs->tick(p);
}
static void gui_ev(const clap_plugin_t *p, const txg_gui_shot_t *xs, int kind, float x, float y)   /* one pointer event */
{
    frg_input e;
    memset(&e, 0, sizeof e);
    e.kind = kind; e.button = FRG_LEFT; e.x = x; e.y = y;
    xs->input(p, &e);
    if (kind == FRG_UP) gui_flush(p);
    xs->tick(p);
}
static int gui_mode(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* the source whose mode is on (its bar), 0 none */
{
    static const int S[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 16, 17, 18, 19 };
    float r[4];
    xs->tick(p);
    for (int i = 0; i < 12; i++) if (xs->find(p, W_MBAR, S[i], r)) return S[i];
    return 0;
}
static float gui_hx(const clap_plugin_t *p, uint32_t id, const float r[4])   /* a cell's fader: its handle's x */
{
    const clap_plugin_params_t *xp = p->get_extension(p, CLAP_EXT_PARAMS);
    double mx = 127.0;
    for (uint32_t i = 0; i < xp->count(p); i++) {
        clap_param_info_t inf;
        xp->get_info(p, i, &inf);
        if (inf.id == id) mx = inf.max_value > 0.0 ? inf.max_value : 1.0;
    }
    return r[0] + 10.f + (r[2] - 20.f) * (float)(gui_value(p, id) / mx);
}
static int gui_mat(const clap_plugin_t *p, int s, int q) { return (int)gui_value(p, MAT_ID(s, q)); }
static int gui_links(const clap_plugin_t *p)   /* the links in the matrix (a source, a target, a depth) */
{
    int n = 0;
    for (int s = 0; s < 16; s++) n += gui_mat(p, s, 0) > 0 && gui_mat(p, s, 1) > 0 && gui_mat(p, s, 2) != 100;
    return n;
}
static int gui_amt(const clap_plugin_t *p, int src)   /* src's one link: its amount (%), -999 none; more than one: -998 */
{
    int a = -999;
    for (int s = 0; s < 16; s++)
        if (gui_mat(p, s, 0) == src && gui_mat(p, s, 1) > 0 && gui_mat(p, s, 2) != 100) a = a == -999 ? gui_mat(p, s, 2) - 100 : -998;
    return a;
}
static void gui_set(const clap_plugin_t *p, const uint32_t *id, const int *v, uint32_t n)   /* the host sets parameters */
{
    const clap_plugin_params_t *xp = p->get_extension(p, CLAP_EXT_PARAMS);
    static clap_event_param_value_t pe[64];
    clap_input_events_t pin = { pe, fz_size, fz_get };
    clap_output_events_t on = { 0, ol_push };
    for (uint32_t i = 0; i < n && i < 64u; i++) {
        memset(&pe[i], 0, sizeof pe[i]);
        pe[i].header.size = sizeof pe[i]; pe[i].header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        pe[i].header.type = CLAP_EVENT_PARAM_VALUE;
        pe[i].param_id = id[i]; pe[i].note_id = -1; pe[i].port_index = -1; pe[i].channel = -1; pe[i].key = -1;
        pe[i].value = v[i];
    }
    fz_n = n < 64u ? n : 64u;
    xp->flush(p, &pin, &on);
}
static void gui_mat_clear(const clap_plugin_t *p)   /* every slot empty (the host's) */
{
    uint32_t id[64];
    int v[64];
    for (int s = 0; s < 16; s++) for (int q = 0; q < 4; q++) { id[s * 4 + q] = MAT_ID(s, q); v[s * 4 + q] = q == 2 ? 100 : 0; }
    gui_set(p, id, v, 64);
}
/* the movement's pictures: LFO 1's mode (two links), a drag in it, the rest with links, the right-click menu (the
 * selected lane's drawer: LEVEL, its first card; the strip's LOW PASS; LFO 2's grip onto lane 2's VOL) */
static int gui_views5g(const clap_plugin_t *p, const txg_gui_shot_t *xs, const char *png)
{
    int rc = 0, k = xs->sel(p);
    float r[4], d[4];
    const uint32_t lev = LANE_ID(k, 3), card = LANE_ID(k, 8), lp = 4u << 8 | 53u;
    if (!xs->find(p, W_PARAM, (int)lev, r)) { fprintf(stderr, "gui: no LEVEL in the drawer\n"); return 5; }
    gui_rclick(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
    if (!gui_hit(p, xs, W_MENU, 0)) return 5;     /* Move with LFO 1: +25 %, LFO 1's mode */
    if (xs->find(p, W_PARAM, (int)card, r))
        for (int i = 0; i < 4; i++) gui_wheel(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, -1.f);
    rc |= gui_png(p, xs, png, "mode");
    if (!xs->find(p, W_PARAM, (int)lp, r)) { fprintf(stderr, "gui: no LOW PASS in the strip\n"); return 5; }
    {   /* (from its handle, a third of the track to the left: a negative amount) */
        float hx = gui_hx(p, lp, r);
        gui_ev(p, xs, FRG_DOWN, hx, r[1] + r[3] * 0.5f);
        gui_ev(p, xs, FRG_MOVE, hx - 10.f, r[1] + r[3] * 0.5f);
        gui_ev(p, xs, FRG_MOVE, hx - (r[2] - 20.f) * 0.33f, r[1] + r[3] * 0.5f);
        rc |= gui_png(p, xs, png, "drag");
        gui_ev(p, xs, FRG_UP, hx - (r[2] - 20.f) * 0.33f, r[1] + r[3] * 0.5f);
    }
    if (!gui_hit(p, xs, W_MDONE, 1)) return 5;
    if (xs->find(p, W_GRIP, 2, d) && xs->find(p, W_VOL, k == 1 ? 0 : 1, r)) {   /* LFO 2's grip onto another lane's VOL */
        gui_ev(p, xs, FRG_DOWN, d[0] + d[2] * 0.5f, d[1] + d[3] * 0.5f);
        gui_ev(p, xs, FRG_MOVE, (d[0] + r[0]) * 0.5f, (d[1] + r[1]) * 0.5f);
        gui_ev(p, xs, FRG_MOVE, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
        gui_ev(p, xs, FRG_UP, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
        gui_key(p, xs, FRK_ESCAPE);
    }
    gui_wait(); gui_flush(p);
    for (int i = 0; i < 160; i++) xs->tick(p);   /* (its message gone) */
    rc |= gui_png(p, xs, png, "links");
    if (!xs->find(p, W_PARAM, (int)lev, r)) return 5;
    gui_rclick(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
    xs->tick(p);
    if (xs->find(p, W_MENU, 2, d)) {             /* (the pointer on LFO 3: its row lit) */
        frg_input e;
        memset(&e, 0, sizeof e);
        e.kind = FRG_MOVE; e.x = d[0] + 40.f; e.y = d[1] + d[3] * 0.5f;
        xs->input(p, &e);
    }
    rc |= gui_png(p, xs, png, "menu");
    gui_key(p, xs, FRK_ESCAPE);
    return rc;
}
static int gui_views(const clap_plugin_t *p, const txg_gui_shot_t *xs, const char *png)   /* the other views' pictures:
                                          * SPACE, the sound browser, the presets browser, SETTINGS, the colour picker */
{
    int rc = 0, sel;
    float r[4];
    if (!gui_hit(p, xs, W_VSPACE, -1)) return 5;
    rc |= gui_png(p, xs, png, "space");
    if (!gui_hit(p, xs, W_VMAP, -1)) return 5;
    for (sel = 0; sel < 16 && !xs->find(p, W_COLDOT, sel, r); sel++) {}
    if (!gui_hit(p, xs, W_SND, sel < 16 ? sel : 0)) return 5;
    rc |= gui_png(p, xs, png, "sounds");
    gui_key(p, xs, FRK_ESCAPE);
    if (!gui_hit(p, xs, W_PRESET, -1)) return 5;
    rc |= gui_png(p, xs, png, "presets");
    gui_key(p, xs, FRK_ESCAPE);
    if (!gui_hit(p, xs, W_SET, -1)) return 5;
    rc |= gui_png(p, xs, png, "settings");
    gui_key(p, xs, FRK_ESCAPE);
    if (sel < 16) {
        if (!gui_hit(p, xs, W_COLDOT, sel)) return 5;
        rc |= gui_png(p, xs, png, "colour");
        gui_key(p, xs, FRK_ESCAPE);
    }
    rc |= gui_views5g(p, xs, png);
    if (!gui_hit(p, xs, W_FXOPEN, 3)) return 5;   /* the strip's DELAY: its drawer, every parameter */
    rc |= gui_png(p, xs, png, "fx");
    if (!gui_hit(p, xs, W_FXOPEN, 0)) return 5;   /* COMP: its meters, its curve */
    rc |= gui_png(p, xs, png, "comp");
    if (!gui_hit(p, xs, W_FXOPEN, 2)) return 5;   /* FILTER: its response in Hz */
    rc |= gui_png(p, xs, png, "filter");
    if (!gui_hit(p, xs, W_FXOPEN, 4)) return 5;   /* REVERB: its tail */
    rc |= gui_png(p, xs, png, "reverb");
    if (!gui_hit(p, xs, W_FXOPEN, 5)) return 5;   /* M/S: its goniometer, its meters */
    rc |= gui_png(p, xs, png, "ms");
    if (!gui_hit(p, xs, W_FXOPEN, 6)) return 5;   /* MOVEMENT: LFO 1 */
    rc |= gui_png(p, xs, png, "lfo");
    if (!gui_hit(p, xs, W_FXTAB, 14)) return 5;   /* ENV, FOLLOW */
    rc |= gui_png(p, xs, png, "env");
    if (!gui_hit(p, xs, W_FXTAB, 15)) return 5;   /* the matrix */
    rc |= gui_png(p, xs, png, "matrix");
    gui_key(p, xs, FRK_ESCAPE);
    if (!gui_hit(p, xs, W_SAVE, -1)) return 5;    /* SAVE's panel */
    rc |= gui_png(p, xs, png, "save");
    rc |= save_layout(p, xs);
    gui_key(p, xs, FRK_ESCAPE);
    if (!gui_hit(p, xs, W_RNDMENU, -1)) return 5; /* RANDOM's list (the dice's arrow) */
    rc |= gui_png(p, xs, png, "random-list");
    gui_key(p, xs, FRK_ESCAPE);
    if (!gui_hit(p, xs, W_REC, -1)) return 5;     /* STOP ALL (what PLAY ALL brings back shown), PLAY ALL */
    gui_wait(); gui_flush(p); xs->tick(p);
    rc |= gui_png(p, xs, png, "stopped");
    if (!gui_hit(p, xs, W_SND, sel < 16 ? sel : 0) || !gui_hit(p, xs, W_LIST, 2)) return 5;   /* the preview on a lane
                                          * stopped: its third sound */
    gui_wait(); gui_flush(p); xs->tick(p);
    rc |= gui_png(p, xs, png, "preview");
    gui_key(p, xs, FRK_ESCAPE);
    gui_wait(); gui_flush(p); xs->tick(p);
    if (!gui_hit(p, xs, W_REC, -1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    rc |= gui_png(p, xs, png, "replay");
    if (!gui_hit(p, xs, W_SELDOT, 2)) return 5;   /* the rows, lane 3 selected (then the lane before again) */
    gui_wait(); gui_flush(p); xs->tick(p);
    rc |= gui_png(p, xs, png, "rows");
    if (!gui_hit(p, xs, W_SELDOT, sel < 16 ? sel : 0)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    if (xs->find(p, W_LRUN, 1, r)) {     /* a lane stopped by its own button (lane 2), then played again */
        if (!gui_hit(p, xs, W_LRUN, 1)) return 5;
        gui_wait(); gui_flush(p); xs->tick(p);
        rc |= gui_png(p, xs, png, "lane-stopped");
        if (!gui_hit(p, xs, W_LRUN, 1)) return 5;
        gui_wait(); gui_flush(p); xs->tick(p);
    }
    if (sel < 16) {                      /* Rain on a roof on that lane: its drawer's cards (then undone) */
        const char *q = "rain on a roof";
        if (!gui_hit(p, xs, W_SND, sel)) return 5;
        for (; *q; q++) gui_key(p, xs, (int)*q);
        gui_key(p, xs, FRK_RETURN);
        gui_wait(); gui_flush(p); xs->tick(p);
        rc |= gui_png(p, xs, png, "rain");
        if (!gui_hit(p, xs, W_UNDO, -1)) return 5;
        gui_wait(); gui_flush(p); xs->tick(p);
    }
    return rc;
}
static void gui_wheel(const clap_plugin_t *p, const txg_gui_shot_t *xs, float x, float y, float d)
{
    frg_input e;
    memset(&e, 0, sizeof e);
    e.kind = FRG_WHEEL; e.x = x; e.y = y; e.wheel = d;
    xs->input(p, &e);
    gui_flush(p);
    xs->tick(p);
}
static void gui_drag(const clap_plugin_t *p, const txg_gui_shot_t *xs, float x, float y, float dx, float dy, int dbl)
{
    frg_input e;
    memset(&e, 0, sizeof e);
    e.kind = dbl ? FRG_DOUBLE : FRG_DOWN; e.button = FRG_LEFT; e.x = x; e.y = y;
    xs->input(p, &e);
    if (!dbl) { e.kind = FRG_MOVE; e.x += dx * 0.5f; e.y += dy * 0.5f; xs->input(p, &e); e.x = x + dx; e.y = y + dy; xs->input(p, &e); }
    e.kind = FRG_UP;
    xs->input(p, &e);
    gui_flush(p);
    xs->tick(p);
}
static int gui_param_wheel(const clap_plugin_t *p, const txg_gui_shot_t *xs, uint32_t id, float d, const char *what)
{   /* a value's cell under the wheel: the value moved */
    float r[4];
    double v0, v1;
    if (!xs->find(p, W_PARAM, (int)id, r)) { fprintf(stderr, "gui: no cell for %s (%#x)\n", what, id); return 1; }
    v0 = gui_value(p, id);
    gui_wheel(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, d);
    v1 = gui_value(p, id);
    printf("gui %s: %g -> %g\n", what, v0, v1);
    if (v1 == v0) { fprintf(stderr, "gui: %s did not move\n", what); return 1; }
    return 0;
}
static int gui_test5(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* step 5: HOW MANY / ACTIVE, the drawer, the
                                          * strip and its expanded view, KEYS, SAVE */
{
    int bad = 0;
    float r[4];
    double v0, v1;
    /* HOW MANY: lane 1's third block (4); HOW ACTIVE: its fifth (5) */
    {   /* (a block that is not the top lit one: that one again is one less) */
        int tm = gui_value(p, LANE_ID(0, 1)) == 3.0 ? 4 : 3, ta = gui_value(p, LANE_ID(0, 2)) == 5.0 ? 6 : 5;
        if (!xs->find(p, W_MANY, 0, r)) { fprintf(stderr, "gui: no HOW MANY on lane 1\n"); return 5; }
        gui_click(p, xs, r[0] + 2.f + (r[2] - 4.f) * (((float)tm - 0.5f) / 6.f), r[1] + r[3] * 0.5f, 0);
        if (!xs->find(p, W_ACT, 0, r)) { fprintf(stderr, "gui: no HOW ACTIVE on lane 1\n"); return 5; }
        gui_click(p, xs, r[0] + 2.f + (r[2] - 4.f) * (((float)ta - 0.5f) / 9.f), r[1] + r[3] * 0.5f, 0);
        v0 = gui_value(p, LANE_ID(0, 1)); v1 = gui_value(p, LANE_ID(0, 2));
        printf("gui HOW MANY %g, HOW ACTIVE %g (blocks %d, %d)\n", v0, v1, tm, ta);
        if (v0 != (double)tm || v1 != (double)ta) { fprintf(stderr, "gui: the HOW MANY / HOW ACTIVE blocks\n"); bad = 1; }
    }
    /* the drawer: lane 1's first card dragged up, then a double-click puts its sound's own value back */
    if (!xs->find(p, W_PARAM, (int)LANE_ID(0, 8), r)) { fprintf(stderr, "gui: no card 1 in the drawer\n"); return 5; }
    v0 = gui_value(p, LANE_ID(0, 8));
    gui_drag(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0.f, v0 > 64.0 ? 50.f : -50.f, 0);
    v1 = gui_value(p, LANE_ID(0, 8));
    gui_drag(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0.f, 0.f, 1);
    printf("gui card 1: %g -> %g -> %g (double-click)\n", v0, v1, gui_value(p, LANE_ID(0, 8)));
    if (v1 == v0 || gui_value(p, LANE_ID(0, 8)) != v0) { fprintf(stderr, "gui: the drawer's card\n"); bad = 1; }
    /* the strip: FILTER's HIGH PASS; expanded: DELAY's SPRAY, LFO 1's RATE, MOD 1's SOURCE, ENV 1's ATTACK */
    bad |= gui_param_wheel(p, xs, 4u << 8 | 52u, 1.f, "HIGH PASS");
    if (!gui_hit(p, xs, W_FXOPEN, 3)) return 5;
    bad |= gui_param_wheel(p, xs, 4u << 8 | 5u, 1.f, "GRAIN SPRAY");
    if (!gui_hit(p, xs, W_FXOPEN, 6)) return 5;
    bad |= gui_param_wheel(p, xs, 5u << 8 | 1u, 1.f, "LFO 1 RATE");
    if (!gui_hit(p, xs, W_FXTAB, 14)) return 5;
    bad |= gui_param_wheel(p, xs, 6u << 8 | 1u, 1.f, "ENV 1 ATTACK");
    if (!gui_hit(p, xs, W_FXTAB, 15)) return 5;
    if (!xs->find(p, W_PARAM, 7 << 8 | 0, r)) { fprintf(stderr, "gui: no MOD 1 SOURCE\n"); return 5; }
    v0 = gui_value(p, 7u << 8);
    gui_click(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0);
    printf("gui MOD 1 SOURCE: %g -> %g (a click)\n", v0, gui_value(p, 7u << 8));
    if (gui_value(p, 7u << 8) == v0) { fprintf(stderr, "gui: MOD 1 SOURCE\n"); bad = 1; }
    bad |= gui_param_wheel(p, xs, 7u << 8 | 64u, 1.f, "MOD CC");
    gui_key(p, xs, FRK_ESCAPE);
    /* SETTINGS: KEYS to FM-1 KEYS */
    if (!gui_hit(p, xs, W_SET, -1)) return 5;
    if (!gui_hit(p, xs, W_SEG, (int)((ID_KEYS & 0xFFFFu) << 8 | 1u))) return 5;
    gui_key(p, xs, FRK_ESCAPE);
    printf("gui KEYS: %g\n", gui_value(p, ID_KEYS));
    if (gui_value(p, ID_KEYS) != 1.0) { fprintf(stderr, "gui: KEYS\n"); bad = 1; }
    return bad;
}
static int gui_steps(const clap_plugin_t *p, const txg_gui_shot_t *xs, int act, int k, int v)   /* HOW MANY / HOW ACTIVE:
                                          * lane k's block v clicked */
{
    float r[4];
    if (!xs->find(p, act ? W_ACT : W_MANY, k, r)) { fprintf(stderr, "gui: no HOW %s on lane %d\n", act ? "ACTIVE" : "MANY", k + 1); return 0; }
    gui_click(p, xs, r[0] + 2.f + (r[2] - 4.f) * (((float)v - 0.5f) / (act ? 9.f : 6.f)), r[1] + r[3] * 0.5f, 0);
    return 1;
}
static int gui_test5b(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* step 5b: STOP ALL / PLAY ALL keep the lanes'
                                          * own HOW MANY / HOW ACTIVE and the selected lane; the selection by the row's
                                          * dot and number */
{
    int bad = 0, run_m, run_a, sel;
    /* lane 2 MANY 4 / ACTIVE 6 (the blocks, set twice: a block that is the top lit one again is one less) */
    if (gui_value(p, LANE_ID(1, 1)) != 4.0 && !gui_steps(p, xs, 0, 1, 4)) return 5;
    if (gui_value(p, LANE_ID(1, 2)) != 6.0 && !gui_steps(p, xs, 1, 1, 6)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    if (gui_value(p, LANE_ID(1, 1)) != 4.0 || gui_value(p, LANE_ID(1, 2)) != 6.0) {
        fprintf(stderr, "gui: lane 2 not MANY 4 / ACTIVE 6 (%g / %g)\n", gui_value(p, LANE_ID(1, 1)), gui_value(p, LANE_ID(1, 2)));
        return 5;
    }
    /* lane 3 selected by its dot, then lane 4 by its number, then lane 3 by its dot again */
    if (!gui_hit(p, xs, W_SELDOT, 2)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    sel = xs->sel(p);
    if (!gui_hit(p, xs, W_SELDOT, 3)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui select: the dot of lane 3 -> lane %d, of lane 4 -> lane %d\n", sel + 1, xs->sel(p) + 1);
    if (sel != 2 || xs->sel(p) != 3) { fprintf(stderr, "gui: the row's dot did not select its lane\n"); bad = 1; }
    if (!gui_hit(p, xs, W_SELDOT, 2)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    /* STOP ALL, PLAY ALL: lane 2 back at MANY 4 / ACTIVE 6, lane 3 still selected */
    if (!gui_hit(p, xs, W_REC, -1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    run_m = (int)gui_value(p, LANE_ID(1, 1)); run_a = (int)gui_value(p, LANE_ID(1, 2));
    printf("gui STOP ALL: lane 2 MANY %d / ACTIVE %d, lane %d selected\n", run_m, run_a, xs->sel(p) + 1);
    if (run_m != 0 || xs->sel(p) != 2) { fprintf(stderr, "gui: STOP ALL\n"); bad = 1; }
    if (!gui_hit(p, xs, W_REC, -1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    run_m = (int)gui_value(p, LANE_ID(1, 1)); run_a = (int)gui_value(p, LANE_ID(1, 2));
    printf("gui PLAY ALL: lane 2 MANY %d / ACTIVE %d, lane %d selected\n", run_m, run_a, xs->sel(p) + 1);
    if (run_m != 4 || run_a != 6 || xs->sel(p) != 2) { fprintf(stderr, "gui: PLAY ALL did not bring lane 2 back as it was\n"); bad = 1; }
    {   /* the same through the project's state: STOP ALL, saved, loaded again (the app forgets what REC remembered),
         * PLAY ALL: lane 2 back as it was */
        const clap_plugin_state_t *st = p->get_extension(p, CLAP_EXT_STATE);
        mem_t m = {0, 0, 0};
        clap_ostream_t os = { &m, os_write };
        clap_istream_t is = { &m, is_read };
        if (!gui_hit(p, xs, W_REC, -1)) return 5;
        gui_wait(); gui_flush(p); xs->tick(p);
        if (!st || !st->save(p, &os)) { fprintf(stderr, "gui: state save failed\n"); return 5; }
        m.at = 0;
        if (!st->load(p, &is)) { fprintf(stderr, "gui: state load failed\n"); free(m.b); return 5; }
        free(m.b);
        for (int i = 0; i < 4; i++) { gui_wait(); gui_flush(p); xs->tick(p); }
        run_m = (int)gui_value(p, LANE_ID(1, 1));
        if (!gui_hit(p, xs, W_REC, -1)) return 5;
        gui_wait(); gui_flush(p); xs->tick(p);
        printf("gui STOP ALL, the state saved and loaded (lane 2 MANY %d), PLAY ALL: lane 2 MANY %g / ACTIVE %g, lane %d selected\n",
               run_m, gui_value(p, LANE_ID(1, 1)), gui_value(p, LANE_ID(1, 2)), xs->sel(p) + 1);
        if (run_m != 0 || gui_value(p, LANE_ID(1, 1)) != 4.0 || gui_value(p, LANE_ID(1, 2)) != 6.0 || xs->sel(p) != 2) {
            fprintf(stderr, "gui: PLAY ALL after the state's load did not bring lane 2 back\n");
            bad = 1;
        }
    }
    return bad;
}
/* ---- step 5c */
static int gui_open_fx(const clap_plugin_t *p, const txg_gui_shot_t *xs, int want)   /* the drawer open: its tab (-1 none) */
{
    float r[4];
    xs->tick(p);
    for (int t = 0; t < 16; t++) if (xs->find(p, W_FXD, t, r)) return want < 0 ? 0 : want == 6 ? t >= 6 : t == want;
    return want < 0;
}
static int gui_test5c_drawer(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* each effect's drawer: opens from the
                                          * strip with all its parameters, switches, closes (CLOSE, Esc); the lanes stay
                                          * usable above it */
{
    static const char *const MOD[6] = { "Compressor", "Drive", "Filter", "Grain delay", "Reverb", "M/S" };
    const clap_plugin_params_t *xp = p->get_extension(p, CLAP_EXT_PARAMS);
    uint32_t np = xp->count(p);
    int bad = 0, s0 = xs->sel(p);
    float r[4], d[4];
    for (int s = 0; s < 7; s++) {
        int miss = 0, n = 0, sel1;
        if (!gui_hit(p, xs, W_FXOPEN, s)) return 5;
        if (!gui_open_fx(p, xs, s)) { fprintf(stderr, "gui: section %d's drawer did not open\n", s); bad = 1; continue; }
        if (s < 6)
            for (uint32_t i = 0; i < np; i++) {   /* (every parameter of the effect in its drawer) */
                clap_param_info_t inf;
                xp->get_info(p, i, &inf);
                if (strcmp(inf.module, MOD[s])) continue;
                n++;
                if (!xs->find(p, W_PARAM, (int)inf.id, r)) { fprintf(stderr, "gui: %s not in %s's drawer\n", inf.name, MOD[s]); miss++; }
            }
        /* the lanes above it: lane 2 selected by its row, its HOW MANY there */
        xs->find(p, W_FXD, s < 6 ? s : 6, d);
        for (int t = 6; s == 6 && t < 16; t++) if (xs->find(p, W_FXD, t, d)) break;
        if (!xs->find(p, W_ROW, 1, r) || r[1] + r[3] > d[1] + 0.5f || !xs->find(p, W_MANY, 1, r)) {
            fprintf(stderr, "gui: lane 2's row not above section %d's drawer\n", s);
            bad = 1;
        }
        if (!gui_hit(p, xs, W_SELDOT, s % 2 ? 1 : 0)) return 5;
        gui_wait(); gui_flush(p); xs->tick(p);
        sel1 = xs->sel(p);
        printf("gui drawer %d: open, %d of %d parameters in it, lane %d selected under it\n", s, n - miss, n, sel1 + 1);
        if (miss || sel1 != (s % 2 ? 1 : 0) || !gui_open_fx(p, xs, s)) { fprintf(stderr, "gui: section %d's drawer\n", s); bad = 1; }
    }
    if (!gui_hit(p, xs, W_FXOPEN, 2) || !gui_open_fx(p, xs, 2)) bad = 1;   /* switched to FILTER, then closed by it */
    if (!gui_hit(p, xs, W_FXOPEN, 2) || !gui_open_fx(p, xs, -1)) { fprintf(stderr, "gui: the drawer's CLOSE\n"); bad = 1; }
    if (!gui_hit(p, xs, W_FXOPEN, 4)) return 5;
    gui_key(p, xs, FRK_ESCAPE);
    if (!gui_open_fx(p, xs, -1)) { fprintf(stderr, "gui: Esc did not close the drawer\n"); bad = 1; }
    printf("gui drawer: switched, closed by its section, closed by Esc\n");
    if (!gui_hit(p, xs, W_SELDOT, s0)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    return bad;
}
/* the place's labels with the sources stacked on one spot, close together and apart, on MAP and on SPACE: none on
 * another (2 px apart) or on a dot, each inside the place, the selected lane's there and its dot drawn over the rest
 * (its red ring whole); PAN and DIST put back */
static int gui_test_labels(const clap_plugin_t *p, const txg_gui_shot_t *xs)
{
    static const char *const SC[3] = {"stacked", "near", "apart"};
    uint32_t id[32];
    int v[32], keep[32], n = 0, bad = 0;
    for (int k = 0; k < 16; k++) { id[n] = LANE_ID(k, 4); keep[n] = (int)gui_value(p, id[n]); n++; id[n] = LANE_ID(k, 9); keep[n] = (int)gui_value(p, id[n]); n++; }
    for (int view = 0; view < 2; view++)
        for (int sc = 0; sc < 3; sc++) {
            float lb[16][4], dt[16][4], pl[4];
            int nl = 0, nd = 0, dk[16], lk[16], sel, w, h;
            const uint32_t *px;
            for (int k = 0; k < 16; k++) {
                v[2 * k] = sc == 0 ? 64 : sc == 1 ? 58 + 3 * k : 10 + 7 * k;
                v[2 * k + 1] = sc == 0 ? 50 : sc == 1 ? 44 + 4 * (k % 3) : 20 + 6 * k;
            }
            gui_set(p, id, v, 32);
            if (!gui_hit(p, xs, view ? W_VSPACE : W_VMAP, -1)) return 5;
            for (int i = 0; i < 3; i++) { gui_wait(); gui_flush(p); xs->tick(p); }
            sel = xs->sel(p);
            if (!xs->find(p, W_PLACE, -1, pl)) { fprintf(stderr, "gui labels: no place\n"); return 5; }
            for (int k = 0; k < 16; k++) {
                if (xs->find(p, W_DOT, k, dt[nd])) dk[nd++] = k;
                if (xs->find(p, W_PLABEL, k, lb[nl])) lk[nl++] = k;
            }
            printf("gui labels: %s %s, %d dots, %d labels\n", view ? "SPACE" : "MAP", SC[sc], nd, nl);
            for (int i = 0; i < nl; i++) {
                if (lb[i][0] < pl[0] || lb[i][0] + lb[i][2] > pl[0] + pl[2] + 0.5f || lb[i][1] < pl[1] || lb[i][1] + lb[i][3] > pl[1] + pl[3] + 0.5f) {
                    fprintf(stderr, "gui labels: %s %s: lane %d's label outside the place\n", view ? "SPACE" : "MAP", SC[sc], lk[i] + 1); bad = 1;
                }
                for (int j = 0; j < nd; j++) {   /* (a dot: 10 px round its centre, 12 the selected's ring) */
                    float e = dk[j] == sel ? 11.f : 9.f, cx = dt[j][0] + dt[j][2] * 0.5f, cy = dt[j][1] + dt[j][3] * 0.5f;
                    if (lb[i][0] < cx + e && lb[i][0] + lb[i][2] > cx - e && lb[i][1] < cy + e && lb[i][1] + lb[i][3] > cy - e) {
                        fprintf(stderr, "gui labels: %s %s: lane %d's label on lane %d's dot\n", view ? "SPACE" : "MAP", SC[sc], lk[i] + 1, dk[j] + 1); bad = 1;
                    }
                }
                for (int j = i + 1; j < nl; j++)
                    if (lb[i][0] < lb[j][0] + lb[j][2] && lb[i][0] + lb[i][2] > lb[j][0] && lb[i][1] < lb[j][1] + lb[j][3] && lb[i][1] + lb[i][3] > lb[j][1]) {
                        fprintf(stderr, "gui labels: %s %s: the labels of lanes %d and %d overlap\n", view ? "SPACE" : "MAP", SC[sc], lk[i] + 1, lk[j] + 1); bad = 1;
                    }
            }
            {   /* the selected lane: its label, its ring over the other dots */
                int has = 0, red = 0;
                for (int i = 0; i < nl; i++) has |= lk[i] == sel;
                if (!has && nd) { fprintf(stderr, "gui labels: %s %s: no label for the selected lane %d\n", view ? "SPACE" : "MAP", SC[sc], sel + 1); bad = 1; }
                if (!view && xs->grab(p, 0, &px, &w, &h))
                    for (int j = 0; j < nd; j++) {
                        double s = (double)w / 1200.0 < (double)h / 720.0 ? (double)w / 1200.0 : (double)h / 720.0;
                        float cx = dt[j][0] + dt[j][2] * 0.5f, cy = dt[j][1] + dt[j][3] * 0.5f;
                        if (dk[j] != sel) continue;
                        for (int a = 0; a < 8; a++) {   /* (along each of 8 rays, 8 .. 10 px out: the 1.4 px ring) */
                            int hit = 0;
                            for (double rr = 7.5; rr <= 10.5 && !hit; rr += 0.25) {
                                int x = (int)lround((cx + cos(a * 0.785398) * rr) * s), y = (int)lround((cy + sin(a * 0.785398) * rr) * s);
                                uint32_t c = x >= 0 && y >= 0 && x < w && y < h ? px[(size_t)y * (size_t)w + (size_t)x] : 0u;
                                hit = (c >> 16 & 255u) > 150u && (c >> 8 & 255u) < 110u && (c & 255u) < 110u;
                            }
                            red += hit;
                        }
                        if (red < 6) { fprintf(stderr, "gui labels: MAP %s: the selected dot's ring shows at %d of 8 points\n", SC[sc], red); bad = 1; }
                    }
            }
        }
    gui_set(p, id, keep, 32);
    (void)gui_hit(p, xs, W_VSPACE, -1);   /* (SPACE, as step 3b left it: the state's check reads it) */
    gui_wait(); gui_flush(p); xs->tick(p);
    return bad;
}
static int gui_test5h_ms(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* M/S's drawer: its scope and meters
                                          * there; MID dragged down along its fader, a double-click its 0 dB; MONO
                                          * on by a click, off again by SIDE's wheel (SIDE moved); WIDTH dragged, SIDE
                                          * and MID read (unmoved), SIDE dragged, WIDTH read; all put back */
{
    const uint32_t MID = 4u << 8 | 96u, SIDE = MID + 1u, WIDTH = MID + 2u, MONO = MID + 3u;
    float r[4];
    double v0, v1, v2;
    int bad = 0;
    if (!gui_hit(p, xs, W_FXOPEN, 5)) return 5;
    if (!gui_open_fx(p, xs, 5)) { fprintf(stderr, "gui: M/S's drawer did not open\n"); return 5; }
    if (!xs->find(p, W_MSM, 0, r) || !xs->find(p, W_MSM, 1, r)) { fprintf(stderr, "gui: no M/S meters / goniometer\n"); bad = 1; }
    if (!xs->find(p, W_PARAM, (int)MID, r)) { fprintf(stderr, "gui: no MID\n"); return 5; }
    v0 = gui_value(p, MID);
    gui_drag(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, -40.f, 0.f, 0);
    v1 = gui_value(p, MID);
    gui_drag(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0.f, 0.f, 1);
    v2 = gui_value(p, MID);
    printf("gui M/S MID %g -> %g, double-click %g\n", v0, v1, v2);
    if (!(v1 < v0) || v2 != 115.0) { fprintf(stderr, "gui: MID's drag / double-click\n"); bad = 1; }
    if (!xs->find(p, W_PARAM, (int)MONO, r)) { fprintf(stderr, "gui: no MONO\n"); return 5; }
    v0 = gui_value(p, MONO);
    gui_click(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0);
    v1 = gui_value(p, MONO);
    if (!xs->find(p, W_PARAM, (int)SIDE, r)) { fprintf(stderr, "gui: no SIDE\n"); return 5; }
    gui_wheel(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, -1.f);
    v2 = gui_value(p, MONO);
    printf("gui M/S MONO %g -> %g, SIDE's wheel: MONO %g, SIDE %g\n", v0, v1, v2, gui_value(p, SIDE));
    if (v0 != 0.0 || v1 != 1.0 || v2 != 0.0 || gui_value(p, SIDE) >= 115.0) { fprintf(stderr, "gui: MONO\n"); bad = 1; }
    gui_drag(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0.f, 0.f, 1);
    if (gui_value(p, SIDE) != 115.0) { fprintf(stderr, "gui: SIDE's double-click\n"); bad = 1; }
    {   /* WIDTH its own: dragged up, SIDE and MID stay; SIDE dragged down, WIDTH stays; double-clicks put both back */
        float rs[4], rw[4];
        double w0, w1, s1, m1, s2, w2;
        if (!xs->find(p, W_PARAM, (int)WIDTH, rw)) { fprintf(stderr, "gui: no WIDTH\n"); return 5; }
        memcpy(rs, r, sizeof rs);
        w0 = gui_value(p, WIDTH);
        gui_drag(p, xs, rw[0] + rw[2] * 0.5f, rw[1] + rw[3] * 0.5f, 40.f, 0.f, 0);
        w1 = gui_value(p, WIDTH); s1 = gui_value(p, SIDE); m1 = gui_value(p, MID);
        gui_drag(p, xs, rs[0] + rs[2] * 0.5f, rs[1] + rs[3] * 0.5f, -40.f, 0.f, 0);
        s2 = gui_value(p, SIDE); w2 = gui_value(p, WIDTH);
        printf("gui M/S WIDTH %g -> %g: SIDE %g, MID %g; SIDE dragged -> %g: WIDTH %g\n", w0, w1, s1, m1, s2, w2);
        if (w0 != 50.0 || !(w1 > w0) || s1 != 115.0 || m1 != 115.0 || !(s2 < 115.0) || w2 != w1) {
            fprintf(stderr, "gui: WIDTH and SIDE not independent\n"); bad = 1;
        }
        gui_drag(p, xs, rw[0] + rw[2] * 0.5f, rw[1] + rw[3] * 0.5f, 0.f, 0.f, 1);
        gui_drag(p, xs, rs[0] + rs[2] * 0.5f, rs[1] + rs[3] * 0.5f, 0.f, 0.f, 1);
        if (gui_value(p, WIDTH) != 50.0 || gui_value(p, SIDE) != 115.0) { fprintf(stderr, "gui: WIDTH / SIDE double-click\n"); bad = 1; }
    }
    gui_key(p, xs, FRK_ESCAPE);
    return bad;
}
static int gui_test5c_preview(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* the sound browser's preview plays on
                                          * a stopped lane; CLOSE puts it back exactly (sound, stopped, HOW MANY, the
                                          * memory of PLAY ALL, a card); KEEP keeps the sound, the lane stopped */
{
    int bad = 0, f0, s0, f1, s1, f2, s2;
    double card0, card1, m0, a0, mp, cardb;
    mem_t pvst = {0, 0, 0};
    float r[4];
    const int k = 1;
    /* lane 2 playing at MANY 4 / ACTIVE 6 (gui_test5b's), a card set, then STOP ALL */
    if (!gui_hit(p, xs, W_SELDOT, k)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    if (!xs->find(p, W_PARAM, (int)LANE_ID(k, 8), r)) { fprintf(stderr, "gui: no card 1 for lane 2\n"); return 5; }
    gui_wheel(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 1.f);
    gui_wheel(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 1.f);
    gui_wait(); gui_flush(p); xs->tick(p);
    card0 = gui_value(p, LANE_ID(k, 8));
    m0 = gui_value(p, LANE_ID(k, 1)); a0 = gui_value(p, LANE_ID(k, 2));
    if (!gui_hit(p, xs, W_REC, -1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    if (!xs->lane(p, k, &f0, &s0) || gui_value(p, LANE_ID(k, 1)) != 0.0) { fprintf(stderr, "gui: lane 2 not stopped\n"); return 5; }
    /* the browser: a click on another sound plays it */
    if (!gui_hit(p, xs, W_SND, k)) return 5;
    if (!xs->find(p, W_KEEP, -1, r)) { fprintf(stderr, "gui: CHANGE did not open the sound browser\n"); return 5; }
    if (!gui_hit(p, xs, W_LIST, s0 == 3 ? 4 : 3)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    (void)xs->lane(p, k, &f1, &s1);
    mp = xs->run(p, k);                  /* (as it plays: the host's HOW MANY and HOW ACTIVE stay the lane's own) */
    printf("gui preview: lane 2 stopped (%d.%d), a click: %d.%d plays at HOW MANY %g (the host reads %g / %g)\n", f0, s0, f1,
           s1, mp, gui_value(p, LANE_ID(k, 1)), gui_value(p, LANE_ID(k, 2)));
    if ((f1 == f0 && s1 == s0) || mp < 1.0) { fprintf(stderr, "gui: the preview did not play on the stopped lane\n"); bad = 1; }
    if (gui_value(p, LANE_ID(k, 1)) != 0.0 || gui_value(p, LANE_ID(k, 2)) != 0.0) {
        fprintf(stderr, "gui: the preview's HOW MANY / HOW ACTIVE reached the host\n");
        bad = 1;
    }
    {   /* the project saved while the preview plays: the lane as it was, not the audition */
        const clap_plugin_state_t *st = p->get_extension(p, CLAP_EXT_STATE);
        clap_ostream_t os = { &pvst, os_write };
        if (!st || !st->save(p, &os)) { fprintf(stderr, "gui: state save during the preview failed\n"); return 5; }
    }
    /* PREVIEW's HOW MANY one down (its < ): heard at once */
    if (!gui_hit(p, xs, W_PVSTEP, 0)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui preview: its HOW MANY one down: lane 2 at %d (the host reads %g)\n", xs->run(p, k), gui_value(p, LANE_ID(k, 1)));
    if (xs->run(p, k) != (int)mp - 1 || gui_value(p, LANE_ID(k, 1)) != 0.0) { fprintf(stderr, "gui: the preview's HOW MANY\n"); bad = 1; }
    /* CLOSE: lane 2 exactly as it was */
    if (!gui_hit(p, xs, W_CLOSE, -1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    (void)xs->lane(p, k, &f2, &s2);
    card1 = gui_value(p, LANE_ID(k, 8));
    printf("gui preview CLOSE: lane 2 %d.%d, HOW MANY %g, card 1 %g (was %d.%d, 0, %g)\n", f2, s2, gui_value(p, LANE_ID(k, 1)), card1,
           f0, s0, card0);
    if (f2 != f0 || s2 != s0 || gui_value(p, LANE_ID(k, 1)) != 0.0 || card1 != card0) { fprintf(stderr, "gui: CLOSE did not put lane 2 back\n"); bad = 1; }
    {   /* the state saved during the preview, loaded: lane 2 as it was before the preview (sound, stopped, card) */
        const clap_plugin_state_t *st = p->get_extension(p, CLAP_EXT_STATE);
        clap_istream_t is = { &pvst, is_read };
        pvst.at = 0;
        if (!st || !st->load(p, &is)) { fprintf(stderr, "gui: state load failed\n"); free(pvst.b); return 5; }
        free(pvst.b);
        for (int i = 0; i < 4; i++) { gui_wait(); gui_flush(p); xs->tick(p); }
        (void)xs->lane(p, k, &f2, &s2);
        printf("gui preview: the state saved during it, loaded: lane 2 %d.%d, HOW MANY %g, plays at %d, card 1 %g\n", f2, s2,
               gui_value(p, LANE_ID(k, 1)), xs->run(p, k), gui_value(p, LANE_ID(k, 8)));
        if (f2 != f0 || s2 != s0 || xs->run(p, k) != 0 || gui_value(p, LANE_ID(k, 8)) != card0) {
            fprintf(stderr, "gui: the state saved during the preview kept the preview\n");
            bad = 1;
        }
    }
    /* KEEP: the sound kept, the lane still stopped */
    if (!gui_hit(p, xs, W_SND, k)) return 5;
    if (!gui_hit(p, xs, W_LIST, s0 == 3 ? 4 : 3)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    if (!gui_hit(p, xs, W_KEEP, -1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    (void)xs->lane(p, k, &f2, &s2);
    cardb = gui_value(p, LANE_ID(k, 1));
    printf("gui preview KEEP: lane 2 %d.%d, HOW MANY %g\n", f2, s2, cardb);
    if (f2 != f1 || s2 != s1 || cardb != 0.0) { fprintf(stderr, "gui: KEEP did not keep the sound on the stopped lane\n"); bad = 1; }
    /* PLAY ALL: lane 2 back at its own HOW MANY / HOW ACTIVE (what STOP ALL remembered survived the preview) */
    if (!gui_hit(p, xs, W_REC, -1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui preview: PLAY ALL, lane 2 MANY %g / ACTIVE %g (was %g / %g)\n", gui_value(p, LANE_ID(k, 1)), gui_value(p, LANE_ID(k, 2)), m0, a0);
    if (gui_value(p, LANE_ID(k, 1)) != m0 || gui_value(p, LANE_ID(k, 2)) != a0) { fprintf(stderr, "gui: PLAY ALL after the preview\n"); bad = 1; }
    return bad;
}
static int gui_test5c_rows(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* a click anywhere on a row selects its
                                          * lane, its name does not open the browser, its one ENGINE icon button does */
{
    int bad = 0, sel;
    float r[4], n[4], sw[4];
    if (!xs->find(p, W_ROW, 3, r) || !xs->find(p, W_SND, 3, n)) { fprintf(stderr, "gui: no row / ENGINE button for lane 4\n"); return 5; }
    gui_click(p, xs, n[0] - 60.f, r[1] + r[3] * 0.3f, 0);   /* (on its name) */
    gui_wait(); gui_flush(p); xs->tick(p);
    sel = xs->sel(p);
    printf("gui row: a click on lane 4's name selects lane %d, the browser %s\n", sel + 1, xs->find(p, W_KEEP, -1, n) ? "OPEN" : "closed");
    if (sel != 3 || xs->find(p, W_KEEP, -1, n)) { fprintf(stderr, "gui: the name opened the browser or did not select\n"); bad = 1; }
    if (!xs->find(p, W_ROW, 2, r) || !xs->find(p, W_SND, 2, n)) return 5;
    if (xs->find(p, W_DICE, 2, sw)) memcpy(n, sw, sizeof n);   /* (past the dice after it) */
    gui_click(p, xs, n[0] + n[2] + 14.f, r[1] + r[3] * 0.5f, 0);   /* (on its event line, past the ENGINE button and the
                                          * dice: no control) */
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui row: a click on lane 3's event line selects lane %d\n", xs->sel(p) + 1);
    if (xs->sel(p) != 2) { fprintf(stderr, "gui: the row's space did not select\n"); bad = 1; }
    if (!gui_hit(p, xs, 3 /* TXG_W_MUTE */, 1)) return 5;   /* (M on lane 2: it selects lane 2 too; M again) */
    gui_wait(); gui_flush(p); xs->tick(p);
    sel = xs->sel(p);
    if (!gui_hit(p, xs, 3, 1)) return 5;
    printf("gui row: M on lane 2 selects lane %d\n", sel + 1);
    if (sel != 1) { fprintf(stderr, "gui: M did not select its lane\n"); bad = 1; }
    if (!gui_hit(p, xs, W_SND, 3)) return 5;   /* ENGINE: the browser */
    printf("gui row: ENGINE on lane 4 opens the browser: %s\n", xs->find(p, W_KEEP, -1, n) ? "yes" : "NO");
    if (!xs->find(p, W_KEEP, -1, n)) { fprintf(stderr, "gui: ENGINE did not open the browser\n"); bad = 1; }
    gui_key(p, xs, FRK_ESCAPE);
    gui_wait(); gui_flush(p); xs->tick(p);
    /* the one icon button: square, as tall as M and S, after the name (lane 2's: selects it, opens its browser) */
    if (!xs->find(p, W_ROW, 1, r) || !xs->find(p, W_SND, 1, n)) { fprintf(stderr, "gui: no ENGINE button for lane 2\n"); return 5; }
    printf("gui row: lane 2's ENGINE button %gx%g (row %g)\n", n[2], n[3], r[3]);
    if (n[2] != n[3] || n[2] > 24.f || n[2] < 20.f || xs->find(p, W_SWAP, 1, sw)) { fprintf(stderr, "gui: the ENGINE button is not one small square\n"); bad = 1; }
    if (!gui_hit(p, xs, W_SND, 1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui row: the ENGINE button on lane 2 selects lane %d and opens the browser: %s\n", xs->sel(p) + 1, xs->find(p, W_KEEP, -1, n) ? "yes" : "NO");
    if (xs->sel(p) != 1 || !xs->find(p, W_KEEP, -1, n)) { fprintf(stderr, "gui: the ENGINE button did not open the browser\n"); bad = 1; }
    gui_key(p, xs, FRK_ESCAPE);
    return bad;
}
static int gui_muteall_lit(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* the M header filled (MUTE ALL on):
                                          * its box's left edge inside, clear of the "M", bright; -1 none */
{
    const uint32_t *px;
    int w, h, x, y;
    float r[4];
    double sc;
    xs->tick(p);
    if (!xs->find(p, W_MUTEALL, -1, r) || !xs->grab(p, 0, &px, &w, &h)) return -1;
    sc = (double)w / 1200.0 < (double)h / 720.0 ? (double)w / 1200.0 : (double)h / 720.0;
    x = (int)((r[0] + 3.f) * sc); y = (int)((r[1] + r[3] * 0.5f) * sc);
    if (x < 0 || y < 0 || x >= w || y >= h) return -1;
    return ((px[y * w + x] >> 8) & 0xFFu) > 160u;   /* (the green channel: white ink, not the dark panel) */
}
static int gui_test_muteall(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* the rows' M header: MUTE ALL on
                                          * (filled), each lane's own M as it was; again: off */
{
    int bad = 0, a, b, c;
    uint32_t m0, s0, m1, s1;
    if (!xs->masks(p, &m0, &s0)) return 5;
    a = gui_muteall_lit(p, xs);
    if (!gui_hit(p, xs, W_MUTEALL, -1)) return 5;
    gui_wait(); gui_flush(p);
    b = gui_muteall_lit(p, xs);
    xs->masks(p, &m1, &s1);
    if (!gui_hit(p, xs, W_MUTEALL, -1)) return 5;
    gui_wait(); gui_flush(p);
    c = gui_muteall_lit(p, xs);
    printf("gui MUTE ALL: the M header %s, clicked %s, again %s (the lanes' M %#x -> %#x)\n", a == 1 ? "lit" : "dark",
           b == 1 ? "lit" : "dark", c == 1 ? "lit" : "dark", m0, m1);
    if (a != 0 || b != 1 || c != 0 || m1 != m0 || s1 != s0) { fprintf(stderr, "gui: MUTE ALL\n"); bad = 1; }
    return bad;
}
static int gui_test5f(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* step 5f: a lane's own STOP / PLAY (row and
                                          * drawer), sharing STOP ALL / PLAY ALL's memory */
{
    int bad = 0, k, nl = (int)gui_value(p, 4u << 8 | 81u) + 1, empty = -1;
    double m0[4], a0[4], m1[4];
    float r[4];
    /* lane 2 MANY 4 / ACTIVE 6, lane 1 playing */
    if (gui_value(p, LANE_ID(1, 1)) != 4.0 && !gui_steps(p, xs, 0, 1, 4)) return 5;
    if (gui_value(p, LANE_ID(1, 2)) != 6.0 && !gui_steps(p, xs, 1, 1, 6)) return 5;
    if (gui_value(p, LANE_ID(0, 1)) == 0.0 && !gui_steps(p, xs, 0, 0, 2)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    if (gui_value(p, LANE_ID(1, 1)) != 4.0 || gui_value(p, LANE_ID(1, 2)) != 6.0 || gui_value(p, LANE_ID(0, 1)) == 0.0) {
        fprintf(stderr, "gui 5f: the lanes were not set up\n");
        return 5;
    }
    for (k = 0; k < 4; k++) { m0[k] = gui_value(p, LANE_ID(k, 1)); a0[k] = gui_value(p, LANE_ID(k, 2)); }
    /* the row's button stops lane 2 (only lane 2), again: back as it was */
    if (!gui_hit(p, xs, W_LRUN, 1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui lane STOP: lane 2 MANY %g (lane 1 %g, lane 3 %g)\n", gui_value(p, LANE_ID(1, 1)), gui_value(p, LANE_ID(0, 1)), gui_value(p, LANE_ID(2, 1)));
    if (gui_value(p, LANE_ID(1, 1)) != 0.0 || gui_value(p, LANE_ID(0, 1)) != m0[0] || gui_value(p, LANE_ID(2, 1)) != m0[2]) {
        fprintf(stderr, "gui: the lane's STOP\n");
        bad = 1;
    }
    if (!gui_hit(p, xs, W_LRUN, 1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui lane PLAY: lane 2 MANY %g / ACTIVE %g\n", gui_value(p, LANE_ID(1, 1)), gui_value(p, LANE_ID(1, 2)));
    if (gui_value(p, LANE_ID(1, 1)) != m0[1] || gui_value(p, LANE_ID(1, 2)) != a0[1]) { fprintf(stderr, "gui: the lane's PLAY did not bring it back\n"); bad = 1; }
    /* lane 2 stopped by its button, then STOP ALL, PLAY ALL: lane 2 back at its own values */
    if (!gui_hit(p, xs, W_LRUN, 1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    if (!gui_hit(p, xs, W_REC, -1)) return 5;   /* STOP ALL */
    gui_wait(); gui_flush(p); xs->tick(p);
    if (!gui_hit(p, xs, W_REC, -1)) return 5;   /* PLAY ALL */
    gui_wait(); gui_flush(p); xs->tick(p);
    for (k = 0; k < 4; k++) m1[k] = gui_value(p, LANE_ID(k, 1));
    printf("gui lane STOP, STOP ALL, PLAY ALL: lane 2 MANY %g / ACTIVE %g (was %g / %g)\n", m1[1], gui_value(p, LANE_ID(1, 2)), m0[1], a0[1]);
    if (m1[1] != m0[1] || gui_value(p, LANE_ID(1, 2)) != a0[1] || m1[0] != m0[0]) { fprintf(stderr, "gui: PLAY ALL after a lane's STOP\n"); bad = 1; }
    /* STOP ALL, then lane 2's own PLAY: only lane 2 plays; STOP ALL / PLAY ALL again bring every lane back */
    if (!gui_hit(p, xs, W_REC, -1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    if (!gui_hit(p, xs, W_LRUN, 1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui STOP ALL, lane 2 PLAY: lane 1 MANY %g, lane 2 MANY %g / ACTIVE %g, lane 3 MANY %g\n", gui_value(p, LANE_ID(0, 1)),
           gui_value(p, LANE_ID(1, 1)), gui_value(p, LANE_ID(1, 2)), gui_value(p, LANE_ID(2, 1)));
    if (gui_value(p, LANE_ID(1, 1)) != m0[1] || gui_value(p, LANE_ID(1, 2)) != a0[1] || gui_value(p, LANE_ID(0, 1)) != 0.0 ||
        gui_value(p, LANE_ID(2, 1)) != 0.0) { fprintf(stderr, "gui: lane 2's PLAY after STOP ALL\n"); bad = 1; }
    if (!gui_hit(p, xs, W_REC, -1)) return 5;   /* STOP ALL (lane 2 plays) */
    gui_wait(); gui_flush(p); xs->tick(p);
    if (!gui_hit(p, xs, W_REC, -1)) return 5;   /* PLAY ALL: every lane as it was */
    gui_wait(); gui_flush(p); xs->tick(p);
    for (k = 0; k < 4; k++)
        if (gui_value(p, LANE_ID(k, 1)) != m0[k] || gui_value(p, LANE_ID(k, 2)) != a0[k]) {
            fprintf(stderr, "gui: PLAY ALL left lane %d at MANY %g / ACTIVE %g (was %g / %g)\n", k + 1, gui_value(p, LANE_ID(k, 1)),
                    gui_value(p, LANE_ID(k, 2)), m0[k], a0[k]);
            bad = 1;
        }
    /* the drawer's own button (the selected lane): stop, play */
    if (!gui_hit(p, xs, W_SELDOT, 1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    if (!gui_hit(p, xs, W_DRUN, 1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui drawer STOP LANE: lane 2 MANY %g\n", gui_value(p, LANE_ID(1, 1)));
    if (gui_value(p, LANE_ID(1, 1)) != 0.0) { fprintf(stderr, "gui: the drawer's STOP LANE\n"); bad = 1; }
    if (!gui_hit(p, xs, W_DRUN, 1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    if (gui_value(p, LANE_ID(1, 1)) != m0[1] || gui_value(p, LANE_ID(1, 2)) != a0[1]) { fprintf(stderr, "gui: the drawer's PLAY LANE\n"); bad = 1; }
    /* a lane with no memory (stopped by its button, the project saved and loaded: the app forgets what was remembered):
     * its PLAY does what PLAY ALL does for it, MANY 1 / ACTIVE rarest (lane 2) */
    if (!gui_hit(p, xs, W_LRUN, 1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    {
        const clap_plugin_state_t *st = p->get_extension(p, CLAP_EXT_STATE);
        mem_t m = {0, 0, 0};
        clap_ostream_t os = { &m, os_write };
        clap_istream_t is = { &m, is_read };
        if (!st || !st->save(p, &os)) { fprintf(stderr, "gui: state save failed\n"); return 5; }
        m.at = 0;
        if (!st->load(p, &is)) { fprintf(stderr, "gui: state load failed\n"); free(m.b); return 5; }
        free(m.b);
        for (int i = 0; i < 4; i++) { gui_wait(); gui_flush(p); xs->tick(p); }
    }
    if (gui_value(p, LANE_ID(1, 1)) != 0.0) { fprintf(stderr, "gui: lane 2 not stopped after the state's load\n"); bad = 1; }
    if (!gui_hit(p, xs, W_LRUN, 1)) return 5;
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui lane PLAY with no memory: lane 2 MANY %g / ACTIVE %g\n", gui_value(p, LANE_ID(1, 1)), gui_value(p, LANE_ID(1, 2)));
    if (gui_value(p, LANE_ID(1, 1)) != 1.0 || gui_value(p, LANE_ID(1, 2)) != 1.0) { fprintf(stderr, "gui: PLAY with no memory\n"); bad = 1; }
    /* an empty lane: its button is there, dim, and does nothing (not even the selection) */
    for (k = 0; k < nl && k < 16; k++) { int f, s; if (!xs->lane(p, k, &f, &s)) { empty = k; break; } }
    if (empty >= 0) {
        int sel = xs->sel(p);
        double v0 = gui_value(p, LANE_ID(empty, 1));
        if (!xs->find(p, W_LRUN, empty, r)) { fprintf(stderr, "gui: no STOP / PLAY on the empty lane %d\n", empty + 1); return 5; }
        gui_click(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0);
        gui_wait(); gui_flush(p); xs->tick(p);
        printf("gui empty lane %d: STOP / PLAY does nothing: MANY %g -> %g, lane %d selected (was %d)\n", empty + 1, v0, gui_value(p, LANE_ID(empty, 1)), xs->sel(p) + 1, sel + 1);
        if (gui_value(p, LANE_ID(empty, 1)) != v0 || xs->sel(p) != sel) { fprintf(stderr, "gui: the empty lane's button did something\n"); bad = 1; }
    } else printf("gui empty lane: none in this window\n");
    return bad;
}
/* ---- step 5g: the movement. A source's mode (a tile), its amount set by a drag (the value kept), the wheel, a
 * double-click; CLEAR <SOURCE>, DONE, Esc; the right-click menu; a control's tag; a grip dropped on a control; CLEAR ALL
 * and UNDO; a control no source moves (dim, refused); the matrix full (said, nothing changed); the links in the state */
static int gui_test5g(const clap_plugin_t *p, const txg_gui_shot_t *xs)
{
    int bad = 0, k = xs->sel(p), a, n;
    float r[4], g[4];
    double v0;
    const uint32_t lev = LANE_ID(k, 3), pan = LANE_ID(k, 4), con = 4u << 8 | 26u;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "gui 5g: " __VA_ARGS__); fprintf(stderr, "\n"); bad = 1; } } while (0)
    gui_mat_clear(p);
    gui_wait(); gui_flush(p); xs->tick(p);
    CHECK(gui_links(p) == 0, "the matrix not empty at the start");
    /* A1: a tile (the strip's LFO 1) enters LFO 1's mode */
    if (!gui_hit(p, xs, W_SRC, 1)) return 5;
    printf("gui 5g: LFO 1's tile: mode %d\n", gui_mode(p, xs));
    CHECK(gui_mode(p, xs) == 1, "the tile did not enter LFO 1's mode");
    /* A3: a drag on the drawer's LEVEL sets LFO 1's amount, LEVEL itself unchanged */
    if (!xs->find(p, W_PARAM, (int)lev, r)) { fprintf(stderr, "gui 5g: no LEVEL in the drawer\n"); return 5; }
    v0 = gui_value(p, lev);
    gui_drag(p, xs, gui_hx(p, lev, r), r[1] + r[3] * 0.5f, (r[2] - 20.f) * 0.3f, 0.f, 0);   /* (from its handle) */
    gui_wait(); gui_flush(p); xs->tick(p);
    a = gui_amt(p, 1);
    printf("gui 5g: drag in the mode: LFO 1 moves LEVEL by %+d %%, LEVEL %g (was %g)\n", a, gui_value(p, lev), v0);
    CHECK(a >= 20 && a <= 40 && gui_value(p, lev) == v0, "the drag did not set the amount alone");
    gui_wheel(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 1.f);   /* the wheel: 4 % more */
    printf("gui 5g: the wheel: %+d %% -> %+d %%\n", a, gui_amt(p, 1));
    CHECK(gui_amt(p, 1) == a + 4, "the wheel's step");
    /* A4: a double-click removes it */
    gui_drag(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0.f, 0.f, 1);
    printf("gui 5g: double-click: links %d\n", gui_links(p));
    CHECK(gui_links(p) == 0, "the double-click did not remove the link");
    /* A2: a control no source moves (COMP's ON, a switch) is dimmed and refuses: the value kept, a message */
    v0 = gui_value(p, con);
    if (!xs->find(p, W_NOMOVE, (int)con, g)) { fprintf(stderr, "gui 5g: COMP ON not dimmed in the mode\n"); bad = 1; }
    else {
        gui_click(p, xs, g[0] + g[2] * 0.5f, g[1] + g[3] * 0.5f, 0);
        printf("gui 5g: COMP ON in the mode: %g -> %g, a message %s\n", v0, gui_value(p, con), xs->find(p, W_MSG, 1, g) ? "yes" : "NO");
        CHECK(gui_value(p, con) == v0 && xs->find(p, W_MSG, 1, g) && gui_links(p) == 0, "a control no source moves was not refused");
    }
    CHECK(!xs->find(p, W_NOMOVE, (int)lev, g), "LEVEL dimmed in the mode");
    /* A5: CLEAR LFO 1 (two links), DONE; Esc; the tile again */
    if (!xs->find(p, W_PARAM, (int)pan, g)) { fprintf(stderr, "gui 5g: no PAN in the drawer\n"); return 5; }
    gui_wheel(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 1.f);
    gui_wheel(p, xs, g[0] + g[2] * 0.5f, g[1] + g[3] * 0.5f, -1.f);
    n = gui_links(p);
    if (!gui_hit(p, xs, W_MCLEAR, 1)) return 5;
    printf("gui 5g: CLEAR LFO 1: links %d -> %d\n", n, gui_links(p));
    CHECK(n == 2 && gui_links(p) == 0, "CLEAR LFO 1");
    if (!gui_hit(p, xs, W_MDONE, 1)) return 5;
    CHECK(gui_mode(p, xs) == 0, "DONE did not leave the mode");
    if (!gui_hit(p, xs, W_SRC, 2)) return 5;
    a = gui_mode(p, xs);
    gui_key(p, xs, FRK_ESCAPE);
    printf("gui 5g: LFO 2's tile: mode %d, Esc: %d\n", a, gui_mode(p, xs));
    CHECK(a == 2 && gui_mode(p, xs) == 0, "Esc did not leave the mode");
    if (!gui_hit(p, xs, W_SRC, 1) || !gui_hit(p, xs, W_SRC, 1)) return 5;
    CHECK(gui_mode(p, xs) == 0, "the tile again did not leave the mode");
    /* MAP: a click arms it (LFO 1's mode), a plain click on LEVEL links it at +25 % (LEVEL itself kept, still armed),
     * MAP again disarms */
    if (!gui_hit(p, xs, W_GRIP, 1)) return 5;
    a = gui_mode(p, xs);
    if (!xs->find(p, W_PARAM, (int)lev, r)) { fprintf(stderr, "gui 5g: no LEVEL in the drawer\n"); return 5; }
    v0 = gui_value(p, lev);
    gui_click(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0);
    gui_wait(); gui_flush(p); xs->tick(p);
    printf("gui 5g: MAP: mode %d; a click on LEVEL: LFO 1 moves it by %+d %%, LEVEL %g (was %g), mode %d\n", a, gui_amt(p, 1),
           gui_value(p, lev), v0, gui_mode(p, xs));
    CHECK(a == 1 && gui_amt(p, 1) == 25 && gui_value(p, lev) == v0 && gui_mode(p, xs) == 1, "MAP's click on a control");
    if (!gui_hit(p, xs, W_GRIP, 1)) return 5;
    CHECK(gui_mode(p, xs) == 0, "MAP again did not disarm");
    gui_mat_clear(p);
    gui_wait(); gui_flush(p); xs->tick(p);
    /* B10: the right-click menu: Move with LFO 1 (+25 %, its mode), then Remove LFO link */
    if (!xs->find(p, W_PARAM, (int)lev, r)) return 5;
    gui_rclick(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
    if (!gui_hit(p, xs, W_MENU, 0)) return 5;
    printf("gui 5g: menu Move with LFO 1: %+d %%, mode %d\n", gui_amt(p, 1), gui_mode(p, xs));
    CHECK(gui_amt(p, 1) == 25 && gui_mode(p, xs) == 1, "the menu's Move with");
    if (!gui_hit(p, xs, W_MDONE, 1)) return 5;
    /* B7: its tag enters LFO 1's mode */
    if (!gui_hit(p, xs, W_TAG, (int)lev)) return 5;
    printf("gui 5g: LEVEL's tag: mode %d\n", gui_mode(p, xs));
    CHECK(gui_mode(p, xs) == 1, "the tag did not enter the mode");
    gui_key(p, xs, FRK_ESCAPE);
    if (!xs->find(p, W_PARAM, (int)lev, r)) return 5;
    gui_rclick(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
    if (!gui_hit(p, xs, W_MENU, 12)) return 5;
    printf("gui 5g: menu Remove LFO link: links %d\n", gui_links(p));
    CHECK(gui_links(p) == 0, "the menu's Remove LFO link");
    /* B9: LFO 2's grip dropped on LEVEL: +25 %, LFO 2's mode */
    if (!xs->find(p, W_GRIP, 2, g) || !xs->find(p, W_PARAM, (int)lev, r)) { fprintf(stderr, "gui 5g: no grip for LFO 2\n"); return 5; }
    gui_ev(p, xs, FRG_DOWN, g[0] + g[2] * 0.5f, g[1] + g[3] * 0.5f);
    gui_ev(p, xs, FRG_MOVE, (g[0] + r[0]) * 0.5f, (g[1] + r[1]) * 0.5f);
    gui_ev(p, xs, FRG_MOVE, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
    gui_ev(p, xs, FRG_UP, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
    printf("gui 5g: LFO 2's grip on LEVEL: %+d %%, mode %d, LEVEL %g\n", gui_amt(p, 2), gui_mode(p, xs), gui_value(p, lev));
    CHECK(gui_amt(p, 2) == 25 && gui_mode(p, xs) == 2, "the grip's drop");
    gui_key(p, xs, FRK_ESCAPE);
    /* B11: CLEAR ALL LFO LINKS (asked), then UNDO */
    n = gui_links(p);
    if (!gui_hit(p, xs, W_FXOPEN, 6) || !gui_hit(p, xs, W_CLRALL, -1) || !gui_hit(p, xs, W_CLRYES, -1)) return 5;
    a = gui_links(p);
    if (!gui_hit(p, xs, W_UNDO, -1)) return 5;
    printf("gui 5g: CLEAR ALL: links %d -> %d, UNDO: %d (LFO 2 %+d %%)\n", n, a, gui_links(p), gui_amt(p, 2));
    CHECK(n == 1 && a == 0 && gui_links(p) == 1 && gui_amt(p, 2) == 25, "CLEAR ALL / UNDO");
    gui_key(p, xs, FRK_ESCAPE);
    /* the matrix full (the host's 16 slots): the menu says so, nothing changes */
    {
        uint32_t id[64];
        int v[64];
        for (int s = 0; s < 16; s++) {
            id[s * 4] = MAT_ID(s, 0); v[s * 4] = 15;       /* CONSTANT ... */
            id[s * 4 + 1] = MAT_ID(s, 1); v[s * 4 + 1] = 137;   /* ... on GROOVE */
            id[s * 4 + 2] = MAT_ID(s, 2); v[s * 4 + 2] = 101 + s;
            id[s * 4 + 3] = MAT_ID(s, 3); v[s * 4 + 3] = 0;
        }
        gui_set(p, id, v, 64);
        gui_wait(); gui_flush(p); xs->tick(p);
        if (!xs->find(p, W_PARAM, (int)lev, r)) return 5;
        gui_rclick(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
        if (!gui_hit(p, xs, W_MENU, 0)) return 5;
        a = 1;
        for (int s = 0; s < 16; s++) a &= gui_mat(p, s, 0) == 15 && gui_mat(p, s, 1) == 137 && gui_mat(p, s, 2) == 101 + s;
        printf("gui 5g: the matrix full: Move with LFO 1: unchanged %s, a message %s\n", a ? "yes" : "NO", xs->find(p, W_MSG, 1, g) ? "yes" : "NO");
        CHECK(a && xs->find(p, W_MSG, 1, g), "the full matrix");
        gui_key(p, xs, FRK_ESCAPE);
        gui_mat_clear(p);
        gui_wait(); gui_flush(p); xs->tick(p);
    }
    /* C14: the links in the project's state: saved, cleared, loaded: back */
    {
        const clap_plugin_state_t *st = p->get_extension(p, CLAP_EXT_STATE);
        mem_t m = {0, 0, 0};
        clap_ostream_t os = { &m, os_write };
        clap_istream_t is = { &m, is_read };
        if (!xs->find(p, W_PARAM, (int)lev, r)) return 5;
        gui_rclick(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
        if (!gui_hit(p, xs, W_MENU, 8)) return 5;   /* ENV 1 */
        gui_key(p, xs, FRK_ESCAPE);
        gui_wait(); gui_flush(p); xs->tick(p);
        if (!st || !st->save(p, &os)) { fprintf(stderr, "gui 5g: state save failed\n"); return 5; }
        gui_mat_clear(p);
        gui_wait(); gui_flush(p); xs->tick(p);
        n = gui_links(p);
        m.at = 0;
        if (!st->load(p, &is)) { fprintf(stderr, "gui 5g: state load failed\n"); free(m.b); return 5; }
        free(m.b);
        for (int i = 0; i < 4; i++) { gui_wait(); gui_flush(p); xs->tick(p); }
        printf("gui 5g: ENV 1 on LEVEL saved, cleared (links %d), loaded: ENV 1 %+d %%\n", n, gui_amt(p, 16));
        CHECK(n == 0 && gui_amt(p, 16) == 25, "the links through the state");
    }
    gui_mat_clear(p);
    gui_wait(); gui_flush(p); xs->tick(p);
#undef CHECK
    return bad;
}
/* the dice (firmware/src/dice.c): a row's gives its lane a new engine, the top bar's opens RANDOM's list, ROLL rolls
 * the ticked groups; what a roll keeps stays, UNDO takes a roll back exactly */
#define DICE_NID 512
static uint32_t dice_ids[DICE_NID];
static int dice_nid;
static const char *png_shot;             /* (the dice's test: its picture beside the others) */
#define DICE_NFX (32 + 8 + 4)            /* (the first ids: the effects') */
static void dice_idlist(void)            /* the effects' and the movement's ids the test reads */
{
    int n = 0;
    for (uint32_t i = 0; i < 32u; i++) dice_ids[n++] = 4u << 8 | i;            /* GRAIN, REVERB, COMP */
    for (uint32_t i = 48u; i < 56u; i++) dice_ids[n++] = 4u << 8 | i;          /* DRIVE, FILTER */
    for (uint32_t i = 96u; i < 100u; i++) dice_ids[n++] = 4u << 8 | i;         /* M/S */
    for (uint32_t i = 0; i < 128u; i++) if ((i & 15u) < 10u) dice_ids[n++] = 5u << 8 | i;   /* the LFOs */
    for (uint32_t i = 0; i < 64u; i++) if ((i & 15u) < 8u) dice_ids[n++] = 6u << 8 | i;     /* ENVs, FOLLOWs */
    for (uint32_t i = 0; i < 64u; i++) dice_ids[n++] = 7u << 8 | i;            /* the matrix */
    dice_nid = n;
}
static void dice_read(const clap_plugin_t *p, double *v) { for (int i = 0; i < dice_nid; i++) v[i] = gui_value(p, dice_ids[i]); }
static double dice_eng(const clap_plugin_t *p, const txg_gui_shot_t *xs, int k);
static void dice_kept(const clap_plugin_t *p, const txg_gui_shot_t *xs, int nl, double *v)   /* LANES, each lane's engine
                                          * (its family and sound), MANY, ACTIVE, LEVEL, PAN, CH */
{
    v[0] = gui_value(p, 4u << 8 | 81u);
    for (int k = 0; k < nl; k++) {
        for (int i = 0; i < 5; i++) v[1 + k * 6 + i] = gui_value(p, LANE_ID(k, i));
        v[1 + k * 6] = dice_eng(p, xs, k);
        v[1 + k * 6 + 5] = gui_value(p, k < 4 ? 4u << 8 | (62u + (uint32_t)k) : 4u << 8 | (68u + (uint32_t)k - 4u));
    }
}
static int dice_kept_same(const double *a, const double *b, int nl, int snd_too, int lane)
{   /* the kept ones unchanged (SOUND too when snd_too; lane >= 0: that lane's SOUND may change). A general roll of the
     * engines (!snd_too, lane < 0) gives an empty lane in use a sound, playing: its own values are rolled, not kept */
    if (a[0] != b[0]) { fprintf(stderr, "gui dice: LANES moved\n"); return 0; }
    for (int k = 0; k < nl; k++) {
        if (!snd_too && lane < 0 && a[1 + k * 6] < 0.0) {
            if (b[1 + k * 6] < 0.0 || b[1 + k * 6 + 1] <= 0.0) {
                fprintf(stderr, "gui dice: empty lane %d got no sound playing (engine %g, %g)\n", k + 1, b[1 + k * 6], b[1 + k * 6 + 1]);
                return 0;
            }
            continue;
        }
        for (int i = 0; i < 6; i++) {
            if (i == 0 && (!snd_too || k == lane)) continue;
            if (a[1 + k * 6 + i] != b[1 + k * 6 + i]) {
                fprintf(stderr, "gui dice: lane %d's %d moved %g -> %g\n", k + 1, i, a[1 + k * 6 + i], b[1 + k * 6 + i]);
                return 0;
            }
        }
    }
    return 1;
}
static void dice_settle(const clap_plugin_t *p, const txg_gui_shot_t *xs)
{
    for (int i = 0; i < 3; i++) { gui_wait(); gui_flush(p); xs->tick(p); }
}
static double dice_eng(const clap_plugin_t *p, const txg_gui_shot_t *xs, int k)   /* lane k's engine: family, sound */
{
    int f = -1, n = -1;
    if (!xs->lane(p, k, &f, &n)) return -1.0;
    return (double)(f * 256 + n);
}
static int gui_test_dice(const clap_plugin_t *p, const txg_gui_shot_t *xs)
{
    static double k0[1 + 16 * 6], k1[1 + 16 * 6], v0[DICE_NID], v1[DICE_NID];
    float r[4];
    int bad = 0, nl = (int)gui_value(p, 4u << 8 | 81u) + 1, nfx = 0, nmov = 0, neng = 0, lane = 1, diff = 0;
    dice_idlist();
    if (nl > 16) nl = 16;
    gui_key(p, xs, FRK_ESCAPE);
    dice_settle(p, xs);
    for (lane = 1; lane < nl && !xs->find(p, W_DICE, lane, r); lane++) {}
    if (lane >= nl) { fprintf(stderr, "gui dice: no lane with a sound for its dice\n"); return 5; }
    /* a row's dice: that lane's engine, nothing kept moved */
    dice_kept(p, xs, nl, k0);
    if (!gui_hit(p, xs, W_DICE, lane)) return 5;
    dice_settle(p, xs);
    dice_kept(p, xs, nl, k1);
    printf("gui dice: lane %d engine (family x 256 + sound) %g -> %g\n", lane + 1, k0[1 + lane * 6], k1[1 + lane * 6]);
    if (k0[1 + lane * 6] == k1[1 + lane * 6]) { fprintf(stderr, "gui dice: the row's dice did not change lane %d's engine\n", lane + 1); bad = 1; }
    if (!dice_kept_same(k0, k1, nl, 1, lane)) { fprintf(stderr, "gui dice: the row's dice moved a kept value\n"); bad = 1; }
    if (png_shot && xs->find(p, W_DICE, lane, r)) {   /* (its hint, hovered) */
        gui_ev(p, xs, FRG_MOVE, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
        (void)gui_png(p, xs, png_shot, "dice-lane");
        gui_ev(p, xs, FRG_MOVE, 4.f, 300.f);
    }
    if (!gui_hit(p, xs, W_UNDO, -1)) return 5;
    dice_settle(p, xs);
    dice_kept(p, xs, nl, k1);
    if (k1[1 + lane * 6] != k0[1 + lane * 6]) { fprintf(stderr, "gui dice: UNDO did not take the lane's roll back\n"); bad = 1; }
    {   /* the SOUND zone's dice: the selected lane's cards, nothing else (its engine, every kept value, the other lanes'
         * cards, the effects, the movement); UNDO takes it back; an empty lane's: none to click */
        static double c0[16 * 8], c1[16 * 8];
        int sel = xs->sel(p), ch = 0, other = 0, back = 0;
        dice_kept(p, xs, nl, k0); dice_read(p, v0);
        for (int k = 0; k < nl; k++) for (int i = 0; i < 8; i++) c0[k * 8 + i] = gui_value(p, LANE_ID(k, 8 + i));
        if (!gui_hit(p, xs, W_SDICE, sel)) return 5;
        dice_settle(p, xs);
        dice_kept(p, xs, nl, k1); dice_read(p, v1);
        for (int k = 0; k < nl; k++)
            for (int i = 0; i < 8; i++) {
                c1[k * 8 + i] = gui_value(p, LANE_ID(k, 8 + i));
                if (c1[k * 8 + i] != c0[k * 8 + i]) { if (k == sel) ch++; else other++; }
            }
        for (int i = 0; i < dice_nid; i++) other += v0[i] != v1[i];
        printf("gui dice: the SOUND zone's dice: lane %d, %d cards changed, %d other values\n", sel + 1, ch, other);
        if (!ch || other) { fprintf(stderr, "gui dice: the SOUND zone's dice did not roll the lane's cards alone\n"); bad = 1; }
        if (!dice_kept_same(k0, k1, nl, 1, -1)) { fprintf(stderr, "gui dice: the SOUND zone's dice moved a kept value\n"); bad = 1; }
        if (png_shot && xs->find(p, W_SDICE, sel, r)) {   /* (its hint, hovered) */
            gui_ev(p, xs, FRG_MOVE, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
            (void)gui_png(p, xs, png_shot, "dice-sound");
            gui_ev(p, xs, FRG_MOVE, 4.f, 300.f);
        }
        if (!gui_hit(p, xs, W_UNDO, -1)) return 5;
        dice_settle(p, xs);
        for (int i = 0; i < 8; i++) back += gui_value(p, LANE_ID(sel, 8 + i)) != c0[sel * 8 + i];
        printf("gui dice: UNDO: %d of lane %d's cards off\n", back, sel + 1);
        if (back) { fprintf(stderr, "gui dice: UNDO did not take the SOUND zone's roll back\n"); bad = 1; }
        if (nl < 16 && gui_hit(p, xs, W_LUP, -1)) {   /* a lane added, empty, selected: its SOUND dice (the cards') not
                                          * there; the dice beside the drawer's SOUND key, then the row's, give it an engine,
                                          * playing, that lane alone (the other lanes, their cards, the effects, the
                                          * movement kept); UNDO empties it again */
            static double e0[1 + 16 * 6], e1[1 + 16 * 6], w0[DICE_NID], w1[DICE_NID], d0[16 * 8];
            const int el = nl;
            gui_wait(); gui_flush(p); xs->tick(p);
            if (gui_hit(p, xs, W_ROW, el)) {
                gui_wait(); gui_flush(p); xs->tick(p);
                printf("gui dice: an empty lane %d selected: its SOUND dice %s\n", el + 1, xs->find(p, W_SDICE, el, r) ? "CLICKABLE" : "dim");
                if (xs->find(p, W_SDICE, el, r)) { fprintf(stderr, "gui dice: an empty lane's SOUND dice is clickable\n"); bad = 1; }
                for (int pass = 0; pass < 2; pass++) {   /* (0: the dice beside the drawer's SOUND key, 1: the row's) */
                    const int kind = pass ? W_DICE : W_EDICE;
                    const char *nm = pass ? "the row's" : "SOUND's";
                    int eo = 0, has;
                    if (!xs->find(p, kind, el, r)) { fprintf(stderr, "gui dice: empty lane %d: no %s dice\n", el + 1, nm); bad = 1; continue; }
                    dice_kept(p, xs, el + 1, e0); dice_read(p, w0);
                    for (int k = 0; k < el; k++) for (int i = 0; i < 8; i++) d0[k * 8 + i] = gui_value(p, LANE_ID(k, 8 + i));
                    if (png_shot && !pass) {   /* (its hint, hovered) */
                        gui_ev(p, xs, FRG_MOVE, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f);
                        (void)gui_png(p, xs, png_shot, "dice-empty");
                        gui_ev(p, xs, FRG_MOVE, 4.f, 300.f);
                    }
                    if (!gui_hit(p, xs, kind, el)) return 5;
                    dice_settle(p, xs);
                    dice_kept(p, xs, el + 1, e1); dice_read(p, w1);
                    for (int i = 0; i < dice_nid; i++) eo += w0[i] != w1[i];
                    for (int k = 0; k < el; k++) for (int i = 0; i < 8; i++) eo += gui_value(p, LANE_ID(k, 8 + i)) != d0[k * 8 + i];
                    has = e0[1 + el * 6] < 0.0 && e1[1 + el * 6] >= 0.0 && e1[1 + el * 6 + 1] > 0.0;
                    printf("gui dice: empty lane %d, %s dice: engine %g -> %g, HOW MANY %g; %d other values moved\n", el + 1, nm,
                           e0[1 + el * 6], e1[1 + el * 6], e1[1 + el * 6 + 1], eo);
                    if (!has) { fprintf(stderr, "gui dice: %s dice gave empty lane %d no engine playing\n", nm, el + 1); bad = 1; }
                    if (eo || !dice_kept_same(e0, e1, el, 1, -1)) { fprintf(stderr, "gui dice: %s dice on an empty lane moved another lane or the mix\n", nm); bad = 1; }
                    if (png_shot && !pass) (void)gui_png(p, xs, png_shot, "dice-empty-rolled");
                    if (!gui_hit(p, xs, W_UNDO, -1)) return 5;
                    dice_settle(p, xs);
                    dice_kept(p, xs, el + 1, e1);
                    printf("gui dice: UNDO: lane %d's engine %g\n", el + 1, e1[1 + el * 6]);
                    if (e1[1 + el * 6] >= 0.0 || !dice_kept_same(e0, e1, el, 1, -1)) { fprintf(stderr, "gui dice: UNDO did not empty lane %d again\n", el + 1); bad = 1; }
                }
            }
            (void)gui_hit(p, xs, W_LDN, -1);
            gui_wait(); gui_flush(p); xs->tick(p);
            (void)gui_hit(p, xs, W_ROW, sel);
            gui_wait(); gui_flush(p); xs->tick(p);
        }
    }
    /* the top bar's dice's arrow: RANDOM's list; nothing ticked, ROLL rolls nothing */
    if (!gui_hit(p, xs, W_RNDMENU, -1)) return 5;
    if (!xs->find(p, W_RNDGO, -1, r) || !xs->find(p, W_RNDTICK, 3, r)) { fprintf(stderr, "gui dice: RANDOM's list did not open\n"); return 5; }
    for (int i = 0; i < 4; i++) if (!gui_hit(p, xs, W_RNDTICK, i)) return 5;
    dice_kept(p, xs, nl, k0); dice_read(p, v0);
    if (!gui_hit(p, xs, W_RNDGO, -1)) return 5;
    dice_settle(p, xs);
    dice_kept(p, xs, nl, k1); dice_read(p, v1);
    for (int i = 0; i < dice_nid; i++) diff += v0[i] != v1[i];
    if (diff || !dice_kept_same(k0, k1, nl, 1, -1)) { fprintf(stderr, "gui dice: ROLL with nothing ticked changed something\n"); bad = 1; }
    if (!xs->find(p, W_RNDGO, -1, r)) { fprintf(stderr, "gui dice: RANDOM's list closed on a ROLL\n"); bad = 1; }
    if (png_shot) (void)gui_png(p, xs, png_shot, "random-none");
    for (int i = 0; i < 4; i++) if (!gui_hit(p, xs, W_RNDTICK, i)) return 5;
    /* all four ticked: engines, an effect, the movement change; LANES, LEVEL, PAN, HOW MANY, HOW ACTIVE, MIDI CH stay */
    if (!gui_hit(p, xs, W_RNDGO, -1)) return 5;
    dice_settle(p, xs);
    dice_kept(p, xs, nl, k1); dice_read(p, v1);
    for (int k = 0; k < nl; k++) neng += k0[1 + k * 6] != k1[1 + k * 6];
    for (int i = 0; i < dice_nid; i++) if (v0[i] != v1[i]) { if (i < DICE_NFX) nfx++; else nmov++; }
    printf("gui dice: ROLL: %d engines, %d effect values, %d movement values changed\n", neng, nfx, nmov);
    if (!neng || !nfx || !nmov) { fprintf(stderr, "gui dice: ROLL did not change the engines, an effect and the movement\n"); bad = 1; }
    if (!dice_kept_same(k0, k1, nl, 0, -1)) { fprintf(stderr, "gui dice: ROLL moved a kept value\n"); bad = 1; }
    if (png_shot) (void)gui_png(p, xs, png_shot, "random");
    /* UNDO (a click outside the list closes it, the click goes on): exactly as before */
    if (!gui_hit(p, xs, W_UNDO, -1)) return 5;
    dice_settle(p, xs);
    dice_kept(p, xs, nl, k1); dice_read(p, v1);
    diff = 0;
    for (int i = 0; i < dice_nid; i++)
        if (v0[i] != v1[i] && diff++ < 4) fprintf(stderr, "gui dice: after UNDO %#x %g, before %g\n", dice_ids[i], v1[i], v0[i]);
    printf("gui dice: UNDO: %d values off\n", diff);
    if (diff || !dice_kept_same(k0, k1, nl, 1, -1)) { fprintf(stderr, "gui dice: UNDO did not restore the state before the roll\n"); bad = 1; }
    if (xs->find(p, W_RNDGO, -1, r)) { fprintf(stderr, "gui dice: RANDOM's list still open after a click outside\n"); bad = 1; }
    /* the top bar's dice itself, its list closed: one click rolls (as ticked: all four), no list; UNDO */
    if (!gui_hit(p, xs, W_RND, -1)) return 5;
    dice_settle(p, xs);
    dice_kept(p, xs, nl, k1); dice_read(p, v1);
    diff = 0;
    for (int i = 0; i < dice_nid; i++) diff += v0[i] != v1[i];
    printf("gui dice: the dice's one click: %d values changed\n", diff);
    if (!diff) { fprintf(stderr, "gui dice: a click on the top bar's dice rolled nothing\n"); bad = 1; }
    if (xs->find(p, W_RNDGO, -1, r)) { fprintf(stderr, "gui dice: a click on the dice opened RANDOM's list\n"); bad = 1; }
    if (!gui_hit(p, xs, W_UNDO, -1)) return 5;
    dice_settle(p, xs);
    /* ENGINES alone ticked: new engines, the effects and the movement as they were, the kept values kept; the ticks back,
     * UNDO (its click closes the list) */
    if (!gui_hit(p, xs, W_RNDMENU, -1)) return 5;
    for (int i = 1; i < 4; i++) if (!gui_hit(p, xs, W_RNDTICK, i)) return 5;
    dice_kept(p, xs, nl, k0); dice_read(p, v0);
    if (!gui_hit(p, xs, W_RNDGO, -1)) return 5;
    dice_settle(p, xs);
    dice_kept(p, xs, nl, k1); dice_read(p, v1);
    neng = 0; diff = 0;
    for (int k = 0; k < nl; k++) neng += k0[1 + k * 6] != k1[1 + k * 6];
    for (int i = 0; i < dice_nid; i++) diff += v0[i] != v1[i];
    printf("gui dice: ROLL with ENGINES alone: %d engines, %d effect and movement values changed\n", neng, diff);
    if (!neng || diff) { fprintf(stderr, "gui dice: ENGINES alone did not change the engines alone\n"); bad = 1; }
    if (!dice_kept_same(k0, k1, nl, 0, -1)) { fprintf(stderr, "gui dice: ENGINES alone moved a kept value\n"); bad = 1; }
    for (int i = 1; i < 4; i++) if (!gui_hit(p, xs, W_RNDTICK, i)) return 5;
    if (!gui_hit(p, xs, W_UNDO, -1)) return 5;
    dice_settle(p, xs);
    dice_kept(p, xs, nl, k1);
    neng = 0;
    for (int k = 0; k < nl; k++) neng += k0[1 + k * 6] != k1[1 + k * 6];
    if (neng || !dice_kept_same(k0, k1, nl, 1, -1)) { fprintf(stderr, "gui dice: UNDO did not take the ENGINES roll back\n"); bad = 1; }
    return bad;
}
/* BINAURAL's panel, OUTPUT's arrow: AMOUNT 100 % and HEAD SIZE MEDIUM at first; open, its HEAD SIZE LARGE, its AMOUNT
 * dragged down, its OUTPUT SPEAKERS then HEADPHONES; a click outside closes it; the dice leave AMOUNT and HEAD SIZE;
 * SETTINGS' BINAURAL sets HEAD SIZE SMALL and AMOUNT one up by its value box; then the defaults again */
static void gui_drag_x(const clap_plugin_t *p, const txg_gui_shot_t *xs, float x, float y, float dx)
{
    frg_input e;
    memset(&e, 0, sizeof e);
    e.kind = FRG_DOWN; e.button = FRG_LEFT; e.x = x; e.y = y;
    xs->input(p, &e);
    e.kind = FRG_MOVE; e.x = x + dx * 0.5f; xs->input(p, &e);
    e.x = x + dx; xs->input(p, &e);
    e.kind = FRG_UP; xs->input(p, &e);
    gui_flush(p); xs->tick(p);
}
static int gui_test_binaural(const clap_plugin_t *p, const txg_gui_shot_t *xs)
{
    const uint32_t P_OUT = 4u << 8 | 45u, AMT = 4u << 8 | 46u, HEAD = 4u << 8 | 47u;
    float r[4];
    double a0, h0, h1, a1, o1, o2, a2, h2, h3, a3;
    int bad = 0, open, closed;
    gui_key(p, xs, FRK_ESCAPE);
    a0 = gui_value(p, AMT); h0 = gui_value(p, HEAD);
    if (!gui_hit(p, xs, W_BINMENU, -1)) return 5;
    open = xs->find(p, W_PICKER, -5, r);
    if (xs->fits(p, 5) != 1) { fprintf(stderr, "gui: a text of BINAURAL's panel does not fit its room\n"); bad = 1; }
    if (png_shot) (void)gui_png(p, xs, png_shot, "binaural");
    if (!gui_hit(p, xs, W_SEG, (int)((HEAD & 0xFFFFu) << 8 | 2u))) return 5;
    h1 = gui_value(p, HEAD);
    if (!xs->find(p, W_PARAM, (int)AMT, r)) { fprintf(stderr, "gui: no BINAURAL AMOUNT\n"); return 5; }
    gui_drag_x(p, xs, r[0] + r[2] - 8.f, r[1] + r[3] * 0.5f, -110.f);
    a1 = gui_value(p, AMT);
    if (!gui_hit(p, xs, W_SEG, (int)((P_OUT & 0xFFFFu) << 8 | 0u))) return 5;
    o1 = gui_value(p, P_OUT);
    if (png_shot) (void)gui_png(p, xs, png_shot, "binaural-speakers");
    if (!gui_hit(p, xs, W_SEG, (int)((P_OUT & 0xFFFFu) << 8 | 1u))) return 5;
    o2 = gui_value(p, P_OUT);
    gui_click(p, xs, 300.f, 200.f, 0);   /* (outside: the place) */
    closed = !xs->find(p, W_PICKER, -5, r);
    if (!gui_hit(p, xs, W_RND, -1)) return 5;
    dice_settle(p, xs);
    a2 = gui_value(p, AMT); h2 = gui_value(p, HEAD);
    if (!gui_hit(p, xs, W_UNDO, -1)) return 5;
    dice_settle(p, xs);
    if (!gui_hit(p, xs, W_SET, -1)) return 5;
    if (!gui_hit(p, xs, W_SEG, (int)((HEAD & 0xFFFFu) << 8 | 0u))) return 5;
    if (!gui_hit(p, xs, W_FIELD, (int)AMT)) return 5;
    h3 = gui_value(p, HEAD); a3 = gui_value(p, AMT);
    gui_key(p, xs, FRK_ESCAPE);
    printf("gui BINAURAL: AMOUNT %g, HEAD SIZE %g at first; the panel %s, LARGE %g, AMOUNT dragged %g, OUTPUT %g then %g, "
           "a click outside %s; the dice: %g, %g; SETTINGS: HEAD SIZE %g, AMOUNT %g\n", a0, h0, open ? "open" : "SHUT", h1, a1,
           o1, o2, closed ? "closes it" : "LEAVES IT", a2, h2, h3, a3);
    if (a0 != 100.0 || h0 != 1.0 || !open || h1 != 2.0 || !(a1 < 100.0 && a1 > 0.0) || o1 != 0.0 || o2 != 1.0 || !closed ||
        a2 != a1 || h2 != 2.0 || h3 != 0.0 || a3 != (a1 + 1.0 > 100.0 ? 0.0 : a1 + 1.0)) {
        fprintf(stderr, "gui: BINAURAL's panel or SETTINGS' BINAURAL\n"); bad = 1;
    }
    {   /* (the defaults again, for what follows) */
        const uint32_t id[2] = { AMT, HEAD };
        const int v[2] = { 100, 1 };
        gui_set(p, id, v, 2);
        xs->tick(p);
    }
    return bad;
}
/* OUTPUT, at the effects band's right end: HEADPHONES at first (the plugin's default); a click SPEAKERS, another
 * HEADPHONES again; the top bar's dice (all four ticked) leave it, UNDO (its place: gui_zones) */
static int gui_test_output(const clap_plugin_t *p, const txg_gui_shot_t *xs)
{
    const uint32_t P_OUT = 4u << 8 | 45u;
    float r[4];
    double v0, v1, v2, v3;
    int bad = 0;
    gui_key(p, xs, FRK_ESCAPE);
    if (!xs->find(p, W_PARAM, (int)P_OUT, r)) { fprintf(stderr, "gui: no OUTPUT\n"); return 5; }
    v0 = gui_value(p, P_OUT);
    if (png_shot) (void)gui_png(p, xs, png_shot, "output");
    gui_click(p, xs, r[0] + r[2] - 12.f, r[1] + r[3] * 0.5f, 0);
    v1 = gui_value(p, P_OUT);
    if (png_shot) (void)gui_png(p, xs, png_shot, "output-speakers");
    gui_click(p, xs, r[0] + 12.f, r[1] + r[3] * 0.5f, 0);
    v2 = gui_value(p, P_OUT);
    if (!gui_hit(p, xs, W_RND, -1)) return 5;
    dice_settle(p, xs);
    v3 = gui_value(p, P_OUT);
    if (!gui_hit(p, xs, W_UNDO, -1)) return 5;
    dice_settle(p, xs);
    printf("gui OUTPUT %g, a click %g, another %g; the dice: %g\n", v0, v1, v2, v3);
    if (v0 != 1.0 || v1 != 0.0 || v2 != 1.0 || v3 != 1.0) { fprintf(stderr, "gui: OUTPUT's switch\n"); bad = 1; }
    bad |= gui_test_binaural(p, xs);
    return bad;
}
/* the top bar's items, left to right: TEXTURA, HELP, the previous scene, the scene's box, the next, SAVE, UNDO, the tempo
 * key, PLAY ALL,
 * LANES' minus and plus, LEVEL, the dice and its arrow, SETTINGS: in order, apart, inside the bar; every text inside its box at its
 * widest (gui_core.c draw_top's own measure: the box at the widest scene name and lane count) */
static int gui_topbar(const clap_plugin_t *p, const txg_gui_shot_t *xs, int pw, int ph)
{
    static const int K[15] = { W_LOGO, W_HELP, W_PREV, W_PRESET, W_NEXT, W_SAVE, W_UNDO, W_TKEY, W_REC, W_LDN, W_LUP, W_LVL, W_RND,
                               W_RNDMENU, W_SET };
    float a[15][4], s = fminf((float)pw / 1200.f, (float)ph / 720.f), W = (float)pw / s;
    int bad = 0, fit;
    xs->tick(p);
    for (int i = 0; i < 15; i++) if (!xs->find(p, K[i], -1, a[i])) { fprintf(stderr, "gui top bar: no control %d\n", K[i]); return 5; }
    for (int i = 0; i < 15; i++) {
        if (a[i][0] < 0.f || a[i][0] + a[i][2] > W || a[i][1] < 0.f || a[i][1] + a[i][3] > 52.f) {
            fprintf(stderr, "gui top bar: control %d outside the bar\n", K[i]); bad = 1;
        }
        if (i && a[i][0] < a[i - 1][0] + a[i - 1][2] + (K[i] == W_RNDMENU ? 0.f : 4.f)) {   /* (the dice and its arrow: one
                                          * button, split) */
            fprintf(stderr, "gui top bar: controls %d and %d closer than 4 px (%g, %g)\n", K[i - 1], K[i], a[i - 1][0] + a[i - 1][2], a[i][0]);
            bad = 1;
        }
    }
    fit = xs->fits(p, 0);
    printf("gui top bar: TEXTURA ..%g, HELP %g..%g, < %g, the scene's box %g..%g, > ..%g, SAVE %g; texts %s\n", a[0][0] + a[0][2],
           a[1][0], a[1][0] + a[1][2], a[2][0], a[3][0], a[3][0] + a[3][2], a[4][0] + a[4][2], a[5][0], fit == 1 ? "whole" : "CUT");
    if (fit != 1) { fprintf(stderr, "gui top bar: a text does not fit its box\n"); bad = 1; }
    return bad;
}
/* the two zones under the rows: SOUND (the selected lane's drawer) and EFFECTS (the strip: a 4 px gap, its 20 px band,
 * then its sections). The drawer's cards above the gap; the sections' heads in order left to right, 8 px apart (the
 * arrows between them), inside the window, under the band; their two controls under the head and inside the window;
 * every text of both zones inside its room (gui_core.c's own measure: txg_fits 3), also with a section's drawer open
 * (its head says CLOSE) */
static int gui_zones(const clap_plugin_t *p, const txg_gui_shot_t *xs, int pw, int ph)
{
    static const uint32_t CELL[7] = { 4u << 8 | 27u, 4u << 8 | 48u, 4u << 8 | 52u, 4u << 8 | 0u, 4u << 8 | 16u, 0, 0 };
    float s = fminf((float)pw / 1200.f, (float)ph / 720.f), W = (float)pw / s, H = (float)ph / s, fy = H - 148.f, a[7][4], r[4];
    int bad = 0, k, fit, fit_open;
    xs->tick(p);
    for (k = 0; k < 16; k++) if (xs->find(p, W_PARAM, (int)LANE_ID(k, 8), r)) break;
    if (k == 16) { fprintf(stderr, "gui zones: no card in the drawer\n"); return 5; }
    if (r[1] + r[3] > fy + 0.01f) { fprintf(stderr, "gui zones: a card (%.0f..%.0f) over the strip's gap (%.0f)\n", r[1], r[1] + r[3], fy); bad = 1; }
    for (int i = 0; i < 7; i++) {
        if (!xs->find(p, W_FXOPEN, i, a[i])) { fprintf(stderr, "gui zones: no head for section %d\n", i); return 5; }
        if (a[i][0] < 0.f || a[i][0] + a[i][2] > W + 0.01f || a[i][1] < fy + 24.f - 0.01f) {
            fprintf(stderr, "gui zones: section %d's head outside the strip under its band\n", i); bad = 1;
        }
        if (i && a[i][0] < a[i - 1][0] + a[i - 1][2] + 8.f - 0.01f) { fprintf(stderr, "gui zones: sections %d and %d closer than 8 px\n", i - 1, i); bad = 1; }
        if (CELL[i] && (!xs->find(p, W_PARAM, (int)CELL[i], r) || r[1] < a[i][1] + a[i][3] - 0.01f || r[1] + r[3] > H + 0.01f ||
                        r[0] < a[i][0] - 0.01f || r[0] + r[2] > a[i][0] + a[i][2] + 0.01f)) {
            fprintf(stderr, "gui zones: section %d's first control not under its head, inside it\n", i); bad = 1;
        }
    }
    if (!xs->find(p, W_PARAM, 4 << 8 | 45, r) || r[0] < W * 0.4f || r[0] + r[2] > W - 13.f + 0.01f || r[1] < fy + 4.f - 0.01f ||
        r[1] + r[3] > fy + 24.f + 0.01f) {
        fprintf(stderr, "gui zones: OUTPUT not at the right end of the strip's band\n"); bad = 1;
    } else {
        float b[4];
        if (!xs->find(p, W_BINMENU, -1, b) || b[0] < r[0] + r[2] - 0.01f || b[0] + b[2] > W - 13.f + 0.01f || b[1] != r[1] || b[3] != r[3]) {
            fprintf(stderr, "gui zones: OUTPUT's arrow not beside it, at the band's end\n"); bad = 1;
        }
    }
    fit = xs->fits(p, 5);
    if (!gui_hit(p, xs, W_FXOPEN, 0) || !gui_open_fx(p, xs, 0)) { fprintf(stderr, "gui zones: COMP's drawer did not open\n"); return 5; }
    fit_open = xs->fits(p, 5);
    if (!gui_hit(p, xs, W_FXOPEN, 0) || !gui_open_fx(p, xs, -1)) { fprintf(stderr, "gui zones: COMP's drawer did not close\n"); return 5; }
    printf("gui zones: SOUND's cards above the gap (%.0f), EFFECTS' 7 heads from %.0f, in order, 8 px apart or more, OUTPUT at "
           "the band's end; texts %s, with "
           "COMP's drawer open %s\n", fy, a[0][1], fit == 1 ? "whole" : "CUT", fit_open == 1 ? "whole" : "CUT");
    if (fit != 1 || fit_open != 1) { fprintf(stderr, "gui zones: a text of the drawer or the strip does not fit its room\n"); bad = 1; }
    return bad;
}
/* HELP and the tour: HELP shows step 1 (one click); NEXT through the eight, each
 * card inside the window (8 px in) and off the part it lights, that part inside the window, the card's texts whole; DONE
 * closes it and writes the flag; MANUAL on step 8 only; BACK (none on step 1), Right / Return / Left, Esc; SKIP writes the flag too. The flag
 * (unit level): none, it would start; there, it would not; a test run, never; it never starts by itself here */
static int tour_step(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* the step shown (0 .. 7), -1 none */
{
    float r[4];
    xs->tick(p);
    for (int i = 0; i < 8; i++) if (xs->find(p, W_TOUR, i, r)) return i;
    return -1;
}
static int file_there(const char *path) { FILE *f = fopen(path, "rb"); if (f) fclose(f); return f != 0; }
static int gui_tour(const clap_plugin_t *p, const txg_gui_shot_t *xs, const char *png, int pw, int ph)
{
    float s = fminf((float)pw / 1200.f, (float)ph / 720.f), W = (float)pw / s, H = (float)ph / s, r[4], c[4];
    int bad = 0, st, worst = 0;
    char dir[1024], flag[1100], tag[16];
    const char *sl = png ? strrchr(png, '/') : 0, *bs = png ? strrchr(png, '\\') : 0;
    if (bs && (!sl || bs > sl)) sl = bs;
    if (sl) snprintf(dir, sizeof dir, "%.*s", (int)(sl - png), png); else snprintf(dir, sizeof dir, ".");
    snprintf(flag, sizeof flag, "%s/tour-seen", dir);
    remove(flag);
    if (tour_step(p, xs) != -1) { fprintf(stderr, "gui tour: it started by itself in a test run\n"); bad = 1; }
    if (xs->first_run(p, dir, 0) != 1) { fprintf(stderr, "gui tour: no flag, yet it would not start\n"); bad = 1; }
    if (xs->first_run(p, dir, 1) != 0) { fprintf(stderr, "gui tour: it would start in a test run\n"); bad = 1; }
    xs->tour_dir(p, dir);
    if (!gui_hit(p, xs, W_HELP, -1)) return 5;
    for (int i = 0; i < 8; i++) {
        float d;
        if ((st = tour_step(p, xs)) != i) { fprintf(stderr, "gui tour: step %d shown, %d wanted\n", st + 1, i + 1); return 5; }
        if (!xs->find(p, W_TOUR, i, c) || !xs->find(p, W_TOURLIT, i, r)) return 5;
        if (c[0] < 8.f - 0.01f || c[1] < 8.f - 0.01f || c[0] + c[2] > W - 8.f + 0.01f || c[1] + c[3] > H - 8.f + 0.01f) {
            fprintf(stderr, "gui tour: step %d's card outside the window (%.0f %.0f %.0f %.0f in %.0f x %.0f)\n", i + 1, c[0], c[1], c[2], c[3], W, H);
            bad = 1;
        }
        if (r[2] < 20.f || r[3] < 20.f || r[0] < -0.01f || r[1] < -0.01f || r[0] + r[2] > W + 0.01f || r[1] + r[3] > H + 0.01f) {
            fprintf(stderr, "gui tour: step %d lights %.0f %.0f %.0f %.0f (in %.0f x %.0f)\n", i + 1, r[0], r[1], r[2], r[3], W, H);
            bad = 1;
        }
        if (c[0] < r[0] + r[2] + 2.f && r[0] - 2.f < c[0] + c[2] && c[1] < r[1] + r[3] + 2.f && r[1] - 2.f < c[1] + c[3]) {
            fprintf(stderr, "gui tour: step %d's card over the part it lights\n", i + 1);
            bad = 1;
        }
        d = fmaxf(fmaxf(r[0] - (c[0] + c[2]), c[0] - (r[0] + r[2])), fmaxf(r[1] - (c[1] + c[3]), c[1] - (r[1] + r[3])));
        if (i == 0 || d < (float)worst) worst = (int)d;
        if (xs->fits(p, 1) != 1) { fprintf(stderr, "gui tour: a text of step %d's card does not fit\n", i + 1); bad = 1; }
        if (!xs->find(p, W_TOURBTN, 3, r) != (i < 7)) { fprintf(stderr, "gui tour: MANUAL %s on step %d\n", i < 7 ? "shown" : "missing", i + 1); bad = 1; }
        snprintf(tag, sizeof tag, "tour-%d", i + 1);
        if (png) bad |= gui_png(p, xs, png, tag) != 0;
        if (!gui_hit(p, xs, W_TOURBTN, 2)) return 5;   /* NEXT (the last: DONE) */
    }
    if (tour_step(p, xs) != -1) { fprintf(stderr, "gui tour: DONE did not close it\n"); bad = 1; }
    if (!file_there(flag) || xs->first_run(p, dir, 0) != 0) { fprintf(stderr, "gui tour: DONE wrote no flag\n"); bad = 1; }
    /* BACK, the keys, Esc */
    if (!gui_hit(p, xs, W_HELP, -1)) return 5;
    if (xs->find(p, W_TOURBTN, 1, r)) { fprintf(stderr, "gui tour: BACK on the first step\n"); bad = 1; }
    if (!gui_hit(p, xs, W_TOURBTN, 2) || tour_step(p, xs) != 1) { fprintf(stderr, "gui tour: NEXT\n"); bad = 1; }
    if (!gui_hit(p, xs, W_TOURBTN, 1) || tour_step(p, xs) != 0) { fprintf(stderr, "gui tour: BACK\n"); bad = 1; }
    gui_key(p, xs, FRK_RIGHT);
    if (tour_step(p, xs) != 1) { fprintf(stderr, "gui tour: Right\n"); bad = 1; }
    gui_key(p, xs, FRK_RETURN);
    if (tour_step(p, xs) != 2) { fprintf(stderr, "gui tour: Return\n"); bad = 1; }
    gui_key(p, xs, FRK_LEFT);
    if (tour_step(p, xs) != 1) { fprintf(stderr, "gui tour: Left\n"); bad = 1; }
    gui_key(p, xs, FRK_ESCAPE);
    if (tour_step(p, xs) != -1) { fprintf(stderr, "gui tour: Esc did not skip it\n"); bad = 1; }
    /* SKIP */
    remove(flag);
    if (!gui_hit(p, xs, W_HELP, -1) || !gui_hit(p, xs, W_TOURBTN, 0)) return 5;
    if (tour_step(p, xs) != -1 || !file_there(flag)) { fprintf(stderr, "gui tour: SKIP did not end it with the flag\n"); bad = 1; }
    remove(flag);
    xs->tour_dir(p, "");
    printf("gui tour: 8 steps, cards inside the window, %d px or more off what they light; NEXT BACK DONE SKIP, keys, flag %s\n",
           worst, bad ? "FAILED" : "ok");
    return bad;
}
/* the top bar's right end: LEVEL, the dice, SETTINGS apart and inside the window; the rows' ENGINE and dice icons in
 * one column */
static int gui_top(const clap_plugin_t *p, const txg_gui_shot_t *xs, int pw, int ph)
{
    float a[3][4], s = fminf((float)pw / 1200.f, (float)ph / 720.f), W = (float)pw / s, x0 = -1.f, r[4];
    static const int K[3] = { W_LVL, W_RND, W_SET };
    int bad = 0, n = 0;
    for (int i = 0; i < 3; i++) if (!xs->find(p, K[i], -1, a[i])) { fprintf(stderr, "gui: no top bar control %d\n", K[i]); return 5; }
    for (int i = 0; i < 3; i++) {
        if (a[i][0] < 0.f || a[i][0] + a[i][2] > W || a[i][1] < 0.f || a[i][1] + a[i][3] > 52.f) {
            fprintf(stderr, "gui: top bar control %d outside the window\n", K[i]); bad = 1;
        }
        for (int j = i + 1; j < 3; j++)
            if (a[i][0] < a[j][0] + a[j][2] && a[j][0] < a[i][0] + a[i][2] && a[i][1] < a[j][1] + a[j][3] && a[j][1] < a[i][1] + a[i][3]) {
                fprintf(stderr, "gui: top bar controls %d and %d overlap\n", K[i], K[j]); bad = 1;
            }
    }
    for (int k = 0; k < 16; k++) {
        float d[4];
        if (!xs->find(p, W_SND, k, r)) continue;
        if (x0 < 0.f) x0 = r[0];
        if (r[0] != x0) { fprintf(stderr, "gui: lane %d's ENGINE icon off the column (%g, %g)\n", k + 1, r[0], x0); bad = 1; }
        if (xs->find(p, W_DICE, k, d) && (d[0] != x0 + r[2] + 4.f || d[1] != r[1])) { fprintf(stderr, "gui: lane %d's dice off the column\n", k + 1); bad = 1; }
        n++;
    }
    printf("gui top bar: LEVEL %g..%g, dice %g..%g, SETTINGS %g..%g of %g; %d rows' icons at x %g\n", a[0][0], a[0][0] + a[0][2],
           a[1][0], a[1][0] + a[1][2], a[2][0], a[2][0] + a[2][2], W, n, x0);
    return bad;
}
/* SAVE (gui_core.c save_open): it opens on the first free user preset with a name drawn (two words, the save mode's
 * letters, never a user preset's name); the dice draws another; a key typed replaces the name drawn; a used preset
 * chosen shows its own name and says SAVE replaces it; back on the free one, the name drawn is back; the save lands in
 * the free preset, the others untouched; all 16 used: on the one loaded, saying so */
static int save_info(const clap_plugin_t *p, const txg_gui_shot_t *xs, int *slot, char nm[12], char *line)
{
    int fit;
    xs->tick(p);
    return xs->save(p, slot, nm, line, 128, &fit);
}
static int save_drawn_ok(const char *nm, char names[16][12], int n)   /* a name drawn: two words, the letters, new */
{
    int sp = 0;
    size_t m = strlen(nm);
    if (m < 5 || m > 11) return 0;
    for (size_t i = 0; i < m; i++) {
        if (nm[i] == ' ') sp++;
        else if (!(nm[i] >= 'A' && nm[i] <= 'Z')) return 0;
    }
    for (int i = 0; i < n; i++) if (!strcmp(nm, names[i])) return 0;
    return sp == 1 && nm[0] != ' ' && nm[m - 1] != ' ';
}
static int save_done(const clap_plugin_t *p, const txg_gui_shot_t *xs, int k)   /* the save into k shown done */
{
    int slot;
    char nm[12], line[128], want[16];
    snprintf(want, sizeof want, "U%02d ", k + 1);
    for (int i = 0; i < 200; i++) {
        struct timespec ts = { 0, 10000000 };
        gui_flush(p);
        if (save_info(p, xs, &slot, nm, line) && strncmp(line, "SAVING", 6) &&
            (!strncmp(line, want, 4) ? !strstr(line, "EMPTY") : !strncmp(line, "ALL 16", 6))) return 1;
        nanosleep(&ts, 0);
    }
    return 0;
}
static int gui_test_save(const clap_plugin_t *p, const txg_gui_shot_t *xs)
{
    int bad = 0, slot;
    char nm[12], n0[12], line[128], names[16][12], drawn[12];
    gui_key(p, xs, FRK_ESCAPE);
    if (!gui_hit(p, xs, W_SAVE, -1) || !save_info(p, xs, &slot, n0, line)) { fprintf(stderr, "gui save: no panel\n"); return 5; }
    printf("gui save: opens on U%02d \"%s\", \"%s\"\n", slot + 1, n0, line);
    if (slot != 0 || !save_drawn_ok(n0, names, 0) || strcmp(line, "U01 IS EMPTY: SAVE MAKES A NEW PRESET THERE")) {
        fprintf(stderr, "gui save: not on U01 with a name drawn\n"); bad = 1;
    }
    if (!gui_hit(p, xs, W_NAMEDICE, -1)) return 5;
    (void)save_info(p, xs, &slot, nm, line);
    printf("gui save: the dice: \"%s\" -> \"%s\"\n", n0, nm);
    if (!save_drawn_ok(nm, names, 0) || !strcmp(nm, n0)) { fprintf(stderr, "gui save: the dice drew no new name\n"); bad = 1; }
    for (const char *t = "TEST"; *t; t++) gui_key(p, xs, *t);
    (void)save_info(p, xs, &slot, nm, line);
    if (strcmp(nm, "TEST")) { fprintf(stderr, "gui save: typed over the name drawn: \"%s\"\n", nm); bad = 1; }
    gui_key(p, xs, FRK_RETURN);
    if (!save_done(p, xs, 0)) { fprintf(stderr, "gui save: U01 never saved\n"); return 5; }
    snprintf(names[0], 12, "TEST");
    gui_key(p, xs, FRK_ESCAPE);
    /* U01 used, loaded: SAVE opens on U02 */
    if (!gui_hit(p, xs, W_SAVE, -1) || !save_info(p, xs, &slot, drawn, line)) return 5;
    printf("gui save: U01 saved; SAVE opens on U%02d \"%s\"\n", slot + 1, drawn);
    if (slot != 1 || !save_drawn_ok(drawn, names, 1)) { fprintf(stderr, "gui save: not on U02 with a name drawn\n"); bad = 1; }
    if (!gui_hit(p, xs, W_SLOT, 0)) return 5;
    (void)save_info(p, xs, &slot, nm, line);
    printf("gui save: U01 chosen: \"%s\", \"%s\"\n", nm, line);
    if (slot != 0 || strcmp(nm, "TEST") || strcmp(line, "U01 HOLDS \"TEST\": SAVE REPLACES IT")) {
        fprintf(stderr, "gui save: U01 not shown as replaced\n"); bad = 1;
    }
    if (png_shot) (void)gui_png(p, xs, png_shot, "save-replace");
    if (!gui_hit(p, xs, W_SLOT, 1)) return 5;
    (void)save_info(p, xs, &slot, nm, line);
    if (slot != 1 || strcmp(nm, drawn)) { fprintf(stderr, "gui save: back on U02, not its name drawn (\"%s\")\n", nm); bad = 1; }
    gui_key(p, xs, FRK_ESCAPE);
    /* U02 .. U16, each where SAVE opens: the next free one, a new name */
    for (int k = 1; k < 16; k++) {
        if (!gui_hit(p, xs, W_SAVE, -1) || !save_info(p, xs, &slot, nm, line)) return 5;
        if (slot != k || !save_drawn_ok(nm, names, k)) { fprintf(stderr, "gui save: SAVE %d on U%02d \"%s\"\n", k + 1, slot + 1, nm); bad = 1; }
        snprintf(names[k], 12, "%s", nm);
        gui_key(p, xs, FRK_RETURN);
        if (!save_done(p, xs, k)) { fprintf(stderr, "gui save: U%02d never saved\n", k + 1); return 5; }
        gui_key(p, xs, FRK_ESCAPE);
    }
    /* all 16 used: on U16 (loaded), saying so; U01 still TEST */
    if (!gui_hit(p, xs, W_SAVE, -1) || !save_info(p, xs, &slot, nm, line)) return 5;
    printf("gui save: all 16 used: on U%02d \"%s\", \"%s\"\n", slot + 1, nm, line);
    if (slot != 15 || strcmp(nm, names[15]) || strncmp(line, "ALL 16 ARE USED: SAVE REPLACES U16", 34)) {
        fprintf(stderr, "gui save: all 16 used, not on U16 saying so\n"); bad = 1;
    }
    if (png_shot) (void)gui_png(p, xs, png_shot, "save-full");
    if (!gui_hit(p, xs, W_SLOT, 0)) return 5;
    (void)save_info(p, xs, &slot, nm, line);
    if (strcmp(nm, "TEST")) { fprintf(stderr, "gui save: U01 changed (\"%s\")\n", nm); bad = 1; }
    for (int k = 1; k < 16; k++) {
        if (!gui_hit(p, xs, W_SLOT, k)) return 5;
        (void)save_info(p, xs, &slot, nm, line);
        if (strcmp(nm, names[k])) { fprintf(stderr, "gui save: U%02d changed (\"%s\")\n", k + 1, nm); bad = 1; }
    }
    printf("gui save: 16 saved, each into the next free one, none changed after\n");
    gui_key(p, xs, FRK_ESCAPE);
    return bad;
}
static int gui_test3b(const clap_plugin_t *p, const txg_gui_shot_t *xs)   /* the browsers, SETTINGS, a colour, SPACE */
{
    int bad = 0, f0 = -1, s0 = -1, f1 = -1, s1 = -1;
    double v0, v1;
    float r[4];
    /* the presets browser: the next bank's first preset loaded (PRESET follows a factory one) */
    v0 = gui_value(p, ID_PRESET);
    if (!gui_hit(p, xs, W_PRESET, -1)) return 5;
    gui_key(p, xs, FRK_RIGHT);
    gui_key(p, xs, FRK_RETURN);
    gui_key(p, xs, FRK_ESCAPE);
    gui_wait(); gui_flush(p); xs->tick(p);
    v1 = gui_value(p, ID_PRESET);
    printf("gui presets: PRESET %g -> %g\n", v0, v1);
    if (v1 == v0) { fprintf(stderr, "gui: the presets browser did not load\n"); bad = 1; }
    /* the sound browser on lane 1: the next family's first sound kept */
    if (!xs->lane(p, 0, &f0, &s0)) { fprintf(stderr, "gui: lane 1 empty\n"); return 5; }
    if (!gui_hit(p, xs, W_SND, 0)) return 5;
    gui_key(p, xs, FRK_RIGHT);
    gui_key(p, xs, FRK_RETURN);
    gui_wait(); gui_flush(p); xs->tick(p);
    (void)xs->lane(p, 0, &f1, &s1);
    printf("gui sounds: lane 1 %d.%d -> %d.%d\n", f0, s0, f1, s1);
    if (f1 == f0 || s1 != 0) { fprintf(stderr, "gui: the sound browser did not set the sound\n"); bad = 1; }
    /* SETTINGS: lane 2's channel one up, EFFECTS ON LOAD set to NEVER */
    v0 = gui_value(p, 4u << 8 | 63u);
    if (!gui_hit(p, xs, W_SET, -1)) return 5;
    if (!gui_hit(p, xs, W_FIELD, 0x400 | 63)) return 5;
    if (!gui_hit(p, xs, W_SEG, (0x400 | 38) << 8 | 2)) return 5;
    gui_key(p, xs, FRK_ESCAPE);
    v1 = gui_value(p, 4u << 8 | 63u);
    printf("gui settings: lane 2 channel %g -> %g, EFFECTS ON LOAD %g\n", v0, v1, gui_value(p, 4u << 8 | 38u));
    if (v1 == v0 || gui_value(p, 4u << 8 | 38u) != 2.0) { fprintf(stderr, "gui: SETTINGS\n"); bad = 1; }
    /* the colour picker: lane 1's engine TEAL (6; in the saved state) */
    if (xs->find(p, W_ROW, 0, r)) gui_click(p, xs, r[0] + 30.f, r[1] + r[3] * 0.5f, 0);
    if (!gui_hit(p, xs, W_COLDOT, 0)) return 5;
    if (!gui_hit(p, xs, W_SWATCH, 6)) return 5;
    gui_key(p, xs, FRK_ESCAPE);
    /* SPACE: lane 1 dragged left on the ground */
    if (!gui_hit(p, xs, W_VSPACE, -1) || !xs->find(p, W_DOT, 0, r)) return 5;
    v0 = gui_value(p, LANE_ID(0, 4));
    {
        frg_input e;
        memset(&e, 0, sizeof e);
        e.kind = FRG_DOWN; e.button = FRG_LEFT; e.x = r[0] + r[2] * 0.5f; e.y = r[1] + r[3] * 0.5f;
        xs->input(p, &e);
        e.kind = FRG_MOVE; e.x -= 60.f; e.y += 10.f;
        xs->input(p, &e);
        e.kind = FRG_UP;
        xs->input(p, &e);
        gui_flush(p); xs->tick(p);
    }
    v1 = gui_value(p, LANE_ID(0, 4));
    printf("gui SPACE: lane 1 PAN %g -> %g\n", v0, v1);
    if (!(v1 < v0)) { fprintf(stderr, "gui: the SPACE drag did not move PAN\n"); bad = 1; }
    return bad;
}
/* the place's tabs and its M/S tab: MAP | SPACE | M/S in a row, the place's head after them (its names whole: the lane's
 * and the widest sound name at its smallest size); M/S: the mix's stereo picture, its half circle round inside the place
 * under the tabs, its levels and correlation under it inside the place, no lane's dot, every text in its room; the tab
 * saved as the view ("view":"2"); then MAP again */
static int gui_mstab(const clap_plugin_t *p, const txg_gui_shot_t *xs, const char *png)
{
    float a[4], b[4], m[4], pl[4], sc[4], lv[4], d[4];
    int bad = 0, fit, hfit, dots = 0, saved = 0;
    xs->tick(p);
    hfit = xs->fits(p, 4);
    if (!xs->find(p, W_VMAP, -1, a) || !xs->find(p, W_VSPACE, -1, b) || !xs->find(p, W_VMS, -1, m)) {
        fprintf(stderr, "gui M/S tab: no MAP | SPACE | M/S\n");
        return 5;
    }
    if (a[0] + a[2] > b[0] + 0.01f || b[0] + b[2] > m[0] + 0.01f || a[1] != b[1] || b[1] != m[1] || a[3] != m[3]) {
        fprintf(stderr, "gui M/S tab: the tabs are not in one row\n"); bad = 1;
    }
    for (int k = 0; k < 16; k++)          /* (the head's colour dot: the place's, drawn before the drawer's) */
        if (xs->find(p, W_COLDOT, k, d)) {
            if (d[1] < m[1] + m[3] && d[0] < m[0] + m[2] + 8.f) { fprintf(stderr, "gui M/S tab: the head over the tabs\n"); bad = 1; }
            break;
        }
    if (hfit != 1) { fprintf(stderr, "gui M/S tab: the place's head does not fit beside the tabs\n"); bad = 1; }
    if (!gui_hit(p, xs, W_VMS, -1)) return 5;
    fit = xs->fits(p, 3);
    if (!xs->find(p, W_PLACE, -1, pl) || !xs->find(p, W_MSM, 1, sc) || !xs->find(p, W_MSM, 0, lv)) {
        fprintf(stderr, "gui M/S tab: no scope / levels\n");
        return 5;
    }
    for (int k = 0; k < 16; k++) dots += xs->find(p, W_DOT, k, d);
    if (sc[2] < 2.f * sc[3] - 0.5f || sc[2] > 2.f * sc[3] + 0.5f || sc[3] < 100.f || sc[0] < pl[0] + 4.f ||
        sc[0] + sc[2] > pl[0] + pl[2] - 4.f || sc[1] < m[1] + m[3] + 8.f || lv[1] < sc[1] + sc[3] || lv[0] < pl[0] + 4.f ||
        lv[0] + lv[2] > pl[0] + pl[2] - 4.f || lv[1] + lv[3] > pl[1] + pl[3] - 4.f) {
        fprintf(stderr, "gui M/S tab: the scope or the levels outside the place\n"); bad = 1;
    }
    if (dots) { fprintf(stderr, "gui M/S tab: %d lane dots over it\n", dots); bad = 1; }
    if (fit != 1) { fprintf(stderr, "gui M/S tab: a text does not fit its room\n"); bad = 1; }
    {
        const clap_plugin_state_t *st = p->get_extension(p, CLAP_EXT_STATE);
        mem_t mm = {0, 0, 0};
        clap_ostream_t os = { &mm, os_write };
        if (st && st->save(p, &os)) { mm.b = realloc(mm.b, mm.n + 1); mm.b[mm.n] = 0; saved = strstr(mm.b, "\"view\":\"2\"") != 0; }
        free(mm.b);
        if (!saved) { fprintf(stderr, "gui M/S tab: not saved as the view\n"); bad = 1; }
    }
    printf("gui M/S tab: tabs %g..%g, scope %.0f x %.0f at %.0f %.0f, levels %.0f..%.0f in the place %.0f..%.0f; texts %s; "
           "head %s; view %s\n", a[0], m[0] + m[2], sc[2], sc[3], sc[0], sc[1], lv[1], lv[1] + lv[3], pl[1], pl[1] + pl[3],
           fit == 1 ? "whole" : "CUT", hfit == 1 ? "whole" : "CUT", saved ? "saved" : "MISSING");
    if (png) bad |= gui_png(p, xs, png, "ms-tab") != 0;
    if (!gui_hit(p, xs, W_VMAP, -1)) return 5;
    return bad;
}
/* the FILTER's response as gui_core.c fr_db draws it (dB at f Hz): what the peaks' places are checked against */
static float tf_db(float f, int hp, int lp, int hr, int lr, int sl)
{
    float m = 1.f, q0 = sl == 1 ? 0.541f : sl == 2 ? 1.f : 0.707f;
    if (hp > 0) {
        float fc = 20.f * powf(1000.f, (float)hp / 127.f), a = f / fc, q = q0 + (4.f - 0.707f) * (float)hr / 127.f;
        m *= a * a / sqrtf((1.f - a * a) * (1.f - a * a) + (a / q) * (a / q));
        if (sl == 1) m *= a * a / sqrtf((1.f - a * a) * (1.f - a * a) + (a / 1.307f) * (a / 1.307f));
        if (sl == 2) m *= a / sqrtf(1.f + a * a);
    }
    if (lp < 127) {
        float fc = 20.f * powf(1000.f, (float)lp / 127.f), b = f / fc, q = q0 + (4.f - 0.707f) * (float)lr / 127.f;
        m *= 1.f / sqrtf((1.f - b * b) * (1.f - b * b) + (b / q) * (b / q));
        if (sl == 1) m *= 1.f / sqrtf((1.f - b * b) * (1.f - b * b) + (b / 1.307f) * (b / 1.307f));
        if (sl == 2) m *= 1.f / sqrtf(1.f + b * b);
    }
    return 20.f * log10f(m < 1e-9f ? 1e-9f : m);
}
/* FILTER at this size: the strip card's curve and the drawer's graph each show both edges (HIGH PASS on, LOW PASS not
 * open) at their own heights, over the 0 dB line where the response peaks (RESONANCE) and under it where it dips; the
 * drawer's cells CUTOFF (HIGH PASS, LOW PASS) | SHAPE (HP RESONANCE over LP RESONANCE, SLOPE beside); its texts whole */
static int gui_filter(const clap_plugin_t *p, const txg_gui_shot_t *xs)
{
    static const char *const NM[2] = { "HIGH PASS", "LOW PASS" };
    const uint32_t ID[5] = { 4u << 8 | 52u, 4u << 8 | 53u, 4u << 8 | 100u, 4u << 8 | 54u, 4u << 8 | 55u };
    const int hp = (int)gui_value(p, ID[0]), lp = (int)gui_value(p, ID[1]), hr = (int)gui_value(p, ID[2]),
              lr = (int)gui_value(p, ID[3]), sl = (int)gui_value(p, ID[4]);
    const float e[2] = { tf_db(20.f * powf(1000.f, (float)hp / 127.f), hp, lp, hr, lr, sl),
                         tf_db(20.f * powf(1000.f, (float)lp / 127.f), hp, lp, hr, lr, sl) };
    float a[6][4], c[5][4];
    int got[6], bad = 0, fit, pass;
    for (pass = 0; pass < 2; pass++) {   /* (the card in the strip, then the drawer open) */
        int o = pass ? 0 : 3;
        if (pass && !gui_hit(p, xs, W_FXOPEN, 2)) return 5;
        xs->tick(p);
        for (int i = 0; i < 3; i++) got[o + i] = xs->find(p, W_FPEAK, o + i, a[o + i]);
        if (!got[o + 2]) { fprintf(stderr, "gui filter: no 0 dB line on the %s\n", pass ? "drawer's graph" : "card"); bad = 1; continue; }
        for (int j = 0; j < 2; j++) {
            int on = j ? lp < 127 : hp > 0;
            float cy, ly = a[o + 2][1];
            if (!on) continue;
            if (!got[o + j]) { fprintf(stderr, "gui filter: no %s peak on the %s\n", NM[j], pass ? "drawer's graph" : "card"); bad = 1; continue; }
            cy = a[o + j][1] + a[o + j][3] * 0.5f;
            if ((e[j] > 1.f && cy > ly - 0.25f) || (e[j] < -1.f && cy < ly + 0.25f)) {
                fprintf(stderr, "gui filter: the %s's %s at %.1f dB drawn %s the 0 dB line\n", pass ? "drawer" : "card", NM[j],
                        e[j], cy < ly ? "over" : "under");
                bad = 1;
            }
        }
    }
    for (int i = 0; i < 5; i++)
        if (!xs->find(p, W_PARAM, (int)ID[i], c[i])) { fprintf(stderr, "gui filter: no cell %#x in the drawer\n", ID[i]); bad = 1; }
    if (!bad && (c[0][0] + c[0][2] > c[2][0] || c[1][0] + c[1][2] > c[2][0] || fabsf(c[2][0] - c[3][0]) > 0.5f ||
                 c[2][1] + c[2][3] > c[3][1] || c[4][0] < c[2][0] + c[2][2])) {
        fprintf(stderr, "gui filter: the drawer's cells not CUTOFF | HP RES over LP RES, SLOPE beside\n");
        bad = 1;
    }
    fit = xs->fits(p, 5);
    printf("gui filter: HIGH PASS %d (%+.1f dB), LOW PASS %d (%+.1f dB), HP RES %d, LP RES %d, SLOPE %d; both peaks on the card "
           "and the graph %s; texts %s\n", hp, e[0], lp, e[1], hr, lr, sl, bad ? "WRONG" : "right", fit == 1 ? "whole" : "CUT");
    if (fit != 1) { fprintf(stderr, "gui filter: a text does not fit its room\n"); bad = 1; }
    gui_key(p, xs, FRK_ESCAPE);
    return bad;
}
static int role_of(const clap_plugin_t *p, int k)   /* lane k's GROOVE role from its PART and CYCLE (ui.c ui_role) */
{
    int part = (int)gui_value(p, LANE_ID(k, 48)), cyc = (int)gui_value(p, LANE_ID(k, 49));
    return part == 4 ? 0 : cyc ? 4 + cyc : part + 1;
}
/* the tempo key's panel at this size: under the key, inside the window; FOLLOW's OWN and HOST, - + TAP while the own
 * tempo plays; GROOVE: each lane in use as the app published it (its role the one its PART and CYCLE make), the rows
 * shown inside the panel with their role and pulse; every text whole */
static const char *const FOL[4] = { "AUTO", "OWN", "HOST", "CLOCK" };   /* (bridge.h TXP_FOLLOW_*) */
static int gui_tempo(const clap_plugin_t *p, const txg_gui_shot_t *xs, const char *png, int pw, int ph)
{
    float s = fminf((float)pw / 1200.f, (float)ph / 720.f), W = (float)pw / s, H = (float)ph / s, kr[4], pr[4], r[4];
    int t[7], gv[6], bad = 0, k, sel = xs->sel(p), lanes = 0, rows = 0, fit;
    xs->tick(p);
    if (!xs->find(p, W_TKEY, -1, kr) || !gui_hit(p, xs, W_TKEY, -1)) return 5;
    xs->tick(p);
    if (!xs->find(p, W_PICKER, -6, pr) || !xs->tempo(p, t)) { fprintf(stderr, "gui tempo: no panel\n"); return 5; }
    if (pr[0] < 0.f || pr[0] + pr[2] > W || pr[1] + pr[3] > H || pr[1] < kr[1] + kr[3] - 8.f) {
        fprintf(stderr, "gui tempo: the panel (%.0f %.0f %.0f x %.0f) not under its key inside the window\n", pr[0], pr[1], pr[2], pr[3]);
        bad = 1;
    }
    for (int i = 0; i < 2; i++)
        if (!xs->find(p, W_FOLLOW, i, r) || r[0] < pr[0] || r[0] + r[2] > pr[0] + pr[2]) { fprintf(stderr, "gui tempo: no FOLLOW %d\n", i); bad = 1; }
    if (!t[4] && (!xs->find(p, W_TSTEP, -1, r) || !xs->find(p, W_TSTEP, 1, r) || !xs->find(p, W_TAP, -1, r))) {
        fprintf(stderr, "gui tempo: the own tempo plays and no - + TAP\n");
        bad = 1;
    }
    if (t[4] && (xs->find(p, W_TSTEP, 1, r) || xs->find(p, W_TAP, -1, r))) { fprintf(stderr, "gui tempo: + or TAP live while the host leads\n"); bad = 1; }
    if (t[4] != ((t[3] == 0 || t[3] == 2) && t[2] > 0) || (t[4] && t[0] != t[2]) || (!t[4] && t[0] != t[1])) {   /* (FOLLOW
                                          * AUTO or HOST: the host's leads when it gives one) */
        fprintf(stderr, "gui tempo: playing %d, own %d, host %d, FOLLOW %d, synced %d: not as FOLLOW says\n", t[0], t[1], t[2], t[3], t[4]);
        bad = 1;
    }
    for (k = 0; k < 16; k++) {
        if (!xs->groove(p, k, gv)) continue;
        lanes++;
        if (gv[0] != role_of(p, k) || gv[4] > 32) {
            fprintf(stderr, "gui tempo: lane %d's GROOVE role %d, its PART and CYCLE make %d\n", k + 1, gv[0], role_of(p, k));
            bad = 1;
        }
        if (k != sel && xs->find(p, W_GROLE, k, r)) {   /* (the selected lane's: its drawer's found first) */
            float q[4];
            rows++;
            if (r[0] < pr[0] || r[0] + r[2] > pr[0] + pr[2] || r[1] < pr[1] || r[1] + r[3] > pr[1] + pr[3] ||
                !xs->find(p, W_GPULSE, k, q) || q[0] + q[2] > pr[0] + pr[2] || q[1] + q[3] > pr[1] + pr[3]) {
                fprintf(stderr, "gui tempo: lane %d's row not inside the panel with its role and pulse\n", k + 1);
                bad = 1;
            }
        }
    }
    if (!lanes) { fprintf(stderr, "gui tempo: no lane's GROOVE published\n"); bad = 1; }
    fit = xs->fits(p, 5);
    printf("gui tempo: playing %d.%d BPM, own %d.%d, host %s%d.%d, FOLLOW %s, %s; panel %.0f x %.0f; GROOVE %d lanes as the "
           "app has them, %d rows; texts %s\n", t[0] / 10, t[0] % 10, t[1] / 10, t[1] % 10, t[2] ? "" : "none ", t[2] / 10,
           t[2] % 10, FOL[t[3] & 3], t[4] ? "synced" : "not synced", pr[2], pr[3], lanes, rows, fit == 1 ? "whole" : "CUT");
    if (fit != 1) { fprintf(stderr, "gui tempo: a text does not fit its room\n"); bad = 1; }
    if (png) bad |= gui_png(p, xs, png, "tempo") != 0;
    gui_key(p, xs, FRK_ESCAPE);
    xs->tick(p);
    if (xs->find(p, W_PICKER, -6, r)) { fprintf(stderr, "gui tempo: the panel stayed after ESC\n"); bad = 1; }
    return bad;
}
/* the tempo key's panel used: OWN (the own tempo plays, - + move it), HOST again (the host's plays when it sends one);
 * a lane's GROOVE role stepped in the panel and in the drawer: its PART and CYCLE as the FM-1's GROOVE page sets them,
 * the app's groove follows */
static int gui_test_tempo(const clap_plugin_t *p, const txg_gui_shot_t *xs)
{
    int t0[7], t1[7], t2[7], t3[7], g0[6], g1[6], bad = 0, k, sel = xs->sel(p), d;
    float r[4];
    if (!gui_hit(p, xs, W_TKEY, -1)) return 5;
    xs->tempo(p, t0);
    if (!gui_hit(p, xs, W_FOLLOW, 0)) return 5;
    xs->tempo(p, t1);
    {   /* the transport beside TAP (OWN: the own's, as the FM-1's TEMPO page): a click starts or stops it, again back */
        int ta[7], tb[7];
        if (!gui_hit(p, xs, W_TRUN, -1)) return 5;
        gui_wait(); gui_flush(p); xs->tick(p);
        xs->tempo(p, ta);
        if (!gui_hit(p, xs, W_TRUN, -1)) return 5;
        gui_wait(); gui_flush(p); xs->tick(p);
        xs->tempo(p, tb);
        printf("gui tempo: the transport %s -> %s -> %s\n", t1[6] ? "RUN" : "STOP", ta[6] ? "RUN" : "STOP", tb[6] ? "RUN" : "STOP");
        if (ta[6] == t1[6] || tb[6] != t1[6]) { fprintf(stderr, "gui tempo: the transport key did not start and stop it\n"); bad = 1; }
    }
    if (!gui_hit(p, xs, W_TSTEP, 1)) return 5;
    xs->tempo(p, t2);
    if (!gui_hit(p, xs, W_FOLLOW, 1)) return 5;
    xs->tempo(p, t3);
    printf("gui tempo: FOLLOW %s %d -> OWN %d, + %d -> HOST %d (%s)\n", FOL[t0[3] & 3], t0[0], t1[0], t2[0], t3[0],
           t3[4] ? "synced" : "not synced");
    if (t1[3] != 1 || t1[4] || t1[0] != t1[1]) { fprintf(stderr, "gui tempo: OWN did not give the own tempo\n"); bad = 1; }
    if (t2[0] != (t1[0] + 10 > 2400 ? 2400 : t1[0] + 10)) { fprintf(stderr, "gui tempo: + did not move the own tempo\n"); bad = 1; }
    if (t3[3] != 2 || t3[4] != (t3[2] > 0) || t3[0] != (t3[4] ? t3[2] : t2[0])) { fprintf(stderr, "gui tempo: HOST again\n"); bad = 1; }
    for (k = 0; k < 16; k++) if (k != sel && xs->groove(p, k, g0) && xs->find(p, W_GROLE, k, r)) break;
    if (k == 16) { fprintf(stderr, "gui tempo: no lane's role in the panel\n"); return 5; }
    d = g0[0] < 12 ? 1 : -1;
    gui_click(p, xs, d > 0 ? r[0] + r[2] - 9.f : r[0] + 9.f, r[1] + r[3] * 0.5f, 0);
    gui_wait(); gui_flush(p); xs->tick(p);
    xs->groove(p, k, g1);
    printf("gui GROOVE: lane %d's role %d -> %d (PART %g, CYCLE %g; %d slots over %d beats)\n", k + 1, g0[0], g1[0],
           gui_value(p, LANE_ID(k, 48)), gui_value(p, LANE_ID(k, 49)), g1[4], g1[3]);
    if (g1[0] != g0[0] + d || role_of(p, k) != g1[0]) { fprintf(stderr, "gui GROOVE: the panel's role stepper\n"); bad = 1; }
    gui_key(p, xs, FRK_ESCAPE);
    if (sel >= 0 && xs->groove(p, sel, g0) && xs->find(p, W_GROLE, sel, r)) {   /* the drawer's */
        d = g0[0] < 12 ? 1 : -1;
        gui_click(p, xs, d > 0 ? r[0] + r[2] - 9.f : r[0] + 9.f, r[1] + r[3] * 0.5f, 0);
        gui_wait(); gui_flush(p); xs->tick(p);
        xs->groove(p, sel, g1);
        printf("gui GROOVE: the drawer's, lane %d's role %d -> %d\n", sel + 1, g0[0], g1[0]);
        if (g1[0] != g0[0] + d || role_of(p, sel) != g1[0]) { fprintf(stderr, "gui GROOVE: the drawer's role stepper\n"); bad = 1; }
    } else { fprintf(stderr, "gui GROOVE: no role stepper in the drawer\n"); bad = 1; }
    return bad;
}
static int gui_shot(const clap_plugin_t *p, const char *png, int pw, int ph, int test)
{
    const txg_gui_shot_t *xs = p->get_extension(p, TXG_EXT_GUI_SHOT);
    const uint32_t *px;
    int w, h, bad = 0;
    uint32_t i, ncol = 0, ink = 0;
    static uint8_t seen[1u << 21];       /* (24-bit colours, a bit each) */
    if (!xs || !xs->headless(p, pw, ph)) { fprintf(stderr, "gui: no headless window\n"); return 5; }
    xs->tick(p);
    if (!xs->grab(p, 0, &px, &w, &h)) { fprintf(stderr, "gui: nothing painted\n"); return 5; }
    for (i = 0; i < (uint32_t)(w * h); i++) {
        uint32_t c = px[i] & 0xFFFFFFu;
        if (!(seen[c >> 3] >> (c & 7) & 1)) { seen[c >> 3] |= (uint8_t)(1u << (c & 7)); ncol++; }
        if ((px[i] >> 16 & 255u) > 200u && (px[i] >> 8 & 255u) > 190u && (px[i] & 255u) > 180u) ink++;
    }
    printf("gui %d x %d, %u colours, %u bright pixels\n", w, h, ncol, ink);
    if (png && png_write(png, px, w, h)) return 5;
    if (ncol < 40u || ink < (uint32_t)(w * h) / 400u) { fprintf(stderr, "gui: the window looks empty\n"); return 5; }
    {   /* the MAP at this size: a half circle (one scale both ways: round), its L R FAR YOU inside the place */
        float pl[4], mr[4];
        double sx, sy;
        if (!xs->find(p, W_PLACE, -1, pl) || !xs->find(p, W_MAPR, -1, mr)) { fprintf(stderr, "gui: no place / map\n"); return 5; }
        sx = (double)w / 1200.0; sy = (double)h / 720.0;
        sx = sx < sy ? sx : sy;          /* (the window's scale: canvas pixels a logical pixel, both ways) */
        printf("gui map: radius %.0f px, round (%.0f x %.0f px), in the place %.0f x %.0f\n", mr[3] * sx, mr[2] * sx,
               mr[3] * sx * 2.0, pl[2] * sx, pl[3] * sx);
        if (mr[2] < 2.f * mr[3] - 0.5f || mr[2] > 2.f * mr[3] + 0.5f || mr[3] < 100.f || mr[0] - 20.f < pl[0] ||
            mr[0] + mr[2] + 20.f > pl[0] + pl[2] || mr[1] - 20.f < pl[1] + 46.f || mr[1] + mr[3] + 30.f > pl[1] + pl[3]) {
            fprintf(stderr, "gui: the map is not round inside the place with its labels\n");
            return 5;
        }
    }
    if (test) {                          /* the compressor's meters: live off the render's end (COMP on in the gate's run) */
        int in10 = -900, out10 = -900, gr10 = 0;
        float r[4];
        if (!xs->comp(p, &in10, &out10, &gr10)) return 5;
        printf("gui COMP meters: in %.1f dB, out %.1f dB, gain reduction %.1f dB\n", in10 / 10.0, out10 / 10.0, gr10 / 10.0);
        if (gui_value(p, 4u << 8 | 26u) > 0.5 && (in10 <= -900 || out10 <= -900 || gr10 <= 0)) {
            fprintf(stderr, "gui: the compressor's meters are not fed\n");
            bad = 1;
        }
        if (!xs->find(p, W_CMETER, -1, r)) { fprintf(stderr, "gui: no compressor meter in the strip\n"); bad = 1; }
    }
    if (test) {                          /* M/S's meters and goniometer: fed by the render too */
        int db10[4] = { -900, -900, -900, -900 }, corr = 0;
        uint32_t gb = 0;
        float r[4];
        if (!xs->ms(p, db10, &corr, &gb)) return 5;
        printf("gui M/S meters: L %.1f R %.1f M %.1f S %.1f dB, correlation %+.2f, goniometer block %u\n", db10[0] / 10.0,
               db10[1] / 10.0, db10[2] / 10.0, db10[3] / 10.0, corr / 32767.0, gb);
        if (db10[0] <= -900 || db10[2] <= -900 || !gb) { fprintf(stderr, "gui: the M/S meters are not fed\n"); bad = 1; }
        if (!xs->find(p, W_MSM, 0, r)) { fprintf(stderr, "gui: no M/S meter in the strip\n"); bad = 1; }
    }
    if (gui_top(p, xs, pw, ph)) bad = 1;
    if (gui_topbar(p, xs, pw, ph)) bad = 1;
    if (gui_zones(p, xs, pw, ph)) bad = 1;
    if (gui_tour(p, xs, png, pw, ph)) bad = 1;
    if (gui_mstab(p, xs, png)) bad = 1;
    if (gui_tempo(p, xs, png, pw, ph)) bad = 1;
    if (gui_filter(p, xs)) bad = 1;
    png_shot = png;
    if (png && gui_views(p, xs, png)) return 5;
    if (test) {                          /* the controls do what they say (inactive: each write applied at its flush) */
        float r[4];
        double v0, v1;
        uint32_t m = 0, s = 0, lanes0 = (uint32_t)gui_value(p, 4u << 8 | 81u);
        n_out[0] = n_out[1] = n_out[2] = 0;
        if (!xs->find(p, 3 /* TXG_W_MUTE */, 1, r)) { fprintf(stderr, "gui: no M on lane 2\n"); return 5; }
        gui_click(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0);
        if (!xs->find(p, 4 /* TXG_W_SOLO */, 2, r)) { fprintf(stderr, "gui: no S on lane 3\n"); return 5; }
        gui_click(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0);
        gui_wait(); xs->tick(p);
        xs->masks(p, &m, &s);
        printf("gui mute %#x solo %#x\n", m, s);
        if (!(m & 2u) || s != 4u) { fprintf(stderr, "gui: M / S did not reach the app\n"); bad = 1; }
        if (!xs->find(p, 2 /* TXG_W_VOL */, 0, r)) { fprintf(stderr, "gui: no VOL on lane 1\n"); return 5; }
        gui_click(p, xs, r[0] + 4.f + (r[2] - 8.f) * 0.25f, r[1] + r[3] * 0.5f, 0);
        v1 = gui_value(p, LANE_ID(0, 3));
        printf("gui VOL: lane 1 LEVEL %g (events to the host: %u begin, %u values, %u end)\n", v1, n_out[0], n_out[1], n_out[2]);
        if (v1 < 31.0 || v1 > 33.0 || !n_out[0] || n_out[0] != n_out[2] || !n_out[1]) { fprintf(stderr, "gui: VOL\n"); bad = 1; }
        if (!xs->find(p, 5 /* TXG_W_DOT */, 0, r)) { fprintf(stderr, "gui: no dot for lane 1\n"); return 5; }
        v0 = gui_value(p, LANE_ID(0, 4));
        {
            frg_input e;
            memset(&e, 0, sizeof e);
            e.kind = FRG_DOWN; e.button = FRG_LEFT; e.x = r[0] + r[2] * 0.5f; e.y = r[1] + r[3] * 0.5f;
            xs->input(p, &e);
            e.kind = FRG_MOVE; e.x -= 70.f; e.y -= 30.f;
            xs->input(p, &e);
            e.kind = FRG_UP;
            xs->input(p, &e);
            gui_flush(p); xs->tick(p);
        }
        v1 = gui_value(p, LANE_ID(0, 4));
        printf("gui MAP: lane 1 PAN %g -> %g\n", v0, v1);
        if (!(v1 < v0)) { fprintf(stderr, "gui: the map's drag did not move PAN\n"); bad = 1; }
        if (!xs->find(p, 9 /* TXG_W_LUP */, -1, r)) { fprintf(stderr, "gui: no LANES +\n"); return 5; }
        gui_click(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0);
        v1 = gui_value(p, 4u << 8 | 81u);
        printf("gui LANES %u -> %g\n", lanes0 + 1u, v1 + 1.0);
        if (lanes0 < 15u && v1 != lanes0 + 1.0) { fprintf(stderr, "gui: LANES +\n"); bad = 1; }
        if (gui_test3b(p, xs)) bad = 1;
        if (gui_test5(p, xs)) bad = 1;
        if (gui_test_tempo(p, xs)) bad = 1;
        if (gui_test5b(p, xs)) bad = 1;
        if (gui_test5c_drawer(p, xs)) bad = 1;
        if (gui_test5h_ms(p, xs)) bad = 1;
        if (gui_test_labels(p, xs)) bad = 1;
        if (gui_test5c_preview(p, xs)) bad = 1;
        if (gui_test5c_rows(p, xs)) bad = 1;
        if (gui_test_muteall(p, xs)) bad = 1;
        if (gui_test5f(p, xs)) bad = 1;
        if (gui_test5g(p, xs)) bad = 1;
        if (gui_test_dice(p, xs)) bad = 1;
        if (gui_test_output(p, xs)) bad = 1;
        if (gui_test_save(p, xs)) bad = 1;
        xs->tick(p);                     /* (presets and RANDOM rolls loaded since the S above: they ended the SOLO) */
        xs->masks(p, &m, &s);
        printf("gui solo after the loads %#x\n", s);
        if (s) { fprintf(stderr, "gui: a scene loaded and the SOLO stayed\n"); bad = 1; }
        if (!xs->find(p, 4 /* TXG_W_SOLO */, 2, r)) { fprintf(stderr, "gui: no S on lane 3\n"); return 5; }
        gui_click(p, xs, r[0] + r[2] * 0.5f, r[1] + r[3] * 0.5f, 0);   /* (lane 3 soloed again, for the state) */
        gui_wait(); xs->tick(p);
        xs->masks(p, &m, &s);
        if (s != 4u) { fprintf(stderr, "gui: S did not reach the app\n"); bad = 1; }
        if (xs->find(p, 1 /* TXG_W_ROW */, 2, r)) gui_click(p, xs, r[0] + 30.f, r[1] + r[3] * 0.5f, 0);   /* (lane 3 selected) */
    }
    return bad ? 5 : 0;
}

static const clap_plugin_t *make(const clap_plugin_factory_t *fac)
{
    const clap_plugin_descriptor_t *d = fac->get_plugin_descriptor(fac, 0);
    const clap_plugin_t *p = d ? fac->create_plugin(fac, &HOST, d->id) : 0;
    if (!p || !p->init(p)) { fprintf(stderr, "the plugin did not start\n"); exit(2); }
    return p;
}

int main(int argc, char **argv)
{
    const char *plug, *script, *out;
    double rate = 44100.0;
    uint32_t block = 512, keep = 0, state_check = 0, i, lat, total, nproc = 0, ei = 0, cpu_from = 0, fuzz = 0, inactive = 0;
    const char *state_in = 0, *state_out = 0, *shot = 0;
    int shot_w = 1200, shot_h = 0, gui_test = 0, list = 0, tempo_out = 0, live_out = 0, lfo_out = 0;
    double tp_bpm = 0.0;                 /* (--transport: the host's tempo, playing from frame 0) */
    double tp_a = -1.0, tp_b = -1.0;     /* (--transport-stop: stopped from A to B ms) */
    double tp_na = -1.0, tp_nb = -1.0;   /* (--transport-nobeats: no song position from A to B ms) */
    double fol_ms = -1.0;                /* (--follow-at: FOLLOW set to fol_src at fol_ms) */
    int fol_src = 0;
    int livex = -1;                      /* (--livex: a parameter's live place, as the window draws it) */
    uint32_t set_id[16], np_set = 0, get_id[16], n_get = 0;
    double set_v[16];
    char bin[1024];
    void *so;
    const clap_plugin_entry_t *entry;
    const clap_plugin_factory_t *fac;
    const clap_plugin_t *p;
    const clap_plugin_latency_t *xl;
    float *buf, *l, *r;
    double t_sum = 0, t_max = 0;
    static evl_t evl;
    clap_input_events_t in = { &evl, el_size, el_get };
    clap_output_events_t on = { 0, ol_push };
    if (argc < 4) { fprintf(stderr, "usage: txp_clap_render PLUGIN.clap SCRIPT OUT.wav [--rate HZ] [--block N] [--keep-latency] [--state-check] [--cpu-from MS] [--fuzz SEED] [--inactive] [--state-in FILE] [--state-out FILE]\n"); return 1; }
    plug = argv[1]; script = argv[2]; out = argv[3];
    for (i = 4; i < (uint32_t)argc; i++) {
        if (!strcmp(argv[i], "--rate") && i + 1 < (uint32_t)argc) rate = atof(argv[++i]);
        else if (!strcmp(argv[i], "--block") && i + 1 < (uint32_t)argc) block = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cpu-from") && i + 1 < (uint32_t)argc) cpu_from = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--fuzz") && i + 1 < (uint32_t)argc) fuzz = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--inactive")) inactive = 1;
        else if (!strcmp(argv[i], "--state-in") && i + 1 < (uint32_t)argc) state_in = argv[++i];
        else if (!strcmp(argv[i], "--state-out") && i + 1 < (uint32_t)argc) state_out = argv[++i];
        else if (!strcmp(argv[i], "--shot") && i + 1 < (uint32_t)argc) shot = argv[++i];
        else if (!strcmp(argv[i], "--shot-w") && i + 1 < (uint32_t)argc) shot_w = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--gui-test")) gui_test = 1;
        else if (!strcmp(argv[i], "--keep-latency")) keep = 1;
        else if (!strcmp(argv[i], "--state-check")) state_check = 1;
        else if (!strcmp(argv[i], "--shot-h") && i + 1 < (uint32_t)argc) shot_h = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--list")) list = 1;
        else if (!strcmp(argv[i], "--transport") && i + 1 < (uint32_t)argc) tp_bpm = atof(argv[++i]);
        else if (!strcmp(argv[i], "--tempo")) tempo_out = 1;
        else if (!strcmp(argv[i], "--live")) live_out = 1;
        else if (!strcmp(argv[i], "--lfo")) lfo_out = 1;
        else if (!strcmp(argv[i], "--livex") && i + 1 < (uint32_t)argc) livex = (int)strtol(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--transport-stop") && i + 1 < (uint32_t)argc) { if (sscanf(argv[++i], "%lf:%lf", &tp_a, &tp_b) != 2 || tp_b <= tp_a) tp_a = tp_b = -1.0; }
        else if (!strcmp(argv[i], "--transport-nobeats") && i + 1 < (uint32_t)argc) { if (sscanf(argv[++i], "%lf:%lf", &tp_na, &tp_nb) != 2 || tp_nb <= tp_na) tp_na = tp_nb = -1.0; }
        else if (!strcmp(argv[i], "--follow-at") && i + 1 < (uint32_t)argc) { if (sscanf(argv[++i], "%lf:%d", &fol_ms, &fol_src) != 2) fol_ms = -1.0; }
        else if (!strcmp(argv[i], "--get") && i + 1 < (uint32_t)argc && n_get < 16u) get_id[n_get++] = (uint32_t)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--param") && i + 1 < (uint32_t)argc && np_set < 16u) {
            char *eq = strchr(argv[++i], '=');
            if (eq) { set_id[np_set] = (uint32_t)strtoul(argv[i], 0, 0); set_v[np_set++] = atof(eq + 1); }
        }
    }
    if (block < 1 || block > 8192) block = 512;
    read_script(script);
#ifdef __APPLE__
    {   /* a bundle: Contents/MacOS/<name> */
        const char *s = strrchr(plug, '/'), *nm = s ? s + 1 : plug;
        size_t k = strlen(nm);
        if (k > 5 && !strcmp(nm + k - 5, ".clap")) snprintf(bin, sizeof bin, "%s/Contents/MacOS/%.*s", plug, (int)(k - 5), nm);
        else snprintf(bin, sizeof bin, "%s", plug);
    }
#else
    snprintf(bin, sizeof bin, "%s", plug);
#endif
    if (shot || tempo_out || live_out || lfo_out || fol_ms >= 0.0 || livex >= 0) { /* (the plugin offers its test extension only so; set before
                                          * the load: a Windows DLL's static CRT copies the environment then) */
#ifdef _WIN32
        _putenv_s("TEXTURA_PLUGIN_GUI_SHOT", "1");
#else
        setenv("TEXTURA_PLUGIN_GUI_SHOT", "1", 1);
#endif
        if (shot && (shot_w < 400 || shot_w > 4800)) shot_w = 1200;
    }
    if (!(so = dlopen(bin, RTLD_NOW | RTLD_LOCAL))) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 2; }
    entry = dlsym(so, "clap_entry");
    if (!entry || !entry->init(plug)) { fprintf(stderr, "no clap_entry\n"); return 2; }
    fac = entry->get_factory(CLAP_PLUGIN_FACTORY_ID);
    p = make(fac);
    if (list) {                          /* the host parameters: id, range, module, name */
        const clap_plugin_params_t *xp = p->get_extension(p, CLAP_EXT_PARAMS);
        for (i = 0; i < xp->count(p); i++) {
            clap_param_info_t inf;
            xp->get_info(p, i, &inf);
            printf("%#x\t%g\t%s\t%s\n", inf.id, inf.max_value, inf.module, inf.name);
        }
        p->destroy(p);
        return 0;
    }
    if (state_in) {                      /* a project's state, before anything else */
        const clap_plugin_state_t *xs = p->get_extension(p, CLAP_EXT_STATE);
        mem_t m = {0, 0, 0};
        clap_istream_t is = { &m, is_read };
        FILE *f = fopen(state_in, "rb");
        char tmp[4096];
        size_t k;
        if (!f) { perror(state_in); return 1; }
        while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) { m.b = realloc(m.b, m.n + k); memcpy(m.b + m.n, tmp, k); m.n += k; }
        fclose(f);
        if (!xs || !xs->load(p, &is)) { fprintf(stderr, "state: %s did not load\n", state_in); return 3; }
        free(m.b);
    }
    if (fuzz) {                          /* every automatable parameter at a random value, before the activation (a
                                          * flush on the main thread: as clap-validator's state tests do) */
        const clap_plugin_params_t *xp = p->get_extension(p, CLAP_EXT_PARAMS);
        static clap_event_param_value_t pe[1024];
        uint32_t np = xp->count(p), k = 0, x = fuzz * 2654435761u;
        clap_input_events_t pin = { pe, 0, 0 };
        for (i = 0; i < np && k < 1024u; i++) {
            clap_param_info_t inf;
            xp->get_info(p, i, &inf);
            if (!(inf.flags & CLAP_PARAM_IS_AUTOMATABLE)) continue;
            x = x * 1664525u + 1013904223u;
            memset(&pe[k], 0, sizeof pe[k]);
            pe[k].header.size = sizeof pe[k]; pe[k].header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            pe[k].header.type = CLAP_EVENT_PARAM_VALUE;
            pe[k].param_id = inf.id; pe[k].note_id = -1; pe[k].port_index = -1; pe[k].channel = -1; pe[k].key = -1;
            pe[k].value = floor((double)(x >> 8) / 16777216.0 * (inf.max_value + 1.0));
            k++;
        }
        fz_n = k;
        pin.size = fz_size; pin.get = fz_get;
        xp->flush(p, &pin, &on);
    }
    if (np_set) {                        /* --param ID=V: set before the activation (a flush on the main thread) */
        const clap_plugin_params_t *xp = p->get_extension(p, CLAP_EXT_PARAMS);
        static clap_event_param_value_t pe[16];
        clap_input_events_t pin = { pe, 0, 0 };
        for (i = 0; i < np_set; i++) {
            memset(&pe[i], 0, sizeof pe[i]);
            pe[i].header.size = sizeof pe[i]; pe[i].header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            pe[i].header.type = CLAP_EVENT_PARAM_VALUE;
            pe[i].param_id = set_id[i]; pe[i].note_id = -1; pe[i].port_index = -1; pe[i].channel = -1; pe[i].key = -1;
            pe[i].value = set_v[i];
        }
        fz_n = np_set;
        pin.size = fz_size; pin.get = fz_get;
        xp->flush(p, &pin, &on);
    }
    if (inactive) goto states;           /* (--inactive: never activated, no render: the state check alone) */
    if (!p->activate(p, rate, 1, block)) { fprintf(stderr, "activate refused at %.0f Hz\n", rate); return 2; }
    p->start_processing(p);
    xl = p->get_extension(p, CLAP_EXT_LATENCY);
    lat = xl ? xl->get(p) : 0;
    total = (uint32_t)ceil(end_ms * rate / 1000.0) + (keep ? 0 : lat);
    buf = calloc((size_t)total + block, 8);
    l = calloc(block, 4); r = calloc(block, 4);
    for (uint32_t at = 0; at < total; at += block) {
        uint32_t n = total - at < block ? total - at : block;
        clap_process_t pr;
        clap_audio_buffer_t ob;
        float *ch[2] = { l, r };
        double t0;
        evl.n = 0;
        /* an event at T ms: the host frame ceil(T x rate / 1000), the first whose time is T ms or later */
        while (ei < nev && evl.n < 512u) {
            uint32_t h = (uint32_t)ceil((double)ev[ei].t * rate / 1000.0 - 1e-9);
            evu_t *u;
            if (h >= at + n) break;
            u = &evl.e[evl.n++];
            memset(u, 0, sizeof *u);
            if (ev[ei].param) {          /* (a host's automation: the parameter's value) */
                clap_event_param_value_t *e = &u->p;
                e->header.size = sizeof *e; e->header.space_id = CLAP_CORE_EVENT_SPACE_ID; e->header.type = CLAP_EVENT_PARAM_VALUE;
                e->header.time = h < at ? 0 : h - at;
                e->param_id = ev[ei].pid; e->note_id = -1; e->port_index = -1; e->channel = -1; e->key = -1; e->value = ev[ei].pv;
            } else {
                clap_event_midi_t *e = &u->m;
                e->header.size = sizeof *e; e->header.space_id = CLAP_CORE_EVENT_SPACE_ID; e->header.type = CLAP_EVENT_MIDI;
                e->header.time = h < at ? 0 : h - at;
                e->data[0] = ev[ei].st; e->data[1] = ev[ei].d1; e->data[2] = ev[ei].d2;
            }
            ei++;
        }
        memset(&ob, 0, sizeof ob);
        ob.data32 = ch; ob.channel_count = 2;
        memset(&pr, 0, sizeof pr);
        pr.steady_time = at; pr.frames_count = n;
        pr.audio_outputs = &ob; pr.audio_outputs_count = 1;
        pr.in_events = &in; pr.out_events = &on;
        if (fol_ms >= 0.0 && (double)at * 1000.0 / rate >= fol_ms) {   /* --follow-at: FOLLOW, as the panel sets it */
            const txg_gui_shot_t *xs = p->get_extension(p, TXG_EXT_GUI_SHOT);
            if (!xs || !xs->follow || !xs->follow(p, fol_src)) { fprintf(stderr, "--follow-at: no test extension\n"); return 2; }
            fol_ms = -1.0;
        }
        if (tp_bpm > 0.0) {              /* a host's transport: playing, tempo, the beat at this block's first frame */
            static clap_event_transport_t tr;
            double ms = (double)at * 1000.0 / rate, pos = (double)at;
            int stop = tp_a >= 0.0 && ms >= tp_a && ms < tp_b, nob = tp_na >= 0.0 && ms >= tp_na && ms < tp_nb;
            if (tp_a >= 0.0 && ms >= tp_a) pos = stop ? tp_a * rate / 1000.0 : (double)at - (tp_b - tp_a) * rate / 1000.0;
            memset(&tr, 0, sizeof tr);
            tr.header.size = sizeof tr; tr.header.space_id = CLAP_CORE_EVENT_SPACE_ID; tr.header.type = CLAP_EVENT_TRANSPORT;
            tr.flags = CLAP_TRANSPORT_HAS_TEMPO | (nob ? 0u : CLAP_TRANSPORT_HAS_BEATS_TIMELINE) | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE |
                       CLAP_TRANSPORT_HAS_TIME_SIGNATURE | (stop ? 0u : CLAP_TRANSPORT_IS_PLAYING);
            tr.tempo = tp_bpm;
            tr.song_pos_beats = (clap_beattime)llround(pos / rate * tp_bpm / 60.0 * (double)CLAP_BEATTIME_FACTOR);
            tr.song_pos_seconds = (clap_sectime)llround(pos / rate * (double)CLAP_SECTIME_FACTOR);
            tr.tsig_num = 4; tr.tsig_denom = 4;
            pr.transport = &tr;
        }
        t0 = now_us();
        if (p->process(p, &pr) == CLAP_PROCESS_ERROR) { fprintf(stderr, "process error\n"); return 2; }
        t0 = now_us() - t0;
        if ((double)at >= cpu_from * rate / 1000.0) { t_sum += t0; if (t0 > t_max) t_max = t0; nproc++; }
        for (i = 0; i < n; i++) { buf[2u * (at + i)] = l[i]; buf[2u * (at + i) + 1u] = r[i]; }
    }
    p->stop_processing(p);
    p->deactivate(p);
    wav_write(out, buf + (keep ? 0 : 2u * lat), total - (keep ? 0 : lat), (uint32_t)rate);
    {
        double dur = block * 1e6 / rate;
        printf("latency %u frames\n", lat);
        printf("cpu %u calls of %u frames at %.0f Hz: average %.1f us (%.2f%%), worst %.1f us (%.2f%%)\n", nproc, block,
               rate, t_sum / (nproc ? nproc : 1), 100.0 * t_sum / (nproc ? nproc : 1) / dur, t_max, 100.0 * t_max / dur);
    }
states:
    if (shot) {
        int rc = gui_shot(p, shot, shot_w, shot_h > 0 ? shot_h : shot_w * 3 / 5, gui_test);
        if (!rc && gui_test) {           /* the window's writes in the saved state: the solo, the selected lane */
            const clap_plugin_state_t *xs = p->get_extension(p, CLAP_EXT_STATE);
            mem_t m = {0, 0, 0};
            clap_ostream_t os = { &m, os_write };
            if (!xs || !xs->save(p, &os)) { fprintf(stderr, "gui: state save failed\n"); return 5; }
            m.b = realloc(m.b, m.n + 1); m.b[m.n] = 0;
            printf("gui state: solo %s, sel %s, view %s, colour %s, keys %s, user U01 .. U16 %s\n", strstr(m.b, "\"solo\":\"4\"") ? "saved" : "MISSING",
                   strstr(m.b, "\"sel\":\"2\"") ? "saved" : "MISSING", strstr(m.b, "\"view\":\"1\"") ? "saved" : "MISSING",
                   strstr(m.b, ":6;") ? "saved" : "MISSING", strstr(m.b, "\"keys\":\"1\"") ? "saved" : "MISSING",
                   strstr(m.b, "\"umask\":\"65535\"") ? "saved" : "MISSING");
            if (!strstr(m.b, "\"solo\":\"4\"") || !strstr(m.b, "\"sel\":\"2\"") || !strstr(m.b, "\"view\":\"1\"") ||
                !strstr(m.b, ":6;") || !strstr(m.b, "\"keys\":\"1\"") || !strstr(m.b, "\"umask\":\"65535\""))
                rc = 5;
            free(m.b);
        }
        if (rc) { p->destroy(p); return rc; }
        printf("gui ok\n");
    }
    if (tempo_out) {                     /* --tempo: the tempo as the app has it at the end */
        const txg_gui_shot_t *xs = p->get_extension(p, TXG_EXT_GUI_SHOT);
        int t[7];
        if (!xs || !xs->headless(p, 1200, 720) || !xs->tempo(p, t)) { fprintf(stderr, "tempo: not published\n"); return 5; }
        printf("tempo %d own %d host %d follow %d synced %d lit %d run %d\n", t[0], t[1], t[2], t[3], t[4], t[5], t[6]);
    }
    if (live_out) {                      /* --live: the lanes' values as the modulation has them, as the app has them */
        const txg_gui_shot_t *xs = p->get_extension(p, TXG_EXT_GUI_SHOT);
        int v[5], k;
        if (!xs || !xs->headless(p, 1200, 720)) { fprintf(stderr, "live: not published\n"); return 5; }
        for (k = 0; k < 16; k++)
            if (xs->live(p, k, v)) printf("live %d mod %d level %d many %d active %d pan %d\n", k, v[0], v[1], v[2], v[3], v[4]);
    }
    if (lfo_out) {                       /* --lfo: the LFOs' values as the app has them */
        const txg_gui_shot_t *xs = p->get_extension(p, TXG_EXT_GUI_SHOT);
        int v[8];
        if (!xs || !xs->headless(p, 1200, 720) || !xs->lfo(p, v)) { fprintf(stderr, "lfo: not published\n"); return 5; }
        printf("lfo %d %d %d %d %d %d %d %d\n", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
    }
    if (livex >= 0) {                    /* --livex ID: its live place, as the window draws it now */
        const txg_gui_shot_t *xs = p->get_extension(p, TXG_EXT_GUI_SHOT);
        float f;
        if (!xs || !xs->headless(p, 1200, 720) || !xs->tick) { fprintf(stderr, "livex: no window\n"); return 5; }
        xs->tick(p);
        if (xs->livex(p, (uint32_t)livex, &f)) printf("livex %#x %.4f\n", (unsigned)livex, f);
        else printf("livex %#x none\n", (unsigned)livex);
    }
    for (i = 0; i < n_get; i++) printf("param %#x = %g\n", get_id[i], gui_value(p, get_id[i]));   /* --get ID: a value at the end */
    if (state_out) {
        const clap_plugin_state_t *xs = p->get_extension(p, CLAP_EXT_STATE);
        mem_t m = {0, 0, 0};
        clap_ostream_t os = { &m, os_write };
        FILE *f;
        if (!xs || !xs->save(p, &os) || !(f = fopen(state_out, "wb"))) { fprintf(stderr, "state: save failed\n"); return 3; }
        fwrite(m.b, 1, m.n, f);
        fclose(f);
        free(m.b);
    }
    if (state_check) {
        const clap_plugin_state_t *xs = p->get_extension(p, CLAP_EXT_STATE);
        const clap_plugin_params_t *xp = p->get_extension(p, CLAP_EXT_PARAMS);
        mem_t m = {0, 0, 0}, m2 = {0, 0, 0};
        clap_ostream_t os = { &m, os_write }, os2 = { &m2, os_write };
        clap_istream_t is = { &m, is_read };
        const clap_plugin_t *q;
        uint32_t np, bad = 0, same;
        if (!xs || !xp || !xs->save(p, &os)) { fprintf(stderr, "state: save failed\n"); return 3; }
        q = make(fac);
        if (!xs->load(q, &is)) { fprintf(stderr, "state: load failed\n"); return 3; }
        if (!xs->save(q, &os2)) { fprintf(stderr, "state: second save failed\n"); return 3; }
        same = m.n == m2.n && !memcmp(m.b, m2.b, m.n);
        if (!same) {                     /* (both kept beside the output, to compare) */
            char sp[1100];
            FILE *f;
            snprintf(sp, sizeof sp, "%s.state1", out);
            if ((f = fopen(sp, "wb"))) { fwrite(m.b, 1, m.n, f); fclose(f); }
            snprintf(sp, sizeof sp, "%s.state2", out);
            if ((f = fopen(sp, "wb"))) { fwrite(m2.b, 1, m2.n, f); fclose(f); }
        }
        np = xp->count(p);
        for (i = 0; i < np; i++) {
            clap_param_info_t inf;
            double a = 0, b = 0;
            xp->get_info(p, i, &inf);
            xp->get_value(p, inf.id, &a);
            xp->get_value(q, inf.id, &b);
            if (a == b) continue;
            if (bad < 10) fprintf(stderr, "state: %s %g -> %g\n", inf.name, a, b);
            bad++;
        }
        printf("state %zu bytes, saved again %s, %u parameters, %u differ\n", m.n, same ? "the same" : "DIFFERENT", np, bad);
        q->destroy(q);
        free(m.b); free(m2.b);
        if (bad || !same) { p->destroy(p); return bad ? 3 : 4; }   /* (4: the values the same, the saved text not) */
    }
    p->destroy(p);
    entry->deinit();
    return 0;
}
