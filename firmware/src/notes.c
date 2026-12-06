/* SPDX-License-Identifier: GPL-3.0-only */
/* The keys and their LEDs. The FM-1 has 27 keys, F3 .. G5 (key k = MIDI 53 + k). Two modes, SEL switches:
 *
 *   LANDSCAPE  as the audition player's lane mode:
 *                the black keys      by their groups (3, 2, 3, 2, 1): group n selects lane n, shown on LANDSCAPE (ui.c
 *                                    ui_lane_focus); held NT_HOLD_MS (as PLAY's hold) it also mutes the lane, or
 *                                    unmutes it (scape.c sc_mute: the lane plays on, only its output is gated, so it
 *                                    comes back at once); F#5 (the last) tapped: MUTE ALL on / off on the press (scape.c
 *                                    sc_mute_all: every lane gated as by its own mute, each lane's own mute kept under
 *                                    it; no hold), its LED lit while on. The sounds are picked in the sound browser
 *                                    (SEQ, ui.c), not by a key;
 *                F3 .. E4 (7 white)  HOW MANY of the selected lane: off, 1, 2, 4, 10, 19, 32 (each sounds the same more);
 *                F4 .. G5 (9 white)  HOW ACTIVE: rare .. busy (steps 1 .. 14, G5 the 14th).
 *              No key changes the landscape (ALGORITHM does, on its page).
 *              LEDs: a lane's black keys blink while it plays (1.6 s rare .. 0.12 s busy), glow steadily while it
 *              plays muted (its own mute or MUTE ALL), and glow when it is selected but stopped; F#5 lit while MUTE ALL
 *              is on; the white keys show the selected lane's two bars.
 *   PLAY       the keys play the selected lane, pitched (OCT- / OCT+ the octave), through SCALE; the LEDs all lit (a
 *              light to play by; with a SCALE on, its keys only, the others dark), a held key dim.
 * SEL tapped switches the mode; held, the keys and OCT work in the other mode while it is held (ui.c ui_sel): in PLAY,
 * SEL held + a black key selects that lane (OCT the previous / next one) and the keys play it again once SEL is let go.
 *
 * SCALE (GLO: SCALE, K1 MODE K2 SCALE K3 ROOT K4 TRANSP; settings), as Frodhes' (tempo.c, its SCALE page; Felucca's
 * masks): MODE OFF (the default: as played), SNAP (every key plays: one out of the scale plays the scale's nearest note
 * over ROOT, a tie going down), DEGREE (the white keys walk the scale from C4 = its root, the black keys are silent);
 * TRANSP +-24 semitones. MODE and TRANSP act on the FM-1's own keys: MIDI notes play as sent (Frodhes' rule). The keys'
 * lights: those whose own note (TRANSP applied) is in the scale, SNAP and DEGREE alike (Frodhes' DISPLAY LEDS SCALE).
 * Pitch only: the lane's sound is its own.
 *
 * MIDI notes (nt_midi): on SELECTED CH (MIDI IN: ALGORITHM; default 1) the selected lane, as before; on a lane's own
 * MIDI CH (MIDI IN: K1..K4; default lane n on channel n, the channel its CCs come on: params.c) that lane; two lanes on
 * one channel both; SELECTED CH wins over a lane on the same channel (OFF: none). A note held keeps where it went, so
 * its note off finds it whatever changed since.
 *
 * Main loop only. */

#define NT_VEL 100u                             /* the keys' velocity (keyvel.c later) */
#define NT_SPAN TX_NKEYS                        /* F3 .. G5 */
#define NT_HOLD_MS 600u                         /* a black key held this long: its lane muted / unmuted (ui.c TAP_HOLD_MS's) */
#define NT_ALL 0xFEu                            /* (NT_GROUP: MUTE ALL) */
static const uint8_t NT_GROUP[11] = {0, 0, 0, 1, 1, 2, 2, 2, 3, 3, NT_ALL};   /* the n-th black key's lane (F#5: MUTE ALL) */
static void ui_lane_focus(uint32_t k);          /* (ui.c) */
static void ui_lane_mute(uint32_t k);
static void ui_mute_all(void);

