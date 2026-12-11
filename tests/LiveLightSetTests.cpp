#include "LiveLightSet.h"
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
struct Light { int id; };

void require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void checkMembership()
{
    std::array<Light, 4> lights{};
    LiveLightSet<Light> set;
    set.Refresh(1, [&](auto&& add) {
        add(&lights[2]);
        add(nullptr);
        add(&lights[0]);
        add(&lights[2]);  // a light can be in two of the scene's arrays
    });
    require(set.Size() == 2, "Kept a null or duplicate light");
    require(set.Holds(&lights[0]) && set.Holds(&lights[2]), "Missed a light the scene holds");
    require(!set.Holds(&lights[1]) && !set.Holds(&lights[3]), "Accepted a light the scene released");
    require(!set.Holds(nullptr), "Accepted a null light");
}

void checkOncePerFrame()
{
    std::array<Light, 2> lights{};
    LiveLightSet<Light> set;
    int builds = 0;
    const auto first = [&](auto&& add) { ++builds; add(&lights[0]); };
    const auto second = [&](auto&& add) { ++builds; add(&lights[1]); };
    set.Refresh(5, first);
    set.Refresh(5, second);
    require(builds == 1 && set.Holds(&lights[0]) && !set.Holds(&lights[1]), "Rebuilt within a frame");
    set.Refresh(6, second);
    require(builds == 2 && !set.Holds(&lights[0]) && set.Holds(&lights[1]), "Kept last frame's lights");
    set.Refresh(7, [&](auto&&) { ++builds; });
    require(builds == 3 && set.Size() == 0 && !set.Holds(&lights[1]), "Kept lights from an empty scene");
}
}

int main() try
{
    checkMembership();
    checkOncePerFrame();
    return 0;
}
catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
