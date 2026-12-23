#include "VRInventoryModels.h"
#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

using namespace vrinventory;

struct Manager
{
    std::array<std::uint8_t, 0x270> bytes{};

    template <class T> void put(std::size_t offset, T value) { std::memcpy(bytes.data() + offset, &value, sizeof value); }
    void inlineModels(std::uint32_t count)
    {
        put(flagsOffset, inlineFlag);
        put(sizeOffset, count);
    }
};

int bottle, shelf, other;
}

int main()
{
    try {
        // Laid out as the 2026-12-23 game log showed it: inline, up to 7 models.
        Manager inventory;
        inventory.inlineModels(2);
        inventory.put(dataOffset + modelOffset, &shelf);
        inventory.put(dataOffset + entrySize + modelOffset, &bottle);
        require(IsModel(inventory.bytes.data(), &bottle), "The newest model was not found");
        require(IsModel(inventory.bytes.data(), &shelf), "An older model was not found");
        require(!IsModel(inventory.bytes.data(), &other), "A world object counted as the preview");
        require(!IsModel(inventory.bytes.data(), nullptr), "A null node matched");
        require(!IsModel(nullptr, &bottle), "No manager matched");

        // Entries past the count are stale.
        inventory.inlineModels(1);
        require(!IsModel(inventory.bytes.data(), &bottle), "Read past the model count");

        inventory.inlineModels(0);
        require(!IsModel(inventory.bytes.data(), &shelf), "An empty list matched");

        // An inline list cannot hold more than 7; a larger count is not this layout.
        inventory.inlineModels(8);
        require(!IsModel(inventory.bytes.data(), &shelf), "Trusted an inline count past its capacity");

        // More than 7 models move to the heap.
        std::vector<std::uint8_t> heap(entrySize * 9);
        const void* last = &bottle;
        std::memcpy(heap.data() + 8 * entrySize + modelOffset, &last, sizeof last);
        Manager spilled;
        spilled.put(flagsOffset, std::uint32_t{ 9 });
        spilled.put(dataOffset, heap.data());
        spilled.put(sizeOffset, std::uint32_t{ 9 });
        require(IsModel(spilled.bytes.data(), &bottle), "A model in the heap list was not found");

        spilled.put(dataOffset, static_cast<std::uint8_t*>(nullptr));
        require(!IsModel(spilled.bytes.data(), &bottle), "Followed a null heap list");

        spilled.put(dataOffset, heap.data());
        spilled.put(sizeOffset, maxModels + 1);
        require(!IsModel(spilled.bytes.data(), &bottle), "Trusted an implausible model count");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    std::cout << "VR inventory model tests passed\n";
    return 0;
}
