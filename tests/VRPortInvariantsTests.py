"""Source checks for Skyrim VR code that an upstream merge can break silently.

These rules live in Plugin.cpp and the draw hooks, which need the game to run.
Each one was broken by upstream code that merged without a conflict.
"""
import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def read(name):
    return (ROOT / name).read_text(encoding="utf-8-sig").replace("\r\n", "\n")


def body(source, signature):
    """Return the braces that follow signature, ignoring // comments."""
    source = re.sub(r"//[^\n]*", "", source)
    # [^;{]* skips forward declarations, which end in a semicolon.
    found = re.search(re.escape(signature) + r"[^;{]*\{", source)
    if not found:
        raise AssertionError(f"{signature} is missing")
    start = found.end() - 1
    depth = 0
    for i in range(start, len(source)):
        depth += {"{": 1, "}": -1}.get(source[i], 0)
        if depth == 0:
            return source[start:i + 1]
    raise AssertionError(f"unbalanced braces after {signature}")


class DrawGuards(unittest.TestCase):
    """A pass tag can outlive its draw, so each use checks the live buffers."""

    @classmethod
    def setUpClass(cls):
        cls.plugin = read("Plugin.cpp")
        cls.hook = body(read("VRDiagnostics.inc"),
                        "static void STDMETHODCALLTYPE DrawIndexedInstanced(")

    def test_vr_hook_enters_through_the_guard(self):
        guard = self.hook.index("&&EnterVRDraw(c)")
        for use in ("DrawBottleInstanced(", "DrawTmdInstanced(", "CaptureVRFittingDraw(", "LiveReceiverPass("):
            self.assertGreater(self.hook.index(use), guard, use)

    def test_vr_hook_does_not_read_the_receiver_tag_directly(self):
        self.assertNotIn("projectionReceiverPass", self.hook)

    def test_guard_checks_thread_and_context(self):
        guard = body(self.plugin, "bool EnterVRDraw(")
        for check in ("IsRecording()", "!IsRenderThread()", "D3D11_DEVICE_CONTEXT_IMMEDIATE", "DrainSceneReset()"):
            self.assertIn(check, guard)

    def test_each_tag_is_matched_before_use(self):
        for signature, match, use in (
            ("void DrawBottle(", "activeBuffers.Matches(ctx,count)", "TryRenderBottle("),
            ("bool DrawTmdInstanced(", "tmdReflectionBuffers.Matches(ctx,count)", "QueueTmdReflection("),
            ("void CaptureFittingDraw(", "expected.Matches(ctx,count)", "CaptureFitting(ctx"),
            ("RE::BSRenderPass* LiveReceiverPass(",
             "projectionReceiverBuffers.Matches(ctx,count)", "return projectionReceiverPass"),
        ):
            code = body(self.plugin, signature)
            self.assertLess(code.index(match), code.index(use), signature)


class EngineOffsets(unittest.TestCase):
    def test_triangle_count_is_read_only_by_the_helper(self):
        """triangleCount reads 0 in VR, which would reject every bottle's draw."""
        uses = [path.name for pattern in ("*.cpp", "*.inc", "*.h") for path in ROOT.glob(pattern)
                for _ in re.finditer(r"\btriangleCount\b", read(path.name))]
        self.assertEqual(uses, ["Plugin.cpp"])
        self.assertIn("triangleCount", body(read("Plugin.cpp"), "UINT TriShapeIndexCount("))

    def test_constant_arena_stays_off(self):
        """ENB in VR keeps only the first write to a reused dynamic buffer."""
        self.assertRegex(read("Plugin.cpp"),
                         r"#ifdef DBL_SKYRIM_VR\n\s*boundBottleBuffer=bottleConstantPool\.Next\("
                         r"(?:(?!#endif)[\s\S])*#else(?:(?!#endif)[\s\S])*bottleArena\.write\(")

    def test_front_face_culling_stays_off(self):
        """It is decided from one camera position, which is wrong for an eye."""
        self.assertIn("const bool cameraOutsideShell=!vrStereo&&", read("Plugin.cpp"))


