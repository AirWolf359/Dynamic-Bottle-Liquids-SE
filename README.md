# Dynamic Bottle Liquids SE

Dynamic Bottle Liquids SE animates liquid in supported Skyrim Special Edition bottles. Move or tilt a bottle to see the liquid shift, form waves, and carry bubbles to the surface. The simulation also runs when rotating a supported bottle in the inventory preview.

[Download Dynamic Bottle Liquids SE and its compatibility patches on Nexus Mods](https://www.nexusmods.com/games/skyrimspecialedition/mods/199666?tab=files).

## Installation

Version **1.2.1** uses one Steam DLL with the matching SKSE and Address Library for your game version.

| Steam Skyrim SE | SKSE |
| --- | --- |
| 1.5.97 | 2.0.20 |
| 1.6.640 | 2.2.3 |
| 1.6.1170 | 2.2.6 |
| 1.7.104 | 2.3.1 |

Install the core and replace older DBL cores and shader overrides in your mod manager. The plugin is `SKSE/Plugins/DynamicBottleLiquidsSE.dll`. Move custom JSON layers from the old core’s `profiles.d` folder to `SKSE/Plugins/DynamicBottleLiquidsSE/profiles.d/`.

Install the compatibility patches after the core and the bottle replacers they target. The 1.2 compatibility installer works with 1.2.1. The core contains Assorted Mesh Fixes-based vanilla bottles. Leave **General Potion Replacers** on **Skip** for vanilla, or select **RUSTIC ANIMATED POTIONS and POISONS** when using that replacer.

For Unified Potions PBR, XMead PBR Clear, or Destrier Wine PBR, rerun PG Patcher after installing the DBL patch. Give the DBL meshes priority among PG Patcher’s inputs, then let the generated output overwrite the DBL patch.

With Light Placer and a matching rules pack, select **Emission** for ElSopa or Medieval Potions and **Original glow only** for Skyking. RUSTIC and ElSopa Animated retain their original animated glow. Light placement follows the installed rules and winning models.

## Changes in 1.2.1

- Restores visible bottle liquid with Theo’s Render Pipeline 0.7.7 and Community Shaders by drawing the liquid before the world frame enters post-processing.
- Fixes candle-driven flicker on affected Medieval Spirits glass with Light Limit Fix enabled.
- Restores fireplace lighting on mead by using Skyrim’s point-light shadow maps when Community Shaders’ Local Light Shadows option is disabled.

## Changes in 1.2.0

- Adds moving liquid, glass, and supported refraction to inventory previews.
- Resolves world bottle draws before supported DLSS and FSR 3.1 upscaling passes. Uses the active viewport and draws bottles before smoke when the renderer exposes a compatible soft-particle pass.
- Improves bottle shadows, glass detail, and response to room lighting across supported Community Shaders, Bottled Shaders, Open Shaders, ENB, and ReShade setups.
- Updates the compatibility installer with revised wine and potion profiles, Vergis Open Bar lighting, and the Zerofrost Repaired White Phial fix.

## Optional settings and performance display

Install [SKSE Menu Framework 3](https://www.nexusmods.com/skyrimspecialedition/mods/120352) to use the in-game settings. Hold a supported bottle to select it in **Dynamic Bottle Liquids SE / Visual tuning**. Use **Dynamic Bottle Liquids SE / Performance** for detailed timings and shortcut settings. Ctrl+F8 toggles the compact display by default.

The plugin writes `Dynamic Bottle Liquids SE.log` in the Skyrim Special Edition SKSE log folder.

### Open Shaders point-light receivers

Generate the optional point-light receiver overlay from the active, unmodified Open Shaders `Lighting.hlsl`.

~~~powershell
python package_open_shaders_225.py path/to/Lighting.hlsl DBL-Open-Shaders-Receiver.zip
~~~

Give the generated mod priority over Open Shaders. Regenerate the overlay after changes to the source shader, and disable the overlay when switching shader frameworks. DBL validates the winning shader’s bindings before using its receiver.

## Build and test

Use 64-bit MSVC with C++23, CMake 3.25 or newer, vcpkg, and 64-bit Python on Windows. Run these commands from the source directory.

~~~powershell
cmake -S . -B build -A x64 "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
~~~

CTest runs the CPU regressions and Direct3D 11 WARP checks, and builds the production shaders into `build/shaders/`. To compile just the shaders, run `python compile_shaders.py`. Use `-DBUILD_TESTING=OFF` for a DLL-only CMake build. The DLL is written to `build/Release/` with the Visual Studio generator. Use the matching mesh and profile assets from the core archive when testing a source build.

## Skyrim VR

This fork builds a Skyrim VR version of DBL. AirWolf359 maintains it with the agreement of 103Sakamoto, DBL's author. For Skyrim SE and AE, use [the original repository](https://github.com/103Sakamoto/Dynamic-Bottle-Liquids-SE) and the Nexus release above.

### Installing in Skyrim VR

You need Skyrim VR 1.4.15, SKSEVR and the VR Address Library for SKSE Plugins.

1. Install DBL and any compatibility patches from Nexus as usual, using the DBL version the VR release names (the first three parts of its version number). They supply the bottle assets, profiles and shaders the VR build uses.
2. Install this fork's VR release over DBL, and let it overwrite the DLL. The release contains only the VR-specific files:
   - `SKSE/Plugins/DynamicBottleLiquidsSE.dll`
   - `SKSE/Plugins/DynamicBottleLiquidsSE/BottleVertexVR.cso`
   - `SKSE/Plugins/DynamicBottleLiquidsSE/BottleImmediateVR.cso`
   - `SKSE/Plugins/DynamicBottleLiquidsSE/BottleNativeLiquidVR.cso`
   - `SKSE/Plugins/DynamicBottleLiquidsSE/TmdShellOpticsVR.cso`
   - `SKSE/Plugins/DynamicBottleLiquidsSE/BottleProjectionVSVR.cso`
   - `SKSE/Plugins/DynamicBottleLiquidsSE/BottleProjectionPSVR.cso`
   - `SKSE/Plugins/DynamicBottleLiquidsSE/BottleShadowMaskVSVR.cso`
   - `SKSE/Plugins/DynamicBottleLiquidsSE/BottleShadowMaskPSVR.cso`

If you are updating from VR 1.1.0.x, remove the old `SKSE/Plugins/SkyrimBottlePrototype.dll`. The VR build no longer reads the old `SkyrimBottlePrototype` folder. Compatibility patches must also be the versions made for DBL 1.2, which install their profiles under `SKSE/Plugins/DynamicBottleLiquidsSE/profiles.d`.

The VR DLL loads only in Skyrim VR, and the Nexus SE/AE DLL doesn't load in VR. The log is written to `Documents/My Games/Skyrim VR/SKSE/Dynamic Bottle Liquids SE.log`.

### Differences in VR

- Liquid, waves, bubbles and refraction render in both eyes using Skyrim VR's instanced stereo.
- Liquid refraction uses one scene snapshot per frame, shared by all bottles. The shell refraction pass through native and authored glass (TMD Winery) takes its own snapshot per bottle, after the liquid is drawn.
- Late optical composition and the forward path haven't been ported to stereo yet, so every bottle is drawn directly. Scenes with many bottles may cost more than in SE or AE.
- Fully opaque bottles cast their shadow into point-light shadow maps, as in SE and AE.
- Caustics are drawn in each eye. Community Shaders' Light Limit Fix moves point lights out of the per-object light list that caustics read, so with it enabled, DBL reads the bottle's lights from Light Limit Fix's own light list instead.
- See-through bottles cast tinted shadows from shadow-casting point lights, in each eye. With Light Limit Fix, DBL reads Community Shaders Expanded's VR light list, which keeps a position per eye (upstream reads only Community Shaders 1.9.1's list). With Open Shaders, see-through shadows need the optional receiver overlay described in [Open Shaders point-light receivers](#open-shaders-point-light-receivers), generated from the active Open Shaders `Lighting.hlsl` as in SE and AE. Open Shaders 2.26 uses the same `Lighting.hlsl` for SE and VR. In VR the overlay uses registers t100 and t101, because Open Shaders 2.26 uses t115 and t116 for Physical Sky and View Medium. DBL softens the shadow's edges to match Open Shaders' tiled point-light shadow maps. Caustics don't need the overlay.
- Under ENB, see-through bottles cast no tinted shadow, because ENB shows it as a misplaced copy of the glass in each eye. Caustics and the shadows of opaque bottles still work. To turn the tinted shadow back on, create an empty file named `VRGlassShadowsWithENB.enable` in `SKSE/Plugins/DynamicBottleLiquidsSE`.
- The compact performance overlay only shows while the SKSE menu is open. In SE and AE it stays on screen.
- DBL 1.2's integration with Community Shaders, Open Shaders and Bottled Shaders is off in VR. This covers the startup checks of the framework's light layout, room lighting and linear-lighting glass opacity on the glass. The Open Shaders receiver overlay is the exception; DBL checks the installed shader before using it. Upstream works these out from the frameworks' flat-screen shaders, which don't match their VR data.
- Inventory previews draw bottles the same way as in the world. DBL 1.2's inventory preview liquid and its refraction capture are off in VR.

How the liquid looks depends on the bottle replacer's compatibility patch, as it does in SE and AE. For example, the Skyking Potent Potables patch deliberately draws opaque, textured liquid.

This build was tested with VR FPS Stabilizer and OpenComposite, with Community Shaders Expanded, Open Shaders, ENB and without a shader mod.

### Building for VR

The VR DLL is the default build. The command is the same as in [Build and test](#build-and-test). Adding `-DVCPKG_TARGET_TRIPLET=x64-windows-static-md` links MinHook, spdlog and fmt statically, so the DLL needs no other DLLs beside it.

- `python compile_shaders.py` compiles the SE/AE and VR shaders. Ship only the `*VR.cso` files with the VR release.
- `-DDBL_SKYRIM_VR=OFF` builds the upstream SE/AE DLL. This fork keeps that code so upstream changes merge cleanly.
- `-DDBL_VR_DIAGNOSTICS=ON` logs periodic draw-interception counters (`[DBL-VR]`) for troubleshooting.
- `vcpkg-configuration.json` pins the vcpkg package versions, so the build works with vcpkg installations that require a baseline, such as the one in Visual Studio.
- GitHub Actions builds the VR and SE/AE DLLs, compiles the shaders and runs the tests on every pull request and every push to `main`. Each run keeps the built DLL and shaders as a downloadable artifact for 14 days.

## License

The runtime and shader source are distributed under the [GNU General Public License, version 3](LICENSE).
