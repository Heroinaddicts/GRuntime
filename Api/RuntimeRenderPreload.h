#pragma once
#include "ResourceReference.h"
#include "RuntimeTypeVisibility.h"
#include <span>
#include <string>

namespace GRuntime {

// VegetationMesh also prepares the renderer's applicable derived levels.
// Material includes its active texture slots and any referenced shader.
enum class RenderPreloadKind { Mesh, VegetationMesh, Material, Texture };

struct RenderPreloadItem {
    RenderPreloadKind Kind;
    ResourceReference Resource;
};

// Optional extension discovered by dynamic_cast on IGRuntime. A request
// belongs to the current provider and requires a live viewport using it.
// The caller chooses the resources. No scene nodes or drawables are created.
class GRUNTIME_PUBLIC_TYPE IRenderResourcePreloader {
public:
    virtual ~IRenderResourcePreloader()=default;
    // Owner thread only, including script callbacks. Success means that the
    // items were copied and queued, not that loading or upload has finished.
    // A malformed or empty batch is rejected in full. Repeated identities are
    // merged, and VegetationMesh covers Mesh for the same resource.
    // The next drawable scene frame for this provider prepares the current
    // revisions before drawing. Consult that viewport's diagnostics for errors.
    // Replacing the provider or closing its final viewport cancels pending work.
    // Cached resources share normal viewport lifetimes, not a physical VRAM lock.
    virtual bool RequestRenderPreload(std::span<const RenderPreloadItem> items,std::string& error)=0;
};

}
