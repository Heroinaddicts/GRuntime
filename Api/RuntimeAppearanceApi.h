#pragma once
#include "Math/Color.h"
#include "Math/Vector2.h"
#include "Math/Vector4.h"
#include "ResourceReference.h"
#include "RuntimeMorphData.h"
#include "RuntimeMorphDriver.h"
#include "RuntimeSurfaceData.h"
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace GRuntime {
// The channel ID is authored. The remaining fields are runtime-only and
// invalidate a token on mesh rebinding, reimport, or cross-instance use.
struct MorphHandle {
    MorphChannelID ID = 0;
    std::uint64_t Owner = 0, Layout = 0;
    bool operator==(const MorphHandle&) const = default;
};
struct MorphChannelInfo {
    MorphChannelID ID = 0;
    std::string Name;
    float MinWeight = 0, MaxWeight = 1, DefaultWeight = 0;
    std::vector<float> Targets;
    MorphEvaluationMode Mode = MorphEvaluationMode::Clamped;
};
enum class MorphLayer : std::uint8_t { Base, LiveDelta };
enum class MorphSource : std::uint8_t { Base, LiveDelta, Evaluated };
struct MorphWrite {
    MorphHandle Handle;
    float Value = 0;
};
using MaterialValue = std::variant<float, std::int32_t, std::uint32_t, Vector2, Vector3, Vector4, Color, ResourceReference>;
struct MaterialOverride {
    std::uint32_t Slot = 0;
    std::string Name;
    MaterialValue Value;
};
struct RendererDefaults {
    std::vector<MorphWeight> Weights;
    std::vector<MaterialOverride> Materials;
};
struct RendererAppearanceSnapshot {
    std::uint64_t Revision = 0;
    std::vector<MorphWeight> Weights; // absolute, sorted by ID, absent means asset default
    std::vector<MaterialOverride> Materials; // resolved author + instance, sorted by slot and name
};
struct BoneRemap {
    std::string MeshPath, SkeletonPath;
    bool operator==(const BoneRemap&) const = default;
};

// Borrowed only during the call. IDs are live, local to one scene. A present
// field replaces that whole set. Absence leaves the existing set untouched.
struct RenderPartChange {
    std::uint64_t ObjectID = 0;
    std::optional<ResourceReference> Mesh;
    std::optional<std::vector<ResourceReference>> Materials;
    std::optional<bool> Visible;
    std::optional<std::uint64_t> AnimatorObjectID;
    std::optional<std::vector<BoneRemap>> Remap;
    std::optional<std::vector<MorphWeight>> Base, LiveDelta;
    std::optional<std::vector<MaterialOverride>> Overrides;
    std::optional<RendererDefaults> Defaults; // authoring only, independent of transient Base/LiveDelta
    // Rebinding defaults to dropping inputs for the changed resource.
    // Inheritance is strict and requires the same identities and types.
    bool PreserveOverrides = false;
    // Omitted keeps the binding. A present, empty value explicitly clears it.
    // Surface coordinates refer to the common rest space before skinning.
    std::optional<SurfaceBinding> Surface;
    std::optional<MorphDriverSet> Drivers;
    // Optional worker validation for this Surface. Mismatched snapshots fail
    // the batch without triggering a synchronous read on the owner thread.
    std::shared_ptr<const class SurfaceValidation> PreparedSurface{};
};
struct RenderChangeSet;
struct RenderChangeTicket {
    std::uint64_t Scene = 0, Request = 0;
    bool operator==(const RenderChangeTicket&) const = default;
};
enum class RenderChangeState : std::uint8_t { Pending, Ready, Committed, Cancelled, Failed, Superseded };
struct RenderChangeEvent {
    RenderChangeTicket Ticket;
    RenderChangeState State=RenderChangeState::Pending;
    std::string Error;
};
}
