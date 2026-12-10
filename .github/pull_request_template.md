## Summary

<!-- What changes and why. Link the issue or report if there is one. -->

## Checklist

- [ ] Tests added or updated for the code this changes (or explain why it can't be tested outside the game)
- [ ] VR-only changes are under `#ifdef DBL_SKYRIM_VR` (or `if constexpr(vrStereo)`), so the SE/AE build matches upstream
- [ ] Works with both Community Shaders Expanded and Open Shaders, or doesn't depend on either
- [ ] Performance cost measured in VR (if it touches rendering)
- [ ] Tested in game: shader setups, locations and result
