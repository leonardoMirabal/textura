Roll an empty lane, and a signed macOS installer.

- Plugin: an empty lane's dice now works. It gives that lane a random sound, starts it quietly, and one UNDO empties
  the lane again. The lane's sound area shows SOUND (to pick one) with its dice beside it.
- Plugin on macOS: a signed and notarized installer (`textura-plugin-macos-universal.pkg`) puts the CLAP, VST3 and
  Audio Unit into your own Library, with no administrator password and no download warnings. The zip is signed and
  notarized too, so the Terminal step is gone.
- The plugin is now built, tested and validated on macOS, Windows and Linux for every change.
- FM-1: no changes; this firmware plays exactly as 0.3.2.
