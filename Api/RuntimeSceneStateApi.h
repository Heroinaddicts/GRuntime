#pragma once
#include "GRuntimeApi.h"
#include <map>
#include <span>

namespace GRuntime {
// Animator, skin, surface and driver links use ObjectID. Script slots use scene-local FileIDs.
enum class SceneReferenceKind { ObjectID, ObjectFileID, ComponentFileID };
using SceneReferenceMapper = std::function<std::uint64_t(SceneReferenceKind,std::uint64_t)>;
// Owned values. Data is one current BinaryValueLE1 component, including
// resource references, never the referenced assets. FileID 0 means unbound.
// Components[i].Type == node.GetComponentAt(i)->GetTypeName(). Data contains
// authored settings (including script fields), NOT live animation clocks or
// parameters. Read those separately via IAnimatorComponent::GetPlaybackState
// (Parameters on layer 0) and GetClipPlaybackState. No implicit filtering.
// Animation and renderer links inside Data use source ObjectIDs. Script
// links use FileIDs. No component's own FileID is embedded inside Data.
struct SceneComponentState {
    std::string Type;
    std::uint64_t FileID = 0;
    std::vector<std::uint8_t> Data;
};
struct SceneNodeState {
    std::uint64_t ObjectID = 0, ParentID = 0, FileID = 0, TagID = 0;
    std::uint32_t SiblingIndex = 0;
    std::string Name;
    bool Active = true;
    std::uint8_t Layer = 0;
    StaticFlags Static = StaticFlags::None;
    std::vector<SceneComponentState> Components; // Includes local Transform.
};
// Borrow via dynamic_cast<IRuntimeSceneState*>(&runtime). Owner thread only.
// Read in caller order, no retained pointers, output unchanged on failure.
// Include the scene root (ParentID 0) explicitly. Scene-wide environment and
// main camera use IScene. Observe subsequent edits via IRuntimeListener and
// RegisterObjectPropertyObserver, without a persistent snapshot in Runtime.
class GRUNTIME_PUBLIC_TYPE IRuntimeSceneState {
public:
    virtual ~IRuntimeSceneState() = default;
    virtual bool ReadSceneNodes(IScene*,std::span<const std::uint64_t> objectIDs,
        std::vector<SceneNodeState>& output,std::string& error) const = 0;
    // Synchronous, never stores mapper. Returning zero clears nullable script
    // slots and rejects missing bound animation or renderer targets. Failure leaves state
    // unchanged. Remap owner/FileID separately. To omit a component (including
    // a script), erase it from Components before handing the values onward.
    virtual bool RemapSceneComponentReferences(SceneComponentState& state,
        const SceneReferenceMapper& mapper,std::string& error) const = 0;
    // Validate and read the script declaration before accepting an external
    // type label. Non-script or malformed input fails without changing typeID.
    virtual bool GetSceneComponentScriptType(const SceneComponentState& state,
        std::string& typeID,std::string& error) const = 0;
    // Optional, owner thread. Checks referenced assets against the current
    // provider's memory index without loading them. Script declaration Source
    // is a code identity, checked via the script registry. No implicit check
    // on capture, ordinary creation or WriteSceneNodes.
    virtual bool ValidateSceneComponentResources(const SceneComponentState& state,
        std::string& error) const = 0;
    // Idle Runtime, inside caller-owned construction. Create the scene and
    // shells first. Map source InstanceIDs (including scene) to target IDs.
    // Submit parents before children, Animator before skins. Surface sources and
    // driver Animators must already exist or belong to this batch. Unlisted
    // components are retained. Omitting Transform preserves its current TRS.
    // Remove unwanted components explicitly via
    // IGameObject::RemoveComponentInstance (except the intrinsic Transform).
    // On failure completed counts the full prefix,
    // discard the partial candidate before EndConstruction.
    virtual bool WriteSceneNodes(IScene*,std::span<const SceneNodeState> nodes,
        const std::map<std::uint64_t,std::uint64_t>& objectIDs,
        std::size_t& completed,std::string& error) = 0;
    // Owner thread, including before a scene or execution session exists.
    // Validate one component and replace output with owned, distinct direct
    // references (Guid, LocalID). Includes nested script resource values,
    // excludes script code Source and unbound slots. No provider access,
    // I/O, physics or dependency expansion. Failure leaves output unchanged.
    virtual bool CollectSceneComponentResources(const SceneComponentState& state,
        std::vector<ResourceReference>& output,std::string& error) const = 0;
};
}
