#pragma once

// Skyrim VR with Open Shaders: choosing lights without the engine's shadow mask.
//
// Open Shaders draws point-light shadows in its own atlas. The engine mask that
// DBL reads elsewhere then holds 1 in its first channel and 0 in the others,
// whichever lights they belong to, so it cannot tell whether a light reaches a
// bottle. These rules stand in for it.

#include <cstddef>
#include <span>

// Window lights from interior lighting mods cover the whole cell (a radius of
// about 250,000 units) although walls keep them from most of it. By day they
// outshine a hearth everywhere. No hearth, candle or lantern comes near this.
constexpr float roomWideLightRadius = 20000.f;

// How much a shadow-casting light counts. A room-wide light is used only where
// no ordinary light gives a bottle noticeable light.
constexpr float AtlasLightWeight(float radius)
{
    return radius > roomWideLightRadius ? .01f : 1.f;
}

struct AtlasLight
{
    const void* source{};    // compared, never dereferenced
    float radius{};          // world units
    float distance{};        // from the bottle, world units
    float brightness{};
    bool castsShadow{};
};

// The light for a bottle's caustic: the one its glass shadow uses, if that
// reaches the bottle, so the two agree and a flickering hearth does not trade
// places with another light from frame to frame. Otherwise the shadow-casting
// light that counts most. lights.size() if there is none.
constexpr std::size_t PickAtlasCausticLight(std::span<const AtlasLight> lights, const void* shadowLight)
{
    std::size_t best = lights.size();
    float bestValue = 0;
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const auto& light = lights[i];
        if (!light.castsShadow || !(light.radius > 0) || !(light.distance < light.radius) || !(light.brightness > 0))
            continue;
        if (shadowLight && light.source == shadowLight)
            return i;
        const float q = light.distance / light.radius;
        const float value = light.brightness * (1 - q * q) * AtlasLightWeight(light.radius);
        if (value > bestValue) {
            bestValue = value;
            best = i;
        }
    }
    return best;
}