class ReceiverLight(unittest.TestCase):
    def test_receiver_light_is_read_when_the_mask_is_built(self):
        """The mask shader matches the light's radius within a quarter unit. A
        flickering light's radius changes after the frame's snapshot, and the
        glass shadow then blinks off."""
        code = body(read("Plugin.cpp"), "ProjectionReceiverCandidates FindProjectionReceiverCandidates(")
        vr = code[code.index("#ifdef DBL_SKYRIM_VR"):code.index("#else")]
        self.assertIn("->world.translate", vr)
        self.assertIn("GetLightRuntimeData().radius.x", vr)
        self.assertNotRegex(vr, r"point\.(x|y|z|radius)\b")

    def test_open_shaders_caustic_ignores_the_engine_mask(self):
        """Its channels hold 1, 0, 0, 0 there, so a caustic showed or vanished
        with the slot its light happened to get."""
        lights = body(read("Plugin.cpp"), "std::optional<NativeConstantSlice> LightLimitFixCausticLights(")
        choice = lights[lights.index("if(!bottleProjection.EngineMaskHasPointShadows())"):]
        self.assertLess(choice.index("PickAtlasCausticLight("), choice.index("LocalLightConstants("))
        self.assertIn("channel=-1", choice)
        self.assertIn("preferredReceiver.chosen", choice)
        prepare = body(read("BottleProjection.inc"), "void Prepare(ID3D11DeviceContext* ctx")
        self.assertIn("readMask=receiverShadow&&!ignoreMask", prepare)
        self.assertIn("lighting.y=readMask?1.f:0.f", prepare)


class InventoryPreview(unittest.TestCase):
    def test_preview_uses_the_vr_model_list(self):
        """CommonLib's SE layout read past VR's list and crashed (2026-12-09)."""
        check = body(read("Plugin.cpp"), "bool IsInventoryPreview(")
        vr = check[check.index("#ifdef DBL_SKYRIM_VR"):check.index("#else")]
        self.assertIn("vrinventory::IsModel(", vr)
        self.assertNotIn("loadedModels", vr)

    def test_vr_preview_changes_only_motion(self):
        """The VR preview is a world draw, so the flat preview path stays off."""
        plugin = read("Plugin.cpp")
        self.assertRegex(plugin, r"#ifdef DBL_SKYRIM_VR\n(\s*//[^\n]*\n)*\s*const bool vrPreviewModel=[^\n]*\n\s*const bool inventoryPreview=false;")
        self.assertRegex(plugin, r"#ifdef DBL_SKYRIM_VR\n\s*bool previewMotion=vrPreviewModel;")


