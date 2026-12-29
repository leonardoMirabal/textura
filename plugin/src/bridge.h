/* SPDX-License-Identifier: GPL-3.0-only */
/* The desktop plugin's bridge (from Frodhes' plugin/src/bridge.h).
 *
 * Two layers:
 *   the slot     one copy of the app (firmware/src/textura.c over web/web_hal.c) compiled into its own object
 *                (plugin/src/engine_unit.c with TXP_SLOT = 0 .. TXP_SLOTS - 1, plugin/cmake/slots.cmake). Everything
 *                in it is static except its table, txp_slot_<N> (txp_slot_api_t below): independent apps in one binary,
 *                no runtime file copies. Every slot is the HQ build (lanes.c LN_HQ: no CPU limit, nothing thinned).
 *                The per-slot glue (time, queue, FIFO, state, the host's parameters) is slot_bridge.h.
 *   the instance a plugin instance (plugin/src/bridge.c): it holds one slot, maps the host's frames and events onto the
 *                app's frames, resamples for other rates and hands out float.
 *
 * Time. The app runs on host milliseconds: each step is one, and every 256 frames owed app_audio(256) renders a block
 * into the slot's FIFO. Two ways to place the events:
 *   exact  (the plugin's own) each event carries the app frame it is for, in 1/256 frame (putx). A step hands the
 *          app only the events for the next block to render, runs one pass of app_main() (a coroutine) up to its next
 *          platform_poll(), then renders what is owed: an event acts from the start of the block that holds its frame
 *          (as every event does on the FM-1: the lanes take their queue at each block's start).
 *   ms     (the host build's, tests/host.c: the test mode) each event carries the host millisecond it is due at
 *          (put); a step: ms + 1, the events due into the app's MIDI ring / applied, the audio owed, then the
 *          app_main() pass. A 44.1 kHz render of a MIDI script is the host build's render of the same script, sample
 *          for sample (tools/plugin_gate.py).
 *
 * Threads (CLAP's): boot / reuse / state reads on the main thread; put / step / read on the audio thread; drain and
 * settle on the main thread only while the instance is not processing. Never both at once for one slot (the instance
 * owns its slot). */
#ifndef TEXTURA_PLUGIN_BRIDGE_H
#define TEXTURA_PLUGIN_BRIDGE_H
#include <stdint.h>

