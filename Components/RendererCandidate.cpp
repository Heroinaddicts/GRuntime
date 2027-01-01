#include "RendererCandidate.h"
#include "ComponentFactory.h"
#include "MeshComponent.h"
#include "SkinnedMeshRendererComponent.h"
#include "AnimatorComponent.h"
#include "Scene.h"
#include "RuntimeMath.h"
#include "Api/RuntimeMaterialOverrides.h"
#include <algorithm>
#include <set>

namespace GRuntime {
namespace {
bool ValidateSkin(Runtime& runtime,Scene& scene,const MeshLayout& mesh,std::uint64_t animatorID,
                  std::vector<BoneRemap>& remap,std::string& error) {
    auto* node=runtime.Find(animatorID);
    auto* animator=node && runtime.IsInScene(node) && node->GetScene()==&scene ?
        node->Object->GetComponent<IAnimatorComponent>():nullptr;
    if (!animator) {error="Missing or foreign skin Animator "+std::to_string(animatorID);return false;}
    std::sort(remap.begin(),remap.end(),[](const auto& a,const auto& b){return a.MeshPath<b.MeshPath;});
    std::set<std::string> sources,targets;
    for (const auto& m : remap) {
        if (m.MeshPath.empty() || m.SkeletonPath.empty() || !sources.insert(m.MeshPath).second) {
            error="Invalid or duplicated bone mapping: "+m.MeshPath;return false;
        }
    }
    const SkeletonData* skeleton=nullptr;
    if (!animator->GetSkeleton().Guid.empty()) {
        skeleton=runtime.GetAnimationResources().Skeleton(animator->GetSkeleton(),error);
        if (!skeleton) return false;
    }
    std::map<std::string,std::size_t> indices;
    std::vector<Mat4d> reference;
    if (skeleton) {
        reference.reserve(skeleton->Nodes.size());
        for (const auto& n : skeleton->Nodes) {
            if (!indices.emplace(n.Path,reference.size()).second || n.Parent < -1 ||
                (n.Parent>=0 && std::size_t(n.Parent)>=reference.size())) {
                error="Invalid skeleton hierarchy at "+n.Path;return false;
            }
            const auto& t=n.Transform;
            const auto local=RuntimeMath::ComposeTRSd(t.Position,t.Rotation,t.Scale);
            reference.push_back(n.Parent<0 ? local : reference[n.Parent]*local);
        }
    }
    std::optional<Mat4d> meshSpace;
    std::map<std::string,std::size_t> joints;
    for (const auto& bone : mesh.Bones) {
        const auto mapping=std::lower_bound(remap.begin(),remap.end(),bone.NodePath,
            [](const auto& m,const auto& path){return m.MeshPath<path;});
        const auto& path=mapping!=remap.end() && mapping->MeshPath==bone.NodePath ? mapping->SkeletonPath:bone.NodePath;
        sources.erase(bone.NodePath);
        std::uint64_t object=0;
        Mat4 inverse;
        if (path.empty() || !targets.insert(path).second || !animator->ResolveBone(path,object) ||
            !RuntimeMath::TryInverseAffine(bone.InverseBindMatrix,inverse)) {
            error="Missing, duplicate or singular skin binding: "+path;return false;
        }
        if (!skeleton) continue;
        const auto target=indices.find(path);
        if (target==indices.end()) {error="Unknown reference bone "+path;return false;}
        const auto bind=reference[target->second]*bone.InverseBindMatrix;
        if (!RuntimeMath::IsFinite(bind)) {error="Non-finite skin binding "+path;return false;}
        if (!meshSpace) meshSpace=bind;
        for (int i=0;i<16;++i) {
            const double tolerance=2e-4*std::max({1.0,std::abs(bind.Data[i]),std::abs(meshSpace->Data[i])});
            if (std::abs(meshSpace->Data[i]-bind.Data[i])>tolerance) {
                error="Inconsistent reference space at "+path;return false;
            }
        }
        joints.emplace(bone.NodePath,target->second);
    }
    if (!sources.empty()) {error="Bone remap source not present in mesh: "+*sources.begin();return false;}
    // The subset may skip intermediate bones, but a mapped ancestor must
    // still be an ancestor. Names at the end of a path carry no identity.
    for (const auto& [path,index] : joints) {
        for (auto slash=path.rfind('/');slash!=std::string::npos && slash;slash=path.rfind('/',slash-1)) {
            const auto parent=joints.find(path.substr(0,slash));
            if (parent==joints.end()) continue;
            auto ancestor=skeleton->Nodes[index].Parent;
            while (ancestor>=0 && std::size_t(ancestor)!=parent->second) ancestor=skeleton->Nodes[ancestor].Parent;
            if (ancestor<0) {error="Incompatible skin hierarchy at "+path;return false;}
            break;
        }
    }
    return true;
}
}

bool RendererCandidate::Prepare(Runtime& runtime,Scene& scene,const RenderPartChange& change,std::string& error) {
    auto* object=runtime.Find(change.ObjectID);
    if (!object || !runtime.IsInScene(object) || object->GetScene()!=&scene || object->Object==&scene) {
        error="Render part is outside this scene";return false;
    }
    Mesh=dynamic_cast<MeshComponent*>(object->Object->GetComponent<IMeshComponent>());
    Renderer=dynamic_cast<MeshRendererComponent*>(object->Object->GetComponent<IMeshRendererComponent>());
    Skin=dynamic_cast<SkinnedMeshRendererComponent*>(object->Object->GetComponent<ISkinnedMeshRendererComponent>());
    if (!Renderer || (change.Mesh && !Mesh) || ((change.AnimatorObjectID || change.Remap) && !Skin)) {
        error="Required component missing on "+object->Name;return false;
    }
    if (Renderer->_EvaluatingMorphDrivers) {error="Cannot replace a renderer during driver evaluation";return false;}
    PreparedSurface=change.PreparedSurface.get();
    if (PreparedSurface && (!change.Surface || !change.Surface->Data)) {
        error="Prepared surface requires an explicit, non-empty binding";return false;
    }
    if (change.Surface) {
        const auto& binding=*change.Surface;
        if (bool(binding.SourceObjectID)!=bool(binding.Data)) {
            error="Surface binding needs both source and data";return false;
        }
        if (binding.Data) Surface=std::make_unique<SurfaceBinding>(binding);
        SurfaceChanged=bool(Surface)||bool(Renderer->_Surface);
    }
    auto& resources=runtime.AppearanceCache();
    MeshRef=change.Mesh ? *change.Mesh : (Mesh?Mesh->_Mesh:ResourceReference{});
    Materials=change.Materials ? *change.Materials : Renderer->_Materials;
    Visible=change.Visible.value_or(Renderer->_Visible);
    VisibilityChanged=Visible!=Renderer->_Visible;
    MeshChanged=Mesh && MeshRef!=Mesh->_Mesh;
    MaterialsChanged=Materials!=Renderer->_Materials;
    if (Materials.size()>1024) {error="Too many material slots";return false;}
    AnimatorID=change.AnimatorObjectID.value_or(Skin ? Skin->_AnimatorID:0);
    if (change.Remap) Remap=*change.Remap;
    else if (Skin && (!MeshChanged || change.PreserveOverrides)) Remap=Skin->_Remap;
    const auto* previous=Renderer->_Appearance.get();
    const bool retainWeights=previous && (!previous->Base.empty() || !previous->Live.empty() ||
        !previous->Animation.empty() || (!change.Defaults && !previous->Defaults.Weights.empty()));
    const bool needsGeometry=change.Mesh || change.Remap || change.AnimatorObjectID || retainWeights ||
        (change.Drivers ? !change.Drivers->Drivers.empty() : previous && previous->Drivers) ||
        (change.Materials && !MeshRef.Guid.empty()) ||
        (change.Base && !change.Base->empty()) || (change.LiveDelta && !change.LiveDelta->empty()) ||
        (change.Defaults && !change.Defaults->Weights.empty());
    if (needsGeometry) {
        Geometry=resources.GetMesh(MeshRef,error);
        if (!Geometry) return false;
        if (Geometry->MaterialSlots>Materials.size() && Geometry->MaterialSlots>1) {
            error="Material table does not cover mesh sections";return false;
        }
        if (!Geometry->Bones.empty() && !Skin) {error="Skinned mesh requires a skin binding";return false;}
        if (Skin && (MeshChanged || change.AnimatorObjectID || change.Remap)) {
            if (!AnimatorID && !Remap.empty()) {error="A bone remap needs an Animator";return false;}
            if (!Geometry->Bones.empty() && !AnimatorID && (MeshChanged || Skin->_SkinPose.empty())) {
                error="A skinned replacement needs a bound Animator";return false;
            }
            if (AnimatorID && !ValidateSkin(runtime,scene,*Geometry,AnimatorID,Remap,error)) return false;
        }
    }
    SkinChanged=Skin && (AnimatorID!=Skin->_AnimatorID || Remap!=Skin->_Remap);
    if (change.Materials || MeshChanged) {
        for (const auto& ref : Materials) {
            auto surface=resources.GetMaterial(ref,error);
            if (!surface) return false;
            if (surface->NeedsTangent && Geometry && !Geometry->HasTangents) {
                error="Material requires a tangent stream on mesh "+MeshRef.Guid;return false;
            }
            Surfaces.push_back(std::move(surface));
        }
    }
    if (!Renderer->_Appearance && !needsGeometry && !change.Defaults && !change.Base && !change.LiveDelta && !change.Overrides && !change.Drivers)
        return true;
    Appearance=Renderer->_Appearance ? std::make_unique<RendererAppearance>(*Renderer->_Appearance)
                                     : std::make_unique<RendererAppearance>();
    auto& a=*Appearance;
    a.Error.clear();
    if (MeshChanged && !change.PreserveOverrides) {
        a.InvalidateMesh();
        a.Overrides.clear();
        a.Defaults.Materials.clear();
    }
    if (MaterialsChanged && !change.PreserveOverrides) {
        const auto changed=[&](const auto& item){
            return item.Slot>=Materials.size() || item.Slot>=Renderer->_Materials.size() ||
                Materials[item.Slot]!=Renderer->_Materials[item.Slot];
        };
        std::erase_if(a.Overrides,changed);
        std::erase_if(a.Defaults.Materials,changed);
    }
    if (change.Defaults) a.Defaults=*change.Defaults;
    if (change.Base) a.Base=*change.Base;
    if (change.LiveDelta) a.Live=*change.LiveDelta;
    if (change.Overrides) a.Overrides=*change.Overrides;
    if (change.Drivers) a.Drivers.reset();
    if (needsGeometry && !a.BindMesh(resources,MeshRef,true)) {error=a.Error;return false;}
    if (!a.CheckWeights(a.Defaults.Weights) || !a.CheckWeights(a.Base) || !a.CheckWeights(a.Live)) {
        error=a.Error;return false;
    }
    // Binding a skeleton, restoring a remap or changing weights is also
    // supported on a logic-only host with no display asset provider.
    if ((change.Defaults || change.Overrides || change.Materials || MeshChanged) &&
        (!a.CheckMaterials(resources,Materials,a.Defaults.Materials) ||
         !a.CheckMaterials(resources,Materials,a.Overrides))) {error=a.Error;return false;}
    a.PruneBindings();
    if (change.Defaults) {
        const auto& defaults=a.Defaults;
        DefaultsChanged=previous ?
            (previous->Defaults.Weights!=defaults.Weights ||
             !std::equal(defaults.Materials.begin(),defaults.Materials.end(),previous->Defaults.Materials.begin(),
                         previous->Defaults.Materials.end(),[](const auto& u,const auto& v) {
                             return u.Slot==v.Slot && u.Name==v.Name && SameMaterialValue(u.Value,v.Value);
                         })) : (!defaults.Materials.empty() || !defaults.Weights.empty());
    }
    if ((change.Drivers || a.Drivers) &&
        !a.PrepareDrivers(runtime,scene,change.Drivers ? &*change.Drivers : nullptr,error)) return false;
    DriversChanged=(previous ? previous->Drivers.get() : nullptr)!=a.Drivers.get();
    AppearanceChanged=a.Compose();
    return true;
}

// While staged, the component holds the candidate and Appearance the old state.
bool RendererCandidate::RefreshDrivers(Runtime& runtime,Scene& scene,std::string& error) {
    auto* current=Renderer->_Appearance.get();
    if (!current || !current->Drivers) return true;
    if (!current->EvaluateDrivers(runtime,scene,error)) return false;
    AppearanceChanged|=current->Compose();
    return true;
}

void RendererCandidate::SwapInputs() {
    if (SurfaceChanged) Surface.swap(Renderer->_Surface);
    if (MeshChanged) std::swap(MeshRef,Mesh->_Mesh);
    if (MaterialsChanged) Materials.swap(Renderer->_Materials);
    if (VisibilityChanged) std::swap(Visible,Renderer->_Visible);
    if (SkinChanged) {
        Remap.swap(Skin->_Remap);
        std::swap(AnimatorID,Skin->_AnimatorID);
    }
    Appearance.swap(Renderer->_Appearance);
}
void RendererCandidate::Publish(Runtime& runtime) {
    auto* object=Renderer->GetGameObject();
    if (MeshChanged) {
        Mesh->_Bounds={};
        if (Skin) {Skin->_SkinPose.clear();++Skin->_SkinPoseRevision;Skin->_SkinBoundsMeshIdentity=0;}
        NotifyComponentChanged(object,Mesh);
    }
    if (SkinChanged) {
        runtime.SetSkinAnimatorReference(object->GetInstanceID(),AnimatorID,Skin->_AnimatorID);
        NotifyComponentChanged(object,Skin);
    }
    if (MaterialsChanged || VisibilityChanged || DefaultsChanged || SurfaceChanged || DriversChanged)
        NotifyComponentChanged(object,Renderer,!VisibilityChanged);
    else if (AppearanceChanged && !MeshChanged)
        static_cast<Scene*>(object->GetScene())->InvalidateRenderSnapshot(object->GetInstanceID(),RenderObjectChangeKind::Renderer);
}
}