enum { NT_LANDSCAPE, NT_PLAY };
static struct {
    uint8_t mode;
    int8_t oct;                                 /* PLAY: -2 .. +2 */
    uint32_t down;                              /* the keys as last seen */
    uint8_t note[TX_NKEYS], lane[TX_NKEYS];     /* PLAY: what each held key sounds */
    uint32_t playing;                           /* PLAY: keys with a note on */
    uint8_t hold_k;                             /* LANDSCAPE: the black key held, for its mute (NT_SPAN: none) */
    uint8_t sel_down, sel_used;                 /* SEL held (ui.c ui_sel); a key, a button used meanwhile */
    uint32_t hold_t;
} nt = {.hold_k = NT_SPAN};

static int nt_black(uint32_t k) { return 0x54Au >> (TX_KEY_F3 + k) % 12u & 1u; }   /* (C# D# F# G# A#) */

/* ---- SCALE: Frodhes' list, names and masks (bit i the note i semitones over ROOT) */
#define NT_NSCALE 11u
enum { NT_OFF, NT_SNAP, NT_DEGREE };
static const uint16_t NT_SCALE[NT_NSCALE] = {0xAB5, 0x5AD, 0x6AD, 0x6B5, 0xAD5, 0x5AB, 0x9AD, 0xAAD, 0x295, 0x4A9, 0x4E9};
static const char *const N_SCALE[NT_NSCALE] = {"MAJOR", "MINOR", "DORIAN", "MIXO", "LYDIAN", "PHRYG", "HARMON", "MELODIC",
                                              "PENTA", "MPENTA", "BLUES"};
static const char *const N_SCMODE[3] = {"OFF", "SNAP", "DEGREE"};
static uint8_t nt_scmode, nt_scale, nt_root;    /* (settings, scenes.c) */
static int8_t nt_trans;                         /* TRANSP: -24 .. +24 */
static int nt_in_scale(int32_t n) { return NT_SCALE[nt_scale] >> (uint32_t)((n - nt_root + 120) % 12) & 1u; }
static int nt_key_in(uint32_t k)                /* key k's own note (TRANSP applied) is in the scale; no scale: every key */
{
    return nt_scmode == NT_OFF || nt_in_scale((int32_t)(TX_KEY_F3 + k) + nt_trans);
}
/* the note key k plays (255: silent), the octave (oct) and TRANSP applied: Frodhes' scale_key_note */
static uint32_t nt_key_note(uint32_t k, int32_t oct)
{
    int32_t key = (int32_t)(TX_KEY_F3 + k), n = key + 12 * oct + nt_trans, i;
    if (nt_scmode == NT_SNAP)                   /* the scale's nearest note, a tie down */
        for (i = 0; i < 12; i++) {
            if (nt_in_scale(n - i)) { n -= i; break; }
            if (nt_in_scale(n + i)) { n += i; break; }
        }
    else if (nt_scmode == NT_DEGREE) {          /* the white keys walk the scale's degrees from C4, the black silent */
        static const int8_t DEG[12] = {0, -1, 1, -1, 2, 3, -1, 4, -1, 5, -1, 6};
        int32_t offs[12], cnt = 0, d, o, deg = DEG[key % 12];
        if (deg < 0) return 255u;
        for (i = 0; i < 12; i++) if (NT_SCALE[nt_scale] >> i & 1u) offs[cnt++] = i;
        d = (key / 12 - 5) * 7 + deg;           /* (the white key's index from C4) */
        o = d >= 0 ? d / cnt : -((-d + cnt - 1) / cnt);
        n = 60 + nt_root + 12 * o + offs[d - o * cnt] + 12 * oct + nt_trans;
    }
    return n < 0 || n > 127 ? 255u : (uint32_t)n;
}

