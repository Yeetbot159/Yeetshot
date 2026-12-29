# Longshot Xbox Series S and X D3D12 (v4.0.47.0) - small fixes after 4.0.46

An experimental test build. **Not run on a console yet.** Everything in [4.0.46](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.0.46) is in it, so read those notes first.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, and your game if the Build storage is Internal.

## Fixes
- **No more advice for a PC on the console** (issue 24): every start told you to close other programs and to add swap, which nobody can do on
  an Xbox. This one is in the game, not in the launcher: press **Update** on the Play tab to get it. The game plays the same without it.
- **The renderer:** the small culling shaders of 4.0.46 are no longer told about a search they do not have. It made no difference on the
  consoles seen so far.
- **Memory:** near the console's limit, a shader the console cannot finish no longer gets a new worker beside it, unless every worker is stuck.
- **Optimise ROMFS:** a stray file with a name in, say, Japanese in the ROMFS's `System\Resource` folder no longer stops it with an error.

## If the picture still freezes
Send `longshot_log.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with "standing still", "a worker has made
one thing for", "is not made after" and "device lost", and the last 30 lines with "d3d12".