#define TXP_SLOTS 16u                    /* the slots: the instances that can play at once */
#define TXP_FS 44100u                    /* the app's rate: always */
#define TXP_NPARAM_MAX 1024u             /* the host's parameters (slot_bridge.h sb_params: about 480 with 16 lanes) */
#define TXP_STATE_MAX 81920              /* the state's JSON text (slot_bridge.h): the scene, the settings and the user
                                          * scenes U01 .. U16 (each one's record in hex, 4 kB) */
#define TXP_ID_OWN0 0x10000u             /* the plugin's own parameters: not the app's ids (those are < 0x1C00) */
#define TXP_ID_PRESET (TXP_ID_OWN0 + 0u) /* PRESET: F001 .. F100 (a program change on channel 1) */
#define TXP_ID_KEYS (TXP_ID_OWN0 + 1u)   /* KEYS: what SELECTED CH's notes F3 .. G5 do: 0 PLAY (they play the selected
                                          * lane, as sent: the default), 1 FM-1 KEYS (the FM-1's keys in LANDSCAPE mode)
                                          * (slot_bridge.h sb_keys) */
#define TXP_LAT_MS 10u                   /* the ms test mode's pre-roll (bridge.c) */

enum { TXP_EV_MIDI = 1, TXP_EV_PARAM, TXP_EV_RESET, TXP_EV_RELEASE,
       TXP_EV_MUTE,                      /* the window's M: lane a muted (v 1) or not (the app's own mute: scape.c) */
       TXP_EV_SOLO,                      /* the window's S: the lanes soloed, v a mask (the plugin's own: slot_bridge.h) */
       TXP_EV_SOUND,                     /* the sound browser: lane a gets family v >> 4's sound v & 15 (the FM-1
                                          * browser's sc_sound_set); v | TXP_SND_KEEP: kept (the scene is edited) */
       TXP_EV_LOAD,                      /* the presets browser: v a scene (0 .. 115: F001 .. U16) or TXP_LOAD_LS +
                                          * a landscape; a 1: with its effects (the FM-1's EDIT again on the one loaded) */
       TXP_EV_SEL,                       /* the selected lane: a (the app's own: SELECTED CH's notes, the keys) */
       TXP_EV_REC,                       /* every lane and the transport stopped / started (the FM-1's REC) */
       TXP_EV_UNDO,                      /* the last load or sound kept undone; again: redone (the FM-1's SAVE held) */
       TXP_EV_NAME,                      /* a user scene's name for TXP_EV_SAVE: its characters a .. a + 3 in v, low
                                          * byte first */
       TXP_EV_SAVE,                      /* the scene that plays saved into user scene a (0 .. 15: U01 .. U16) */
       TXP_EV_TEMPO,                     /* the app's own tempo: v BPM x 10 (the host's leads when it gives one) */
       TXP_EV_LANERUN,                   /* the window's lane STOP / PLAY: lane a stopped (v 0) or played again (v 1), as
                                          * STOP ALL / PLAY ALL do one lane, with the same memory (slot_bridge.h) */
       TXP_EV_PREVIEW,                   /* the sound browser's preview on lane a (slot_bridge.h sb_pv_*): v TXP_PV_PLAY
                                          * | family << 4 | sound | HOW MANY << 8 | HOW ACTIVE << 12 (| TXP_PV_FORCE:
                                          * those even on a lane that plays), or TXP_PV_END | family << 4 | sound
                                          * (| TXP_PV_KEEP: that sound kept; | TXP_PV_VALS: and the preview's HOW MANY
                                          * and HOW ACTIVE); the lane as it was before the preview otherwise */
       TXP_EV_DICE,                      /* the window's dice (firmware/src/dice.c): a random engine on lane a (v the
                                          * seed; an empty lane in use: a sound, playing sparse, slot_bridge.h
                                          * sb_dice_empty), or a TXP_DICE_ALL | the groups ticked (dice.c DICE_*):
                                          * RANDOM's roll */
       TXP_EV_SDICE,                     /* the SOUND zone's dice (dice.c dice_lane_snd): lane a's cards rolled, its
                                          * engine and the rest kept (v the seed); UNDO takes it back */
       TXP_EV_MUTEALL,                   /* the window's M header: MUTE ALL on / off (scape.c sc_mute_all, as F#5) */
       TXP_EV_FOLLOW,                    /* the tempo's source: v TXP_FOLLOW_* (slot_bridge.h sb_tempo; saved in the state) */
       TXP_EV_RUN };                     /* the transport (the FM-1's TEMPO page TRANSPORT, tempo.c tempo_transport): v 1
                                          * runs it (bar 1 from here: the groove's pulse, the LFOs' bars; RESTART ON START
                                          * and the ENVs' START fire), 0 stops it; the lanes play on either way. Ignored
                                          * while another source leads (txp_snap_t tsrc not OWN: the host's transport or
                                          * a MIDI clock's Start / Stop move it) */
enum { TXP_FOLLOW_AUTO, TXP_FOLLOW_OWN, TXP_FOLLOW_HOST, TXP_FOLLOW_CLOCK };   /* AUTO: never chosen (a state of
                                          * before): the host's tempo leads, else a MIDI clock in, else the app's own;
                                          * OWN: the app's own alone; HOST: the host's when it gives one; CLOCK: a MIDI
                                          * clock in when one comes (the firmware's CLOCK AUTO) */
enum { TXP_TSRC_OWN, TXP_TSRC_HOST, TXP_TSRC_CLOCK };   /* the source that leads now (txp_snap_t tsrc) */
#define TXP_DICE_ALL 0x100
#define TXP_SND_KEEP 0x1000
#define TXP_PV_PLAY 0x1000000
#define TXP_PV_END 0x2000000
#define TXP_PV_FORCE 0x10000
#define TXP_PV_KEEP 0x10000
#define TXP_PV_VALS 0x20000
#define TXP_LOAD_LS 0x100
#define TXP_BEAT_STOP 0xFFFFFFFEu       /* set_beat: the host's transport went from playing to stopped */
#define TXP_LANES 16u                    /* the lanes a slot has (TX_MIX_SLOTS: plugin/cmake/slots.cmake) */
#define TXP_ACT_N 2048u                  /* the activity ring: app blocks (11.9 s), a power of two */

/* a host parameter: the app's id, its range, how its value reads */
typedef struct {
    uint32_t id;                         /* params.c: scope << 8 | index (stable), or TXP_ID_OWN0 + k */
    uint16_t hi;                         /* 0 .. hi, stepped */
    uint8_t scaled;                      /* 1: a lane's card: 0 .. 127 onto the card's range now (as its CC) */
    uint8_t is_enum;                     /* a choice (the host may show a list) */
    char name[32];
    char module[24];
} txp_param_t;

#define TXP_GSLOT_N 32u                  /* a lane's groove slots shown at most (ui.c draw_groove_row's) */
#define TXP_GROLE_N 13u                  /* GROOVE's roles: FREE AUTO PULSE OFFBEAT FILL, 2 .. 9 PER the span */
/* what the window shows of a lane and of the slot (published with the values, txp_snap_t) */
typedef struct {
    uint8_t used;                        /* a sound is set */
    uint8_t mute;                        /* the app's mute (a scene keeps it) */
    uint8_t ch;                          /* its MIDI channel: 0 OFF, 1 .. 16 */
    uint8_t dist;                        /* the card named DIST of its sound (0 .. 7), 0xFF none */
    uint8_t fi, si;                      /* its family and sound (txp_catalog_t), 0xFF none */
    uint8_t eng;                         /* its engine (txp_catalog_t eng), 0xFF none */
    uint8_t run;                         /* it plays (HOW MANY not OFF) */
    uint8_t cnt;                         /* its HOW MANY as it plays now (0: stopped), the preview's own too (which the
                                          * host's value never shows) */
    uint8_t modm;                        /* what the modulation moves now (TXP_MOD_*) */
    uint8_t lpan, ldist;                 /* PAN and DIST as the modulation has them now (0 .. 127) */
    int16_t asrc;                        /* the matrix's ACTIVE source for this lane now: its own HOW ACTIVE, not moved by
                                          * a route, on the engine's ACTIVITY (Q15, 0 stopped; mod.c mod_ext ME_ACT1 + k) */
    uint8_t llevel, lcnt, lact;          /* LEVEL (0 .. 127), HOW MANY (0 .. 6) and HOW ACTIVE (0 OFF, 1 .. 9) as the
                                          * modulation has them now, in their host values: the lane's own (a route on
                                          * ALL LANES with SPREAD: this lane's lag, as the audio gets it, mod.c m_final);
                                          * not moved: the values themselves */
    uint8_t mcnt, mact;                  /* stopped by STOP ALL: the HOW MANY and HOW ACTIVE PLAY ALL brings back
                                          * (0: none remembered) */
    /* its GROOVE's role and pulse as the FM-1's GROOVE LANES page shows them (ui.c ui_role, draw_groove_row): the role
     * (0 FREE, 1 AUTO, 2 PULSE, 3 OFFBEAT, 4 FILL, 5 .. 12 its own cycle of 2 .. 9 pulses: PART and CYCLE in one
     * list), the TYPE's span in beats, the slots over it (gpos 0 .. 255, gw their weight 0 .. 40; gns of them, 0: no
     * pulse; tx_groove_slots) */
    uint8_t grole, gbeats, gns;
    uint8_t gpos[TXP_GSLOT_N], gw[TXP_GSLOT_N];
    char snd[24];                        /* the sound's name ("campfire"), "" none */
    char fam[16];                        /* its family ("Fire") */
    /* its GROOVE as the app plays it (groove.h gr_lane): the part now (AUTO's pick: TX_GRP_*; FREE none), the sound's
     * weight (0: a flow, the groove leaves it .. 3), its place in the span now for the sweep cursor (0 .. 255; -1: no
     * pulse); the slots themselves: tx_groove_slots over the part, the CYCLE and the weight */
    uint8_t gpart, gwl;
    int16_t gcur;
    /* its RATE (rate.c): its own step now (0 .. 24: the user's, or a route's, TXP_MOD_RATE), what it plays at (master x
     * its own: rnum / rden) and whether that is held at /256 or x16 (rcap) */
    uint8_t lrate, rcap;
    uint16_t rnum, rden;
} txp_ui_lane_t;
enum { TXP_MOD_LEVEL = 1, TXP_MOD_PAN = 2, TXP_MOD_COUNT = 4, TXP_MOD_ACTIVE = 8, TXP_MOD_DIST = 16, TXP_MOD_RATE = 32 };
#define TXP_CARD_N 8u                    /* a sound's cards at most (params.c SCD_MAX) */
typedef struct {                         /* a lane's cards (its sound's), for the window's drawer */
    uint8_t n;                           /* how many */
    uint8_t mod;                         /* bit i: card i is moved by the modulation now */
    uint8_t live[TXP_CARD_N];            /* each one as the modulation has it now (0 .. 127, as its host value) */
    uint8_t def[TXP_CARD_N];             /* its sound's own value (0 .. 127: a double-click) */
    char lab[TXP_CARD_N][9];             /* their names ("DIST") */
} txp_ui_cards_t;
#define TXP_LFO_N 8u
#define TXP_EXT_N 5u                     /* txp_ui_snap_t ext: VELOCITY, MOD WHEEL, AFTERTOUCH, CC, RANDOM */
#define TXP_USER_N 16u
#define TXP_GON_STEP 2u                  /* the goniometer's points: every second frame of the last app block */
#define TXP_GON_N (256u / TXP_GON_STEP)
typedef struct {
    uint8_t nlane;                       /* LANES: 1 .. 16 */
    uint8_t edited;                      /* the scene was changed since its load or save */
    uint16_t solo;                       /* the lanes soloed (bit k: lane k + 1; 0 none) */
    char preset[24];                     /* the scene loaded last ("F003 GARDEN RAIN"), "" none */
    uint8_t scene;                       /* its number (0 .. 115), 0xFF none (a landscape: land) */
    uint8_t land;                        /* the landscape (its family) */
    uint8_t fx_yours;                    /* EFFECTS ON LOAD is SMART and the effects were changed since the load */
    uint8_t lfo_on;                      /* the LFOs routed (bit n: LFO n + 1 has a route with a depth) */
    int16_t lfo[TXP_LFO_N];              /* each LFO's value now (Q15, bipolar) */
    char lfo_to[TXP_LFO_N][24];          /* its first route's target ("L1 PAN") */
    uint16_t user;                       /* the user scenes saved (bit n: U01 + n) */
    char uname[TXP_USER_N][13];          /* their names */
    uint8_t sel;                         /* the app's selected lane (scape.c sc.sel) */
    uint8_t any_run;                     /* a lane plays (REC: all stopped) */
    uint8_t mute_all;                    /* MUTE ALL is on (scape.c sc.mute_all, the FM-1's F#5) */
    uint8_t saving;                      /* a user scene being saved */
    uint8_t undo;                        /* an undo is there (a load, or a sound kept) */
    int16_t comp_gr10;                   /* the compressor's gain reduction now, dB x 10 (0: none, or off): its most
                                          * since the last publication */
    int16_t comp_in10, comp_out10;       /* its input (its detector's level) and output levels, their most since the
                                          * last publication, dBFS x 10 (-900: silence, or COMP off) */
    int16_t out_db10;                    /* the output's peak since the last publication, dBFS x 10 (-900: silence) */
    uint32_t gmod[2];                    /* the globals (scope 4, index i < 64) the modulation moves now: bit i */
    uint8_t mrate;                       /* the MASTER RATE's step playing now (0 .. 24: the user's, or a route's) */
    uint8_t lfo_mod;                     /* the LFOs whose RATE or LEVEL the modulation moves now (bit n) */
    uint16_t src_mod[TXP_LFO_N + 4u];    /* the sources' parameters the modulation moves now: LFO 1 .. 8, ENV 1 .. 2,
                                          * FOLLOW 1 .. 2, bit p their parameter p (scope 5 / 6: n x 16 + p) */
    int16_t envf[4];                     /* ENV 1, ENV 2, FOLLOW 1, FOLLOW 2 now (Q15, 0 .. 32767: the matrix's sources) */
    int16_t ext[TXP_EXT_N];              /* VELOCITY (the last note's), MOD WHEEL, AFTERTOUCH, CC (MOD CC's), RANDOM (new
                                          * each note) now (Q15, 0 .. 32767: the matrix's sources 9 .. 12 and 14) */
    /* the M/S (tx_core_ms.h, its meters always kept for the window): L R M S as they leave it, their peaks (held,
     * falling), dBFS x 10 (-900: silence); the correlation (Q15: +32767 mono, 0 wide, under 0 the sides cancel); its
     * values the modulation moves now (bit i: MID SIDE WIDTH MONO); the output's last block, every TXP_GON_STEP-th frame
     * (L, R; Q15), for the goniometer, and the blocks rendered when it was taken (a new one: another count) */
    int16_t ms_db10[4];
    int16_t ms_corr;
    uint8_t ms_mod;
    uint32_t gon_blk;
    int16_t gon[TXP_GON_N][2];
    txp_ui_lane_t lane[TXP_LANES];
    txp_ui_cards_t card[TXP_LANES];
} txp_ui_snap_t;

/* the app's constant tables the window shows (families and sounds, the engines, the factory presets): the same for every
 * slot, from constant tables only (any thread) */
#define TXP_FAM_MAX 10u
#define TXP_SND_MAX 16u                  /* (landscapes.h LS_SND_MAX: a family's sounds at most) */
#define TXP_ENG_MAX 64u
#define TXP_PR_MAX 128u
#define TXP_CAT_MAX 15u
#define TXP_MT_MAX 368u                  /* the matrix's targets at most (mod.c MT_N: 362) */
typedef struct {
    uint8_t nfam;
    struct { char name[16]; uint8_t n; struct { char name[24]; uint8_t eng; } s[TXP_SND_MAX]; } fam[TXP_FAM_MAX];
    uint8_t neng;
    char eng[TXP_ENG_MAX][16];           /* an engine's name ("fire", "stone cloud") */
    uint8_t npr, ncat;
    char pr[TXP_PR_MAX][12];             /* F001 .. : the factory presets' names */
    char cat[TXP_CAT_MAX][16];           /* their categories, cat_at[c] .. cat_at[c + 1] - 1 */
    uint8_t cat_at[TXP_CAT_MAX + 1u];
    struct { uint8_t fi, si, cnt, act, vol, pan, mute; } prl[TXP_PR_MAX][4];   /* a preset's four lanes (fi 0xFF: empty;
                                          * cnt HOW MANY 0 .. 6, act HOW ACTIVE 0 .. 8) */
    /* the modulation matrix's TARGET list (mod.c mod_tgt_*), for the window's links: target T (1 .. nmt - 1) is on
     * lane mt_lane[T] (0 .. 3; lanes 5 .. 16: 6 .. 17, the lane's index + 2), on ALL LANES (4) or a global (5); 0xFF:
     * none (T 0, a retired one); mt_id[T][k] the host
     * parameter it is on lane k (a global: the same id on every k; 0xFFFF none); mt_learn[T]: the target the app's own
     * mod learn picks for that parameter (mod_tgt_of: not an older entry kept for the scenes) */
    uint16_t nmt;
    uint8_t mt_lane[TXP_MT_MAX], mt_learn[TXP_MT_MAX];
    uint16_t mt_id[TXP_MT_MAX][TXP_LANES];
} txp_catalog_t;

/* what the main thread may read of a slot: published by the audio side (a sequence lock) */
typedef struct {
    uint32_t rev;                        /* bumps on every change the app made or took */
    uint16_t own10;                      /* the app's own tempo (BPM x 10): the one OWN plays, kept while another leads */
    int16_t pv[TXP_NPARAM_MAX];          /* the host parameters' values (the table's order) */
    uint8_t scene;                       /* the scene loaded last (scenes.c scn_cur; 0xFF none) */
    uint8_t settled;                     /* no load, glide or engine switch under way */
    uint16_t tempo10;                    /* the app's tempo (BPM x 10) */
    uint16_t host10;                     /* the host's tempo given now (BPM x 10; 0: none) */
    uint8_t follow;                      /* the tempo's source chosen (TXP_FOLLOW_*) */
    uint8_t tsrc;                        /* the one that leads now (TXP_TSRC_*: OWN when the chosen one gives none) */
    uint8_t run;                         /* the transport runs now (tempo.c tm_running: the own, or the host's or a MIDI
                                          * clock's while it leads) */
    txp_ui_snap_t ui;
    /* each host parameter's value as the app shows it now (its page's text: "4.2 kHz", "L12", "1/8", "LFO 2"; a card
     * in its sound's own unit), the table's order; refreshed as the values change (all of them every 32nd time) */
    char ptx[TXP_NPARAM_MAX][16];
} txp_snap_t;

typedef struct {
    uint32_t steps, blocks, q_full, ring_wait, midi, params, state_ok, state_bad, ms;
} txp_stats_t;

typedef struct {
    int (*boot)(void);                   /* main thread: the app started (0 ok) */
    int (*booted)(void);
    void (*reuse)(void);                 /* main thread: as booted again (the last instance's events dropped) */
    int (*put)(int kind, uint32_t at_ms, uint32_t a, int32_t v);    /* ms: due at that millisecond (0: at once) */
    int (*putx)(int kind, uint32_t at_q8, uint32_t a, int32_t v);   /* exact: for that app frame x 256 */
    void (*step)(void);                  /* one millisecond */
    void (*drain)(void);                 /* the queue applied now (no block running) */
    uint32_t (*avail)(void);             /* frames in the FIFO */
    void (*read)(int32_t *lr, uint32_t n);
    uint32_t (*now)(void);               /* the slot's millisecond */
    uint32_t (*room)(void);              /* events that still fit the queue */
    void (*set_exact)(int on);
    uint32_t (*efr)(void), (*efw)(void); /* the FIFO's read and write frames (the app's frames) */
    void (*snapshot)(txp_snap_t *out);
    int (*state_get)(char *buf, int n, int fresh);   /* fresh: the audio side captures it first (processing) */
    int (*state_set)(const char *json);  /* into the mailbox (the next step or drain applies it); -1 unreadable */
    void (*set_tempo)(uint32_t bpm10);   /* the host's tempo (0: none) */
    void (*set_beat)(uint32_t beat_q8);  /* the host's song position at its transport's start or a jump (beats x 256):
                                          * the app's beat set there (while it follows the host); TXP_BEAT_STOP: its
                                          * transport stopped */
    void (*stats)(txp_stats_t *out);
    uint32_t (*params)(txp_param_t *tab, uint32_t max);   /* the host parameters (constant tables only) */
    int (*text)(uint32_t id, int32_t v, char *buf, uint32_t n);   /* v's text (constant tables only); -1: a number */
    void (*settle)(void);                /* main thread, not processing: run until a load is done (audio dropped) */
    /* the lanes' activity, one entry an app block (any thread): the last n blocks (n <= TXP_ACT_N / 2), oldest first,
     * into ev (each lane's engine events in the block, 255 at most) and pk (its peak: 0 silent, 1 .. 255 = -72 .. 0
     * dBFS, before its mute); returns the blocks rendered so far (the newest is that count - 1) */
    uint32_t (*act)(uint8_t (*ev)[TXP_LANES], uint8_t (*pk)[TXP_LANES], uint32_t n);
    void (*catalog)(txp_catalog_t *out); /* the constant tables (any thread) */
} txp_slot_api_t;

#define TXP_SLOT_DECL(n) extern const txp_slot_api_t txp_slot_##n;
TXP_SLOT_DECL(0) TXP_SLOT_DECL(1) TXP_SLOT_DECL(2) TXP_SLOT_DECL(3) TXP_SLOT_DECL(4) TXP_SLOT_DECL(5)
TXP_SLOT_DECL(6) TXP_SLOT_DECL(7) TXP_SLOT_DECL(8) TXP_SLOT_DECL(9) TXP_SLOT_DECL(10) TXP_SLOT_DECL(11)
TXP_SLOT_DECL(12) TXP_SLOT_DECL(13) TXP_SLOT_DECL(14) TXP_SLOT_DECL(15)

/* ---- the instance (bridge.c) */
typedef struct txp_inst txp_inst_t;
const txp_param_t *txp_params(uint32_t *n);   /* the host parameters (the same for every instance) */
int txp_param_index(uint32_t id);             /* its place in the table, -1 none */
int txp_param_text(uint32_t idx, double v, char *out, uint32_t n);
int txp_param_parse(uint32_t idx, const char *text, double *out);
const txp_catalog_t *txp_catalog(void);       /* the app's constant tables (the same for every instance) */
txp_inst_t *txp_inst_new(void);          /* main thread; a slot claimed (none free: the instance stays silent) */
void txp_inst_free(txp_inst_t *in);
int txp_inst_slot(const txp_inst_t *in);
int txp_inst_activate(txp_inst_t *in, double rate);   /* 0 ok; -1 a rate it cannot play */
void txp_inst_deactivate(txp_inst_t *in);
uint32_t txp_inst_latency(const txp_inst_t *in);
void txp_inst_reset(txp_inst_t *in);
void txp_inst_midi(txp_inst_t *in, uint32_t time, uint8_t st, uint8_t d1, uint8_t d2);   /* time: frame in the block */
void txp_inst_param(txp_inst_t *in, uint32_t time, uint32_t id, double value);
void txp_inst_param_now(txp_inst_t *in, uint32_t id, double value);   /* outside processing (a flush): queued */
void txp_inst_event(txp_inst_t *in, uint32_t time, int kind, uint32_t a, int32_t v);   /* TXP_EV_MUTE / SOLO, timed */
void txp_inst_event_now(txp_inst_t *in, int kind, uint32_t a, int32_t v);              /* (outside processing) */
uint32_t txp_inst_act(const txp_inst_t *in, uint8_t (*ev)[TXP_LANES], uint8_t (*pk)[TXP_LANES], uint32_t n);
void txp_inst_drain(txp_inst_t *in);     /* the queue applied (not active: and settled) */
int txp_inst_get(const txp_inst_t *in, uint32_t id, double *value);
int txp_inst_snap(const txp_inst_t *in, txp_snap_t *out);
int txp_inst_state_get(const txp_inst_t *in, char *buf, int n);
int txp_inst_state_set(txp_inst_t *in, const char *json);
uint32_t txp_inst_rev(const txp_inst_t *in);
void txp_inst_stats(const txp_inst_t *in, txp_stats_t *st, uint32_t *late);
void txp_inst_render(txp_inst_t *in, float *l, float *r, uint32_t n, uint32_t tempo_bpm10);
/* the host's transport at the block's start (playing, its song position in beats; beats < 0: none): its start and its
 * jumps (a loop, a locate) set the app's beat there, so GROOVE's pulse and the LFOs' bars sit on the host's beats */
void txp_inst_transport(txp_inst_t *in, int playing, double beats, double bpm, uint32_t frames, double rate);
#endif
