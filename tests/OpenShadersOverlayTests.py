"""Check package_open_shaders_225.py against an Open Shaders 2.26 style receiver.

Open Shaders 2.26 builds SE and VR from one Lighting.hlsl. Its point-light
receiver has the same shape as 2.25, and the light position DBL's overlay
passes must be the per-eye position, positionWS[eyeIndex].
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import package_open_shaders_225 as overlay  # noqa: E402

LIGHTING = (
    b"Texture2D<float4> TexShadowMaskSampler : register(t14);\r\n"
    b"\r\n"
    b"PS_OUTPUT main(PS_INPUT input)\r\n"
    b"{\r\n"
    b"\tuint eyeIndex = Stereo::GetEyeIndexPS(input.Position, VPOSOffset);\r\n"
    b"\t\tfloat shadowComponent = 1.0;\r\n"
    b"\t\tbool shadowCoverage = false;\r\n"
    b"\t\tif (inWorld && !inReflection) {\r\n"
    b"\t\t\t[branch] if (light.lightFlags & LightLimitFix::LightFlags::Shadow)\r\n"
    b"\t\t\t{\r\n"
    b"\t\t\t\tshadowComponent = LightLimitFix::GetShadowLightShadow(light.shadowMapIndex, "
    b"worldPositionWS + (localShadowPosition - input.WorldPosition.xyz), rotationMatrix, 8u, "
    b"sqrt(light.sizeBias), shadowCoverage);\r\n"
    b"\t\t\t\tlightShadow *= shadowComponent;\r\n"
    b"\t\t\t}\r\n"
    b"\t\t}\r\n"
    b"}\r\n"
)


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def main():
    patched = overlay.patch_receiver(LIGHTING)
    require(b'#include "DBL/OpenShaders225DBL.hlsli"' in patched, "Overlay include missing")
    require(patched.index(b"OpenShaders225DBL.hlsli") > patched.index(b"register(t14);"),
            "Overlay include must follow the shadow mask declaration")
    call = (b"lightShadow *= DBLOpenPointTransmission(light.positionWS[eyeIndex].xyz + "
            b"worldPositionOffset, light.radius, int2(input.Position.xy));")
    require(call in patched, "The transmission call must use the per-eye light position")
    require(patched.index(call) > patched.index(b"lightShadow *= shadowComponent;"),
            "DBL's transmission must apply after Open Shaders' own shadow")
    require(b"\r\n" in patched and b"\n" not in patched.replace(b"\r\n", b""), "Line endings changed")

    for broken, reason in (
        (patched, "patching an already patched shader"),
        (LIGHTING.replace(b"register(t14)", b"register(t13)"), "a shader without the shadow mask declaration"),
        (LIGHTING.replace(b"lightShadow *= shadowComponent;", b"lightShadow = shadowComponent;"),
         "a receiver of another shape"),
    ):
        try:
            overlay.patch_receiver(broken)
        except ValueError:
            continue
        raise AssertionError("Accepted " + reason)
    print("PASS: Open Shaders 2.26 style receiver patched with the per-eye light; unsupported shaders refused")


if __name__ == "__main__":
    main()
