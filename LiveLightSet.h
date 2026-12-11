#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

// A draw's light list can still name a light the scene has already released.
// A Responsive Grounds debris draw kept one, and reading it crashed. The scene's
// own light arrays hold a reference to every light in them, so a light listed
// there this frame is safe to read. Built once per frame, then each check is a
// binary search.
template<class Light>
class LiveLightSet {
public:
    // fill(add) calls add(light) for every light the scene holds.
    template<class Fill>
    void Refresh(uint64_t frame,Fill&& fill){
        if(frame==built)return;
        built=frame;
        lights.clear();
        fill([this](const Light* light){if(light)lights.push_back(light);});
        std::sort(lights.begin(),lights.end());
        lights.erase(std::unique(lights.begin(),lights.end()),lights.end());
    }
    bool Holds(const Light* light) const {
        return light&&std::binary_search(lights.begin(),lights.end(),light);
    }
    size_t Size() const { return lights.size(); }

private:
    std::vector<const Light*> lights;
    uint64_t built=~0ull;
};
