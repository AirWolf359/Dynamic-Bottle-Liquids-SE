#include "VRAtlasLights.h"
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

// Values logged in the Bannered Mare with Open Shaders 2.28.
constexpr float hearthRadius = 1234, windowRadius = 249857, noon = 6.88f, overcast = 2.8f;
int hearth, window, secondWindow, candle;

std::array<AtlasLight, 4> room(float daylight, float hearthBrightness)
{
    return { { { &window, windowRadius, 1200, daylight, true }, { &hearth, hearthRadius, 260, hearthBrightness, true },
        { &secondWindow, windowRadius, 1100, daylight, true }, { &candle, 500, 100, 9, false } } };
}
}

int main()
{
    try {
        for (const float daylight : { .8f, overcast, noon })
            require(PickAtlasCausticLight(room(daylight, 2.87f), nullptr) == 1, "A window light beat the hearth");

        // The hearth's flicker crosses an overcast window's brightness.
        for (float flicker = 2.6f; flicker < 3.f; flicker += .01f)
            require(PickAtlasCausticLight(room(overcast, flicker), &hearth) == 1, "The caustic changed lights as the hearth flickered");

        auto lights = room(noon, 2.87f);
        require(PickAtlasCausticLight(lights, &window) == 0, "The caustic did not follow the glass shadow's light");
        require(PickAtlasCausticLight(lights, &candle) == 1, "A light without shadows was used");

        lights[1].distance = hearthRadius + 1;
        require(PickAtlasCausticLight(lights, &hearth) != 1, "Used a light that does not reach the bottle");
        require(PickAtlasCausticLight(lights, &hearth) == 2, "A window alone should still light a bottle");

        lights[1].castsShadow = lights[0].castsShadow = lights[2].castsShadow = false;
        require(PickAtlasCausticLight(lights, &hearth) == lights.size(), "Picked a light when none casts shadows");
        require(PickAtlasCausticLight({}, nullptr) == 0, "Picked a light from an empty list");
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    std::cout << "PASS: Open Shaders light choice\n";
}
