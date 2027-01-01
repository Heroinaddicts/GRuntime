#pragma once
#include "Api/RuntimeRenderChanges.h"
#include "Api/RuntimeRenderPreload.h"
#include "RendererAppearance.h"

namespace GRuntime {
class MeshComponent;
class SkinnedMeshRendererComponent;
class Scene;
class Runtime;

// Lives only for the duration of a single owner-thread call. A pending
// ticket stores stable IDs and resource revisions, never these pointers.
struct RendererCandidate {
    MeshComponent* Mesh = nullptr;
    MeshRendererComponent* Renderer = nullptr;
    SkinnedMeshRendererComponent* Skin = nullptr;
    ResourceReference MeshRef;
    std::vector<ResourceReference> Materials;
    std::vector<BoneRemap> Remap;
    std::uint64_t AnimatorID = 0;
    bool Visible = true;
    bool MeshChanged = false, MaterialsChanged = false, SkinChanged = false;
    bool VisibilityChanged = false, DefaultsChanged = false, AppearanceChanged = false;
    bool SurfaceChanged = false, DriversChanged = false;
    std::unique_ptr<SurfaceBinding> Surface;
    const SurfaceValidation* PreparedSurface = nullptr;
    std::unique_ptr<RendererAppearance> Appearance;
    std::shared_ptr<const MeshLayout> Geometry;
    std::vector<std::shared_ptr<const MaterialLayout>> Surfaces;
    bool Prepare(Runtime&,Scene&,const RenderPartChange&,std::string&);
    bool RefreshDrivers(Runtime&,Scene&,std::string&);
    void SwapInputs();
    void Publish(Runtime&);
};
}
