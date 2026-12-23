#pragma once

// Skyrim VR: the models the inventory preview shows.
//
// CommonLib reads Inventory3DManager's model list with the SE layout, which is
// wrong in VR and once read past the end of the list. VR's own code (address
// library ID 50882) keeps it as a small array:
//   +0x58   flags; bit 31 set = entries stored inline at +0x60
//   +0x60   inline entries, or a pointer to them
//   +0x258  entry count (7 fit inline)
// Each entry is 0x48 bytes with the model's root node at +0x10.

#include <cstdint>
#include <cstring>

namespace vrinventory {
constexpr std::size_t flagsOffset = 0x58, dataOffset = 0x60, sizeOffset = 0x258;
constexpr std::size_t entrySize = 0x48, modelOffset = 0x10;
constexpr std::uint32_t inlineFlag = 0x80000000u, inlineCapacity = 7, maxModels = 32;

// Whether node is one of the preview's model roots. Pointers are compared,
// never dereferenced.
inline bool IsModel(const std::uint8_t* manager, const void* node)
{
    if (!manager || !node)
        return false;
    std::uint32_t size{}, flags{};
    std::memcpy(&size, manager + sizeOffset, sizeof size);
    std::memcpy(&flags, manager + flagsOffset, sizeof flags);
    const bool inlineData = (flags & inlineFlag) != 0;
    if (size == 0 || size > maxModels || (inlineData && size > inlineCapacity))
        return false;
    const std::uint8_t* entries = manager + dataOffset;
    if (!inlineData)
        std::memcpy(&entries, manager + dataOffset, sizeof entries);
    if (!entries)
        return false;
    for (std::uint32_t i = 0; i < size; ++i) {
        const void* model{};
        std::memcpy(&model, entries + i * entrySize + modelOffset, sizeof model);
        if (model == node)
            return true;
    }
    return false;
}
}
