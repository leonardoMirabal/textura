A tempo divider that slows or speeds every sound, 18 new sounds (121 in all), marbles that meet each other, and
the FM-1 firmware a few kilobytes lighter.

New in 0.3.10:

- DIVIDE: one tempo divider beside TEMPO, from /256 through x1 to x16. It works on the free tempo and on a synced
  one. Below x1 everything that moves over seconds runs that much slower: each sound's own drift, gusts and swells,
  wind's walks, a storm's lightning, the ice fall's surges. At x1 the sound is exactly as before. DIVIDE never moves
  HOW MANY or HOW ACTIVE, and it can be changed while you play.
- FM-1: the TEMPO page is TEMPO, DIVIDE, TRANSPORT, STATUS. K1 sets the tempo (slow turns 0.1 BPM, fast turns whole
  BPM; FINE is gone); under an outside clock it shows that tempo. K2 is DIVIDE, with the tempo the lanes play at
  beside it ("120.0 /4 = 30.0 BPM"). DIVIDE is also a modulation target, CC 13 and NRPN 39.
- 18 new sounds, 121 in all: Water, Stones & sand and Insects have 16 sounds each, and a tin roof joins Storm. Each
  sound now has its own values for the engine that plays it.
- Marbles: CLINK. The balls meet: a mean free path between them, a hard click through the air, and its chatter.
- Plugin: DIVIDE sits right under the tempo in the tempo panel. The place views (MAP and SPACE) put each lane's name
  where it never covers another name or a dot; the selected lane's dot is drawn on top.
- Plugin: the sound browser lists every sound of a 16-sound family (it stopped at 12).
- FM-1: about 17 KB of flash back (shared math helpers, no test engine in the app, leaner landscapes and marbles);
  the sounds are the same.
- Player check: the filter's five sliders and the stream lane's FLOW.

For plugin users: the parameter list grew by one. DIVIDE is new, at the end, and there are 487 parameters now (486
in 0.3.9). Every other parameter keeps its place, so automation written in 0.3.9 stays put. There are no per-lane
rate parameters: the one DIVIDE serves every lane.
