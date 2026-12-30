#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>

namespace GRuntime {
// Keep the summary with the records it describes. It covers installed bodies,
// including a successfully committed prefix if a later backend operation fails.
template<class Record>
class PhysicsBodyIndex {
    using Storage = std::map<std::uint64_t, Record>;
    using Iterator = typename Storage::iterator;
    Storage _Bodies;
    std::size_t _MovingMeshes = 0;

public:
    auto begin() { return _Bodies.begin(); }
    auto begin() const { return _Bodies.begin(); }
    auto end() { return _Bodies.end(); }
    auto end() const { return _Bodies.end(); }
    auto find(std::uint64_t id) { return _Bodies.find(id); }
    auto find(std::uint64_t id) const { return _Bodies.find(id); }
    const Record& at(std::uint64_t id) const { return _Bodies.at(id); }
    bool HasMovingMesh() const { return _MovingMeshes != 0; }

    // A mesh may have no cooked geometry yet. Track the validated request,
    // even when an empty shape list did not require replacing the backend body.
    void SetMesh(Iterator slot, bool hasMesh) {
        const bool moving = slot->second.ComponentID && hasMesh;
        if (moving == slot->second.MovingMesh) return;
        slot->second.MovingMesh = moving;
        if (moving) ++_MovingMeshes;
        else --_MovingMeshes;
    }

    Iterator Install(std::uint64_t id, Record&& record, bool hasMesh) {
        auto [slot, inserted] = _Bodies.try_emplace(id, std::move(record));
        if (!inserted) {
            record.MovingMesh = slot->second.MovingMesh;
            slot->second = std::move(record);
        }
        SetMesh(slot, hasMesh);
        return slot;
    }

    auto erase(Iterator slot) {
        if (slot->second.MovingMesh) --_MovingMeshes;
        return _Bodies.erase(slot);
    }
};
} // namespace GRuntime
