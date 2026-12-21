#pragma once

namespace GRuntime {
struct MeshRenderData;

// Builds a static vegetation draw mesh. Level 1 is the middle distance and
// level 2 the far distance. On failure the caller retains its previous mesh.
bool BuildVegetationLOD(const MeshRenderData& source, unsigned level, MeshRenderData& output);
}