/* ---- MIDI notes: the channels (0 OFF, 1 .. 16; settings) and the notes held */
static uint8_t nt_selch = 1u, nt_lch[SC_N] = {1u, 2u, 3u, 4u};
#define NT_MQ 24u
static struct { uint8_t ch, in, lane, out; } nt_mq[NT_MQ];
static uint32_t nt_mn;
static uint32_t nt_ch_lanes(uint32_t ch)        /* the lanes on channel ch (0-based), a mask */
{
    uint32_t k, m = 0;
    for (k = 0; k < SC_N; k++) if (nt_lch[k] == ch + 1u) m |= 1u << k;
    return m;
}
static void nt_mq_off(uint32_t i) { ln_key(nt_mq[i].lane, nt_mq[i].out, 0, 0); nt_mq[i] = nt_mq[--nt_mn]; }
static void nt_midi(uint32_t ch, uint32_t n, uint32_t vel)   /* a note on (vel 0: off) on channel ch (0-based) */
{
    uint32_t i, k, m;
    for (i = 0; i < nt_mn;) if (nt_mq[i].ch == ch && nt_mq[i].in == n) nt_mq_off(i); else i++;
    if (!vel) return;
    m = ch + 1u == nt_selch ? 1u << sc.sel : nt_ch_lanes(ch);
    for (k = 0; k < SC_N; k++)
        if (m >> k & 1u) {
            if (nt_mn == NT_MQ) nt_mq_off(0);   /* (full: the oldest let go) */
            nt_mq[nt_mn].ch = (uint8_t)ch; nt_mq[nt_mn].in = (uint8_t)n; nt_mq[nt_mn].lane = (uint8_t)k;
            nt_mq[nt_mn].out = (uint8_t)n;   /* (as sent: SCALE is the keys', Frodhes' rule) */
            ln_key(k, nt_mq[nt_mn++].out, vel, 1);
        }
}
/* key k (< NT_SPAN) as the n-th black or the n-th white key */
static uint32_t nt_index(uint32_t k)
{
    uint32_t i, n = 0;
    for (i = 0; i < k; i++) if (nt_black(i) == nt_black(k)) n++;
    return n;
}
static uint32_t nt_key_of(int black, uint32_t n)   /* the inverse: the n-th black / white key (NT_SPAN: none) */
{
    uint32_t k;
    for (k = 0; k < NT_SPAN; k++) if (nt_black(k) == black && nt_index(k) == n) return k;
    return NT_SPAN;
}

static void nt_play_off(void)                   /* PLAY: every held note released */
{
    uint32_t k;
    for (k = 0; k < TX_NKEYS; k++) if (nt.playing >> k & 1u) ln_key(nt.lane[k], nt.note[k], 0, 0);
    nt.playing = 0;
}
static void nt_mode_set(uint32_t m)
{
    if (m == nt.mode) return;
    nt_play_off();
    nt.mode = (uint8_t)m;
}
static void nt_oct_step(int32_t d) { int32_t o = nt.oct + d; nt.oct = (int8_t)(o < -2 ? -2 : o > 2 ? 2 : o); }

