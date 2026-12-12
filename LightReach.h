#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

// Skyrim VR: how far each shadowed light reaches a bottle, read from the
// engine's shadow mask a few frames late. A light's mask channel is dark where
// walls block it, so a window light with a room-wide range can reach a
// bottle not at all. Bodies and lights are only compared, never dereferenced.
template<class Body, class Light, std::size_t Size = 64>
class LightReachTable
{
public:
    // A reading older than this no longer describes the bottle.
    static constexpr std::uint64_t maxAge = 30;

    struct Sample
    {
        const Body* body{};
        std::uint64_t frame{};
        std::array<const Light*, 4> lights{};  // the light on each mask channel
        std::array<float, 4> reach{};          // the mask value; negative if unseen
    };

    void Store(const Sample& sample)
    {
        if (!sample.body)
            return;
        Sample* slot = nullptr;
        for (auto& entry : entries) {
            if (entry.body == sample.body) {
                if (entry.frame > sample.frame)
                    return;
                slot = &entry;
                break;
            }
        }
        if (!slot)
            slot = &*std::min_element(entries.begin(), entries.end(),
                [](const Sample& a, const Sample& b) { return Age(a) < Age(b); });
        *slot = sample;
    }

    std::optional<float> Reach(const Body* body, const Light* light, std::uint64_t now) const
    {
        if (!body || !light)
            return std::nullopt;
        for (const auto& entry : entries) {
            if (entry.body != body)
                continue;
            if (entry.frame > now || now - entry.frame > maxAge)
                return std::nullopt;
            for (std::size_t c = 0; c < 4; ++c)
                if (entry.lights[c] == light && entry.reach[c] >= 0)
                    return entry.reach[c];
            return std::nullopt;
        }
        return std::nullopt;
    }

    // Whether the body was probed within the last `age` frames, read back or not.
    bool ProbedWithin(const Body* body, std::uint64_t now, std::uint64_t age) const
    {
        for (const auto& entry : probed)
            if (entry.body == body)
                return entry.frame <= now && now - entry.frame <= age;
        return false;
    }

    void MarkProbed(const Body* body, std::uint64_t frame)
    {
        auto* slot = &*std::min_element(probed.begin(), probed.end(),
            [](const Probe& a, const Probe& b) { return (a.body ? a.frame + 1 : 0) < (b.body ? b.frame + 1 : 0); });
        for (auto& entry : probed)
            if (entry.body == body) {
                slot = &entry;
                break;
            }
        *slot = { body, frame };
    }

    void Clear()
    {
        entries = {};
        probed = {};
    }

private:
    // Empty entries first, then the oldest.
    static std::uint64_t Age(const Sample& s) { return s.body ? s.frame + 1 : 0; }

    struct Probe
    {
        const Body* body{};
        std::uint64_t frame{};
    };
    std::array<Sample, Size> entries{};
    std::array<Probe, Size> probed{};
};

// Skyrim VR: caustic slots for the bottles nearest the player. The engine's
// draw order decides which bottle asks first, and bottles hidden in crates or
// on another floor still draw, so first come first served let distant bottles
// take every slot. Keep the slots of the previous frame's nearest bottles
// free until they have asked.
template<class Body, std::size_t Slots, std::size_t Capacity = 64>
class NearestSlots
{
public:
    // A bottle asks for a caustic slot. `used` is the number already taken
    // this frame.
    bool Allow(const Body* body, float distance, std::uint64_t frame, std::size_t used)
    {
        Roll(frame);
        Remember(body, distance);
        if (used >= Slots)
            return false;
        bool reserved = false;
        std::size_t waiting = 0;
        for (std::size_t i = 0; i < reservedCount; ++i) {
            if (this->reserved[i].body == body) {
                reserved = true;
                this->reserved[i].asked = true;
            } else if (!this->reserved[i].asked)
                ++waiting;
        }
        return reserved || used + waiting < Slots;
    }

private:
    struct Attempt
    {
        const Body* body{};
        float distance{};
    };
    struct Reserved
    {
        const Body* body{};
        bool asked{};
    };

    void Roll(std::uint64_t frame)
    {
        if (frame == currentFrame)
            return;
        // Only the frame just before counts; after a gap nothing is reserved.
        reservedCount = 0;
        if (currentFrame != ~std::uint64_t{} && currentFrame + 1 == frame) {
            const auto keep = std::min(attemptCount, Slots);
            std::partial_sort(attempts.begin(), attempts.begin() + keep, attempts.begin() + attemptCount,
                [](const Attempt& a, const Attempt& b) { return a.distance < b.distance; });
            for (std::size_t i = 0; i < keep; ++i)
                reserved[reservedCount++] = { attempts[i].body, false };
        }
        attemptCount = 0;
        currentFrame = frame;
    }

    void Remember(const Body* body, float distance)
    {
        for (std::size_t i = 0; i < attemptCount; ++i)
            if (attempts[i].body == body)
                return;
        if (attemptCount < Capacity) {
            attempts[attemptCount++] = { body, distance };
            return;
        }
        // Full: replace the farthest if this one is nearer.
        auto farthest = std::max_element(attempts.begin(), attempts.end(),
            [](const Attempt& a, const Attempt& b) { return a.distance < b.distance; });
        if (distance < farthest->distance)
            *farthest = { body, distance };
    }

    std::array<Attempt, Capacity> attempts{};
    std::size_t attemptCount = 0;
    std::array<Reserved, Slots> reserved{};
    std::size_t reservedCount = 0;
    std::uint64_t currentFrame = ~std::uint64_t{};
};
