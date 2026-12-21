#pragma once
#include "Api/RuntimeProjectSettings.h"
#include "GPhysics.h"

namespace GRuntime {
// The SDK owns its enum. Keep invalid values invalid at the backend boundary.
constexpr GPhysics::PhysicsBackend NativePhysicsBackend(PhysicsBackend value) {
    static_assert(static_cast<std::uint8_t>(PhysicsBackend::Jolt) ==
                  static_cast<std::uint8_t>(GPhysics::PhysicsBackend::Jolt));
    static_assert(static_cast<std::uint8_t>(PhysicsBackend::PhysX) ==
                  static_cast<std::uint8_t>(GPhysics::PhysicsBackend::PhysX));
    return static_cast<GPhysics::PhysicsBackend>(value);
}
} // namespace GRuntime