static void scn_touch(void);
static void nt_landscape_key(uint32_t k)
{
    uint32_t n;
    if (k >= NT_SPAN) return;
    n = nt_index(k);
    if (nt_black(k)) {
        if (n < sizeof NT_GROUP && NT_GROUP[n] < SC_N) { ui_lane_focus(NT_GROUP[n]); nt.hold_k = (uint8_t)k; nt.hold_t = fm1_ms; }
        else if (n < sizeof NT_GROUP && NT_GROUP[n] == NT_ALL) ui_mute_all();   /* (on the press: on a beat) */
        return;
    }
    if (sc.snd[sc.sel] < 0) return;
    scn_touch();                                /* (the scene edited: scenes.c) */
    if (n < LS_NCNT) sc_count(sc.sel, n);
    else if (n - LS_NCNT < LS_NACT) sc_step(sc.sel, sc_act_step(n - LS_NCNT));
}
static void nt_poll(void)
{
    uint32_t now = fm1_in.notes & ((1u << TX_NKEYS) - 1u), on = now & ~nt.down, off = nt.down & ~now, k;
    nt.down = now;
    if (nt.hold_k < NT_SPAN && off >> nt.hold_k & 1u) nt.hold_k = NT_SPAN;   /* (let go before the hold: a select only) */
    for (k = 0; k < TX_NKEYS; k++) {
        if (off >> k & 1u && nt.playing >> k & 1u) { ln_key(nt.lane[k], nt.note[k], 0, 0); nt.playing &= ~(1u << k); }
        if (!(on >> k & 1u)) continue;
        nt.sel_used |= nt.sel_down;            /* (SEL held: a key used, its tap no switch) */
        if (nt.mode == NT_LANDSCAPE) nt_landscape_key(k);
        else {
            uint32_t n = nt_key_note(k, nt.oct);
            if (n > 127u) continue;
            sc_play_ready(sc.sel);
            nt.note[k] = (uint8_t)n; nt.lane[k] = sc.sel;
            ln_key(sc.sel, nt.note[k], NT_VEL, 1);
            nt.playing |= 1u << k;
        }
    }
    if (nt.hold_k < NT_SPAN && (nt.mode != NT_LANDSCAPE || !(nt.down >> nt.hold_k & 1u))) nt.hold_k = NT_SPAN;
    if (nt.hold_k < NT_SPAN && fm1_ms - nt.hold_t >= NT_HOLD_MS) {   /* held: the lane muted / unmuted, once a press */
        ui_lane_mute(NT_GROUP[nt_index(nt.hold_k)]);
        nt.hold_k = NT_SPAN;
    }
}

/* ---- the LEDs: the keys (lit, and the dim glow layer) and the buttons; set only when they change */
static void nt_leds(uint32_t btn)
{
    static struct { uint32_t lit, glow, btn; uint8_t done; } was;
    uint32_t lit = 0, glow = 0, k;
    if (nt.mode == NT_PLAY) {                   /* every key lit (with a SCALE: its keys), a held one dim */
        for (k = 0; k < NT_SPAN; k++) if (nt_key_in(k)) lit |= 1u << k;
        glow = nt.down; lit &= ~glow;
    } else {
        for (k = 0; k < sizeof NT_GROUP; k++) {   /* the lanes: their black keys */
            uint32_t l = NT_GROUP[k], key = nt_key_of(1, k), p;
            if (l >= SC_N || key >= NT_SPAN) continue;
            if (sc.run[l] && sc_muted(l)) glow |= 1u << key;   /* (muted, or MUTE ALL: a steady glow) */
            else if (sc.run[l]) {
                p = sc_blink_ms(l);
                if (fm1_ms % p < p / 2u) lit |= 1u << key;
                else glow |= 1u << key;
            } else if (l == sc.sel) glow |= 1u << key;
        }
        if (sc.mute_all) lit |= 1u << nt_key_of(1, sizeof NT_GROUP - 1u);   /* (MUTE ALL: F#5 lit, steady) */
        if (sc.run[sc.sel]) {                   /* the selected lane's bars (HOW MANY off: none lit) */
            uint32_t c = sc.cnt[sc.sel], a = sc_act_of(sc.step[sc.sel]);
            for (k = 1; k <= c && k < LS_NCNT; k++) lit |= 1u << nt_key_of(0, k);
            for (k = 0; k <= a && k < LS_NACT; k++) lit |= 1u << nt_key_of(0, LS_NCNT + k);
        }
    }
    if (was.done && lit == was.lit && glow == was.glow && btn == was.btn) return;
    was.done = 1; was.lit = lit; was.glow = glow; was.btn = btn;
    for (k = 0; k < 14u; k++) {                 /* the buttons: lit when on, else a glow (every one does something) */
        fm1_led_key(k, btn >> k & 1u);
        fm1_led_key_glow(k, !(btn >> k & 1u));
    }
    for (k = 0; k < TX_NKEYS; k++) {
        fm1_led_key(KEY_LED(k), lit >> k & 1u);
        fm1_led_key_glow(KEY_LED(k), glow >> k & 1u && !(lit >> k & 1u));
    }
    fm1_led_build();
}
