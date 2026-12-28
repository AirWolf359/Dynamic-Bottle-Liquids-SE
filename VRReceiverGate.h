#pragma once

// Skyrim VR: DBL's Open Shaders receiver overlay slots and the receiver gate.

// The overlay's transmission texture slot in VR; the receiver light buffer
// follows it. Must match OpenShaders225DBL.hlsli's VR registers. Open Shaders
// 2.26 uses the SE/AE slots, t115 and t116, for Physical Sky and View Medium.
constexpr unsigned VROpenReceiverSlot = 100;

// The slots DBL binds for the Open Shaders receiver: the overlay's fixed ones,
// or the ones Shader Bridge gave DBL's DBLOpenReceiver pack.
struct OpenReceiverSlots
{
    unsigned transmission{}, point{};
};
constexpr OpenReceiverSlots VROverlayReceiverSlots{ VROpenReceiverSlot, VROpenReceiverSlot + 1 };

// Shader Bridge answers -1 for a resource without a register. t0 to t15 are
// the game's own textures, which Shader Bridge never hands out.
constexpr bool BridgeReceiverSlotsValid(int transmission, int point)
{
    return transmission >= 16 && transmission < 128 && point >= 16 && point < 128 && transmission != point;
}

// Shader Bridge's PackStatus: 0 unknown (the shader cache was used, so nothing
// was compiled yet this start), 1 injected, 2 left out, 3 skipped (the source
// already had it), 4 not in that file. DBL binds the pack's slots for 0 and 1.
constexpr bool BridgePackMayBeIn(int status)
{
    return status == 0 || status == 1;
}

// Whether a receiver draw can take DBL's see-through bottle shadow.
// Open Shaders (with DBL's receiver overlay) reads the shadow from the
// overlay's slots, and DBL sends the receiver light itself, so the draw needs
// neither the engine's screen shadow mask nor a readable light list.
// The Community Shaders Expanded path replaces the engine's mask at t14 and
// finds the light in Light Limit Fix's list, so it needs both.
constexpr bool VRReceiverMaskUsable(bool openReceiver, bool engineMaskBound, bool lightListReadable)
{
    return openReceiver || (engineMaskBound && lightListReadable);
}
