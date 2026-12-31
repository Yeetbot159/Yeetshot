# Pipelines shared by players of the Xbox version

One `<GitHub name>.txt` a player: the pipelines their game asked for, from the files they attach to
[issue 60](https://github.com/Yeetbot159/Yeetshot/issues/60). Hashes of the game's shaders and Direct3D's numbers for the state around them: no game
code and no game data. **Don't write or change one by hand**: `scripts/d3d12_pipelines.py` (`gather`, `add`) checks what was sent and writes it anew.

Every build of the package runs `gather`, so a file attached to the issue is in the next nightly without being here. What is here stays when a comment
or its file is deleted. The merged list is `longshot_d3d12_pipelines.txt` in the package; how Precompile uses it is in
[docs/d3d12.md, section 3.9](../../../docs/d3d12.md#39-the-preparation).
