#pragma once

// Skyrim VR: DBL's Open Shaders receiver overlay slots and the receiver gate.

// The overlay's transmission texture slot in VR; the receiver light buffer
// follows it. Must match OpenShaders225DBL.hlsli's VR registers. Open Shaders
// 2.26 uses the SE/AE slots, t115 and t116, for Physical Sky and View Medium.
constexpr unsigned VROpenReceiverSlot = 100;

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
