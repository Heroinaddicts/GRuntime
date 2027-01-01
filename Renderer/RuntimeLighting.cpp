#include "RuntimeRenderer.h"
#include "RuntimeMath.h"
#include "Scene.h"
#include "GRuntime.h"
#include "Components/TransformComponent.h"
#include <algorithm>
#include <cmath>

namespace GRuntime {
namespace {
double Luminance(Color color) {return double(color.R)*.2126+double(color.G)*.7152+double(color.B)*.0722;}
WorldPoint LightPosition(const IGameObject& object) {
    const auto world=object.GetTransform()->GetPresentationWorldMatrix();
    return {world(0,3),world(1,3),world(2,3)};
}
}
bool Renderer::ExtractLights(IScene* scene,std::vector<DirectionalLight>& lights) {
    const auto sceneID=scene->GetInstanceID();
    const auto& runtimeScene=static_cast<const Scene&>(*scene);
    const auto revision=runtimeScene.GetRenderRevision();
    const bool sameStructure=_LightSnapshotKnown&&_LightSceneID==sceneID&&runtimeScene.HasSameRenderStructure(_LightSceneRevision);
    if(sameStructure) {
        std::vector<RenderObjectChange> changes;
        if(_LightSceneRevision==revision||(runtimeScene.GetRenderObjectChanges(_LightSceneRevision,changes)&&
            std::none_of(changes.begin(),changes.end(),[this](const auto& change){
                return change.Kind==RenderObjectChangeKind::Transform&&_LightTransformSources.contains(change.ObjectID);
            }))) {
            _LightSceneRevision=revision;
            Diagnostic(_LightDiagnostic);return true;
        }
    }
    _LightSnapshotKnown=false;lights.clear();_LocalLights.clear();
    ++_LightGeneration;
    const auto diagnosticBefore=_Error.size();
    ++_Statistics.LightSnapshotRebuilds;
    if(!sameStructure) {
        _LightObjectIDs.clear();_LightTransformSources.clear();
        std::vector<IGameObject*> pending{scene};
        while(!pending.empty()) {
            auto* object=pending.back();pending.pop_back();
            for(std::size_t index=object->GetChildCount();index>0;--index)pending.push_back(object->GetChild(index-1));
            if(object->GetComponent<ILightComponent>())_LightObjectIDs.push_back(object->GetInstanceID());
        }
    }
    for(const auto id:_LightObjectIDs) {
        auto* object=_Runtime.QueryGameObject(id);
        if(!object||object->GetScene()!=scene)continue;
        auto* light=object->GetComponent<ILightComponent>();
        if(!light||!object->IsActiveInHierarchy())continue;
        const auto& settings=light->GetSettings();
        if(!settings.Enabled||settings.Intensity==0||!settings.CullingMask)continue;
        // Unity light rays follow local +Z; surface-to-light is local -Z.
        // Presentation rotations exclude ancestor scale, including reflections
        // and zero scales.
        Vector3 direction{0,0,1};
        if(!sameStructure)for(auto* node=object;node;node=node->Parent())
            _LightTransformSources.insert(node->GetInstanceID());
        if(settings.Type!=LightType::Point) {
            Mat4d rotation;
            if(!TransformComponent::GetCurrentWorldRotation(*object,rotation,true))
                return Fail("Invalid light orientation");
            const auto rotated=rotation*Vector4{direction.X,direction.Y,direction.Z,0};
            if(!RuntimeMath::TryNarrow(Vector3d{rotated.X,rotated.Y,rotated.Z},direction))return Fail("Invalid light orientation");
        }
        Color radiance{settings.Color.R*settings.Intensity,settings.Color.G*settings.Intensity,
            settings.Color.B*settings.Intensity,1};
        if(!direction.TryNormalize(direction)||!RuntimeMath::IsFinite(radiance)) {
            Diagnostic("Skipped nonfinite light radiance/orientation: "+object->GetName());continue;
        }
        if(settings.Type==LightType::Directional) {
            lights.push_back({direction*-1,radiance,settings.CullingMask,settings.Shadows,object->GetInstanceID(),
                LightPosition(*object)});
        }else {
            const auto worldPosition=LightPosition(*object);
            const auto position=_Space.Point(worldPosition);
            if(!RuntimeMath::IsFinite(position)){Diagnostic("Skipped nonfinite light position: "+object->GetName());continue;}
            const auto outer=DegreesToRadians(settings.OuterSpotAngleDegrees);
            const auto inner=DegreesToRadians(settings.InnerSpotAngleDegrees);
            _LocalLights.push_back({position,direction,radiance,settings.Type,settings.CullingMask,settings.Range,
                std::cos(inner*.5f),settings.Type==LightType::Spot?std::cos(outer*.5f):-1,outer,
                settings.Shadows,object->GetInstanceID(),light->GetComponentInstanceID(),worldPosition});
        }
    }
    // Highest linear luminance first; hierarchy order resolves exact ties.
    std::stable_sort(lights.begin(),lights.end(),[](const DirectionalLight& left,const DirectionalLight& right){
        return Luminance(left.Radiance)>Luminance(right.Radiance);
    });
    _LightSceneID=sceneID;_LightSceneRevision=revision;
    _LightDiagnostic=_Error.substr(diagnosticBefore);
    if(!_LightDiagnostic.empty()&&_LightDiagnostic.front()=='\n')_LightDiagnostic.erase(0,1);
    _LightSnapshotKnown=true;
    return true;
}

RenderFrustum::Box Renderer::DrawBounds(const DrawObject& object,const MeshGPU& mesh) const {
    if(object.CullBoxKnown)return object.CullBox;
    if(object.Skinned)return {};
    if(mesh.CullBoundsKnown)return {object.Minimum(mesh),object.Maximum(mesh),_Space.RelativeModel(object.WorldModel),object.WindPadding};
    const auto& bounds=mesh.Data.LocalBounds;
    return {bounds.Center-bounds.Extents,bounds.Center+bounds.Extents,_Space.RelativeModel(object.WorldModel),object.WindPadding};
}

Renderer::LitUniform Renderer::MakeLitUniform(const FrameView& view,const PreparedDraw& draw,
    const std::vector<DirectionalLight>& lights) {
    const auto& material=*draw.Material;
    const auto& object=*draw.Object;
    LitUniform result{};
    result.CameraPosition={view.Camera.Position.X,view.Camera.Position.Y,view.Camera.Position.Z,material.SpecularHighlights?1.0f:0.0f};
    result.Parameters={material.Metallic,material.Roughness,material.NormalScale,draw.NormalTexture?1.0f:0.0f};
    // Painted targets blend only where the base already wrote depth. Their
    // interpolated alpha contains a paint weight, not surface coverage.
    result.Coverage={material.AlphaClip&&!draw.TerrainChannel?material.AlphaCutoff:-1.f,
                     material.Billboard&&!draw.TerrainChannel?BillboardMode(*draw.Mesh):0.f,std::abs(view.Camera.View(2,1)),
                     object.Vegetation&&(material.AlphaClip||material.Billboard)?_VegetationEffects.LeafTransmission:0.f};
    result.VegetationAA=VegetationAA(object);
    // Filter alpha only when the project provides subpixels to integrate.
    // Keep a hard cutoff at native resolution to avoid a screen-door pattern.
    if(_SceneSampleRows)result.VegetationAA.W=float(_SceneSampleRows);
    else result.VegetationAA.Z=0;
    result.Emission=material.EmissionColor;result.NormalTextureST=material.NormalTextureST;
    result.StyleParameters={material.Stylization,material.LightThreshold,material.LightSoftness,material.ColorSaturation};
    result.StylizedShadowTint=material.StylizedShadowTint;
    const auto& shadowSource=_PlanarShadowSource?*_PlanarShadowSource:*this;
    std::size_t count=0;
    for(const auto& light:lights) {
        const auto lightIndex=static_cast<std::size_t>(&light-lights.data());
        if(!(light.CullingMask&(std::uint32_t{1}<<object.Layer)))continue;
        if(count==MaxDirectionalLights){Diagnostic("Lit uses the four brightest matching directional lights per object");break;}
        const bool sampleShadows=object.ReceiveShadows&&lightIndex==shadowSource._ShadowLightIndex&&shadowSource._ShadowUniform.Info.X>0;
        result.Directions[count]={light.TowardsLight.X,light.TowardsLight.Y,light.TowardsLight.Z,sampleShadows?2.0f:1.0f};
        result.Radiances[count]=light.Radiance;
        if(_WeatherLightingEnabled&&lightIndex==0) {
            // Animate illumination without changing the projected direction or
            // the scene light revision used by the static shadow cache.
            const float factor=_Weather.Daylight*_Weather.Preset.DaylightMultiplier;
            auto& radiance=result.Radiances[count];
            radiance.R*=factor;radiance.G*=factor;radiance.B*=factor;
        }
        ++count;
    }
    result.ClusterDraw=ClusterDraw(object,true);
    return result;
}
}
