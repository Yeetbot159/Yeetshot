<!-- Changes to the Xbox app, the Direct3D 12 renderer, the optimisers, the PC release or the docs belong here. The recompiler, the
     Vulkan renderer and the game itself belong to Longshot: https://git.magicbean.dev/MagicBeanDev/Longshot -->

## Summary

<!-- In plain words: what was wrong or missing, what this changes, the result. For a fix, how to see the bug without it. The files a
     reviewer should read first. "Fixes #N" closes an issue on merge, "See #N" links one. -->

## Testing

<!-- What ran, where (console or PC, GPU, driver) and what you saw. Nobody expects a console from everyone: say plainly what has not run. -->

**Tested:**

**Not tested:**

## Measurements

<!-- For a change meant to be faster or smaller: before and after, same machine, scene and settings. Otherwise "None" and why. -->

## Risks

<!-- What could break, and how to turn it off: a switch, or a revert. -->

## Checklist

- [ ] One topic, on current `xbox-series-5gb`.
- [ ] No game files, keys, saves, built game, crash dumps or anything made from them.
- [ ] `python3 -I -B tests/run_all.py` passes for what this touches; a failure that is there without it is named above.
- [ ] A fix has a game-free test that fails without it, or the summary says why it can't.
- [ ] A new or changed switch has its row in `gpu/vk/switches.def`.
- [ ] `handover.md` and the docs say what is true now.
