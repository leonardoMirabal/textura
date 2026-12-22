Start and stop from the plugin, live values for every link, and Textura described as what it is: a field-recording
synthesizer for ambient music.

- Plugin: RUN / STOP beside TAP in the tempo panel starts and stops the plugin's own transport, as the FM-1's TEMPO
  page does. When the host leads, the host's play and stop drive it; stopping the host now stops Textura too, so
  the next start restarts what is set to RESTART ON START.
- Plugin: each lane's LEVEL, HOW MANY and HOW ACTIVE show their live value when linked, also through ALL LANES with
  SPREAD.
- Plugin: controls linked from VELOCITY, MOD WHEEL, AFTERTOUCH, CC, ACTIVE or RANDOM draw their live value, as LFO,
  ENV and FOLLOW links already did. ACTIVE follows the lane's HOW ACTIVE (a global control: the selected lane's).
- Plugin: a MIDI program change that loads a scene ends SOLO, as other loads do.
- Plugin tests: the window's pictures from Windows and Linux now match macOS's exactly; what the sound draws
  (EVENTS, meters, scope) is held empty in them.
- Plugin: a state that follows MIDI clock lights its tempo source in the tempo panel.
- New descriptions in the README, the manuals and the plugin: Textura builds the sounds of field recordings from
  physical models and shapes them through its own effects.
- FM-1: no changes besides the version; tested on the unit (filter resonances, MIDI over TRS, MIDI clock).
