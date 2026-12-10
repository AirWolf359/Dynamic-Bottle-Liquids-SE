#pragma once

// Skyrim VR: whether a receiver draw can take DBL's see-through bottle shadow.
//
// Open Shaders (with DBL's receiver overlay) reads the shadow from its own
// slots, t115 and t116, and DBL sends the receiver light itself, so the draw
// needs neither the engine's screen shadow mask nor a readable light list.
// The Community Shaders Expanded path replaces the engine's mask at t14 and
// finds the light in Light Limit Fix's list, so it needs both.
constexpr bool VRReceiverMaskUsable(bool openReceiver, bool engineMaskBound, bool lightListReadable)
{
    return openReceiver || (engineMaskBound && lightListReadable);
}