class ShaderBridgePack(unittest.TestCase):
    """DBL's receiver pack for Shader Bridge must agree with what DBL asks for."""

    @classmethod
    def setUpClass(cls):
        bridge = ROOT / "ShaderBridge"
        cls.pack = json.loads(read("ShaderBridge/Packs/DBLOpenReceiver.json"))
        cls.points = json.loads(read("ShaderBridge/Points/DBLOpenReceiver.json"))
        cls.plugin = read("Plugin.cpp")
        cls.overlay = read("OpenShaders225DBL.hlsli")
        cls.bridge = bridge

    def test_dbl_asks_for_the_pack_and_its_resources(self):
        self.assertIn(f'vrReceiverPack="{self.pack["id"]}"', self.plugin)
        for resource in self.pack["resources"]:
            self.assertIn(f'GetRegister(vrReceiverPack,"{resource["name"]}",ShaderBridge::kLighting)', self.plugin)

    def test_other_frameworks_are_left_alone(self):
        """With Community Shaders Expanded, Shader Bridge has no place for the
        pack; DBL must not ask about it or log about it there."""
        code = body(self.plugin, "void UseShaderBridgeReceiver(")
        self.assertLess(code.index("ShadersUseOpenPointShadowAtlas("), code.index("GetRegister("))
        self.assertLess(code.index("ShadersUseOpenPointShadowAtlas("), code.index("SKSE::log::"))

    def test_registers_prefer_the_overlay_slots(self):
        """t100 and t101 are free in Open Shaders' VR Lighting shader."""
        preferred = [resource["preferred"] for resource in self.pack["resources"]]
        gate = read("VRReceiverGate.h")
        slot = int(re.search(r"VROpenReceiverSlot = (\d+);", gate)[1])
        self.assertEqual(preferred, [slot, slot + 1])

    def test_shader_code_uses_the_pack_macros(self):
        for resource in self.pack["resources"]:
            self.assertIn(f'register({resource["macro"]})', self.overlay)

    def test_inserts_have_their_points_and_files(self):
        own = {point["name"] for point in self.points["points"]}
        for insert in self.pack["inserts"]:
            if insert["point"].startswith("DBL."):
                self.assertIn(insert["point"], own)
            if "file" in insert:
                self.assertEqual(insert["file"], "OpenShaders225DBL.hlsli", "the package copies only this file next to the pack")

    def test_point_finds_the_open_shaders_receiver_once(self):
        """Shader Bridge matches a line pattern against whole lines."""
        point = self.points["points"][0]
        pattern = re.compile(r"^\s*(?:" + point["anchors"][0]["line"] + r")\s*$")
        lighting = [
            "\t\t\t[branch] if (light.lightFlags & LightLimitFix::LightFlags::Shadow)",
            "\t\t\t{",
            "\t\t\t\tshadowComponent = LightLimitFix::GetShadowLightShadow(light.shadowMapIndex, worldPositionWS, rotationMatrix, shadowCoverage);",
            "\t\t\t\tlightShadow *= shadowComponent;",
            "\t\t\t}",
            "\t\t\tlightShadow *= shadowColor[ShadowLightMaskSelect[lightIndex]];",
        ]
        self.assertEqual([i for i, line in enumerate(lighting) if pattern.match(line)], [3])
        self.assertEqual(point["count"], 1)
        self.assertEqual(point["where"], "after")

    def test_receiver_line_needs_no_newer_open_shaders_names(self):
        """worldPositionOffset is missing before Open Shaders 2.26; worldPositionWS
        minus the interpolated position is the same offset in every version."""
        line = next(i for i in self.pack["inserts"] if i["point"] == "DBL.Lighting.PS.PointLightShadow")
        text = "".join(line.get("lines", [])) + line.get("text", "")
        self.assertIn("DBLOpenPointTransmission(light.positionWS[eyeIndex].xyz + (worldPositionWS - input.WorldPosition.xyz)", text)
        self.assertNotIn("worldPositionOffset", text)


class StereoShaders(unittest.TestCase):
    def test_lights_are_read_for_the_current_eye(self):
        lines = [line for line in read("Bottle.hlsl").splitlines() if re.search(r"\bLightPositions\[(?!7\])", line)]
        self.assertEqual(lines, ["#define DBL_LIGHT_POSITION(i) LightPositions[i]"])

    def test_scene_reads_are_clamped_to_the_current_eye(self):
        """The raw viewport spans both eyes of the double-wide target."""
        for name, raw_allowed in (("Bottle.hlsl", 1), ("TmdShellOptics.hlsl", 0)):
            # opticalResult is the forward path, which VR doesn't compile.
            calls = re.findall(r"SceneTexelBounds\((\w+)", read(name))
            raw = [call for call in calls if call != "DBL_EYE_VIEWPORT"]
            self.assertEqual(len(raw), raw_allowed, name)
            self.assertIn("DBL_EYE_VIEWPORT", calls, name)


if __name__ == "__main__":
    unittest.main()
