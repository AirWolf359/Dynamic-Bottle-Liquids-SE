"""Source checks for Skyrim VR code that an upstream merge can break silently.

These rules live in Plugin.cpp and the draw hooks, which need the game to run.
Each one was broken by upstream code that merged without a conflict.
"""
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
