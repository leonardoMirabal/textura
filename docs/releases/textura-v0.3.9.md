The plugin packages for everything in 0.3.8, plus links from ACTIVE showing their live value, the same window
pictures on every system, and Textura described as a field-recording synthesizer for ambient music.

New in 0.3.9:

- Plugin: controls linked from ACTIVE draw their live value too. ACTIVE follows the lane's own HOW ACTIVE as set
  (a global control: the selected lane's), as the sound has it.
- Plugin tests: the window's pictures from Windows and Linux now match macOS's exactly; what the sound draws
  (EVENTS, meters, scope) is held empty in them.
- New descriptions in the README, the manuals and the plugin: Textura as a field-recording synthesizer for ambient
  music, its sounds built from physical models and shaped through its own effects.

From 0.3.8, now in the plugin too:

- Plugin: RUN / STOP beside TAP in the tempo panel starts and stops the plugin's own transport, as the FM-1's TEMPO
  page does. When the host leads, the host's play and stop drive it; stopping the host now stops Textura too, so
  the next start restarts what is set to RESTART ON START.
- Plugin: each lane's LEVEL, HOW MANY and HOW ACTIVE show their live value when linked, also through ALL LANES with
  SPREAD.
- Plugin: controls linked from VELOCITY, MOD WHEEL, AFTERTOUCH, CC or RANDOM draw their live value, as LFO, ENV and
  FOLLOW links already did.
- Plugin: a MIDI program change that loads a scene ends SOLO, as other loads do.
- Plugin: a state that follows MIDI clock lights its tempo source in the tempo panel.
- FM-1: no changes besides the version; tested on the unit (filter resonances, MIDI over TRS, MIDI clock).
