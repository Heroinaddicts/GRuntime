#include "RuntimeRenderer.h"
#include "RuntimeLightFrustum.h"
#include "../../Tools/FrameTiming.h"
#include "Components/LightComponent.h"
#include "GRuntime.h"
#include "Scene.h"
#include <algorithm>
#include <bit>
#include <cstring>

namespace GRuntime {
namespace {
struct SpotPassScope {
    GRHI::ICommandBuffer& Command;
    GRHI::IRenderPass* Pass;
    ~SpotPassScope(){if(Pass)Command.EndRenderPass(Pass);}
};

bool SpotProjection(Vector3 position,Vector3 forward,float angle,float nearPlane,float farPlane,Mat4& result) {
    const Vector3 up=std::abs(forward.Y)>.99f?Vector3{0,0,1}:Vector3{0,1,0};
    Mat4 view,projection;
    if(!TryMakeLookAt({},forward,up,view)||!TryMakePerspective(angle,1,nearPlane,farPlane,projection))return false;
    // Reuse only the validated lens scale. The shadow atlas stores forward
    // depth (near 0, far 1) and uses LessEqual with a positive receiver bias.
    const double z=double(farPlane)/(double(nearPlane)-farPlane);
    projection(2,2)=float(z);
    projection(2,3)=float(z*nearPlane);
    for(std::size_t row=0;row<3;++row)
        view(row,3)=-Vector3{view(row,0),view(row,1),view(row,2)}.Dot(position);
    result=projection*view;
    return std::all_of(std::begin(result.Data),std::end(result.Data),[](float value){return std::isfinite(value);});
}
}

bool Renderer::RenderSpotShadows(GRHI::ICommandBuffer& command,const FrameView& view,const Renderer* reflection) {
    GAMESPROUT_FRAME_SCOPE(Runtime,"render/record_spot_shadows");
    const auto previousCount=_SpotShadowCount;
    _SpotShadowCount=0;
    const auto& settings=view.Scene->GetEnvironmentLighting().SpotShadows;
    const auto maxLights=std::min(view.MaxSpotShadowLights,settings.MaxLights);
    const auto maxResolution=std::min(view.MaxSpotShadowResolution,settings.MaxResolution);
    if(!maxLights||!maxResolution) {
        delete _SpotShadowAtlas;_SpotShadowAtlas=nullptr;_SpotShadowValid=false;
        return true;
    }
    if(_LocalLights.empty())return true;

    struct Choice {std::size_t Index;double DistanceSquared;bool MirrorOnly;};
    std::vector<Choice> choices;
    const LightFrustum primaryFrustum(_PreparedViewProjection);
    std::optional<LightFrustum> mirrorFrustum;
    if(reflection)mirrorFrustum.emplace(reflection->_PreparedViewProjection);
    // Both light snapshots retain scene indices. Each view tests its own
    // camera-relative light and receiver coordinates, even after rebasing.
    const auto eligible=[](const Renderer& owner,const LightFrustum& frustum,std::size_t index,double& distanceSquared) {
        const auto& light=owner._LocalLights[index];
        const auto& camera=owner._PreparedCamera;
        if(!(light.CullingMask&camera.Projection.CullingMask))return false;
        const auto delta=light.Position-camera.Position;
        distanceSquared=double(delta.X)*delta.X+double(delta.Y)*delta.Y+double(delta.Z)*delta.Z;
        const auto reach=double(light.Range)+light.Shadows.Distance;
        if(distanceSquared>=reach*reach||!frustum.Intersects(light.Position,light.Range))return false;
        Mat4 cone;
        if(!SpotProjection(light.Position,light.Forward,light.OuterAngle,light.Shadows.NearPlane,light.Range,cone))return false;
        const RenderFrustum::Frustum volume(cone);
        const auto receives=[&](const PreparedDraw& draw,const DrawObject& object) {
            if(!object.ReceiveShadows||!(light.CullingMask&(1u<<object.Layer)))return false;
            if(draw.Shader) {
                // Custom vertex displacement has no conservative mesh bound.
                // The actual surface can enter the cone from outside the box.
                const auto& blocks=draw.Shader->Data.Passes.front().Fragment.Uniforms;
                return std::any_of(blocks.begin(),blocks.end(),[](const ShaderUniformBlock& block) {
                    return block.Source==ShaderUniformSource::SpotShadow;
                });
            }
            return draw.Material->ShadingModel==MaterialShadingModel::Lit&&
                volume.Intersects(owner.DrawBounds(object,*draw.Mesh));
        };
        bool grouped=false;
        for(const auto& draw:owner._PreparedDraws) {
            if(draw.VegetationBatch){grouped=true;continue;}
            if(receives(draw,*draw.Object))return true;
        }
        const auto& plants=owner._PlantPackets;
        return grouped&&std::any_of(plants.Color.begin(),plants.Color.end(),[&](const auto& plant) {
            return receives(plants.ColorSources[plant.Source],*plant.Object);
        });
    };
    for(std::size_t index=0;index<_LocalLights.size();++index) {
        const auto& light=_LocalLights[index];
        if(light.Type!=LightType::Spot||!light.Shadows.Enabled||light.Shadows.Strength==0)continue;
        double distanceSquared=0;
        const bool primary=eligible(*this,primaryFrustum,index,distanceSquared);
        if(!primary&&(!reflection||!eligible(*reflection,*mirrorFrustum,index,distanceSquared)))continue;
        choices.push_back({index,distanceSquared,!primary});
    }
    if(choices.empty())return true;
    const auto budget=std::min<std::size_t>(maxLights,MaxSpotShadows);
    const auto count=std::min(choices.size(),budget);
    std::partial_sort(choices.begin(),choices.begin()+count,choices.end(),[this](const Choice& a,const Choice& b) {
        if(a.MirrorOnly!=b.MirrorOnly)return !a.MirrorOnly;
        const auto& x=_LocalLights[a.Index];const auto& y=_LocalLights[b.Index];
        if(x.Shadows.Priority!=y.Shadows.Priority)return x.Shadows.Priority>y.Shadows.Priority;
        if(a.DistanceSquared!=b.DistanceSquared)return a.DistanceSquared<b.DistanceSquared;
        return x.ObjectID<y.ObjectID;
    });
    choices.resize(count);
    // Keep atlas locations stable while importance changes but membership stays the same.
    std::sort(choices.begin(),choices.end(),[this](const Choice& a,const Choice& b) {
        return _LocalLights[a.Index].ObjectID<_LocalLights[b.Index].ObjectID;
    });

    std::array<SpotShadowCacheKey,MaxSpotShadows> keys{};
    const auto resolutionLimit=std::bit_floor(maxResolution);
    std::uint32_t tileStride=0;
    for(const auto& choice:choices) {
        const auto& light=_LocalLights[choice.Index];
        auto& key=keys[_SpotShadowCount];
        if(!SpotProjection(light.Position,light.Forward,light.OuterAngle,light.Shadows.NearPlane,light.Range,key.Projection))continue;
        key.ObjectID=light.ObjectID;key.ComponentID=light.ComponentID;
        const auto* object=_Runtime.QueryGameObject(light.ObjectID);
        const auto* component=object?static_cast<const LightComponent*>(object->GetComponent<ILightComponent>()):nullptr;
        key.Refresh=component?component->GetShadowRefreshRevision():0;
        key.Edge=std::min(light.Shadows.Resolution,resolutionLimit);key.CullingMask=light.CullingMask;
        tileStride=std::max(tileStride,key.Edge);
        _SpotShadowIndices[_SpotShadowCount++]=static_cast<std::uint32_t>(choice.Index+1);
    }
    if(!_SpotShadowCount)return true;
    _Statistics.SpotShadowLights=static_cast<std::uint32_t>(_SpotShadowCount);
    const auto columns=_SpotShadowCount>1?2u:1u;
    const auto width=tileStride*columns,height=tileStride*(_SpotShadowCount>2?2u:1u);
    const bool resize=!_SpotShadowAtlas||_SpotShadowAtlas->GetWidth()!=width||_SpotShadowAtlas->GetHeight()!=height;
    if(resize) {
        GRHI::TextureDesc description;
        description.Width=width;description.Height=height;
        description.Format=GRHI::TextureFormat::D32_Float;
        description.Usage=GRHI::TextureUsage::DepthStencilTarget|GRHI::TextureUsage::Sampled;
        auto* replacement=_Device.CreateTexture(description);
        if(!replacement)return Fail(DeviceError("Create sampled spot shadow atlas"));
        delete _SpotShadowAtlas;_SpotShadowAtlas=replacement;_SpotShadowValid=false;
    }
    if(!_ShadowSampler) {
        GRHI::SamplerDesc sampler;
        sampler.MinFilter=sampler.MagFilter=GRHI::FilterMode::Nearest;
        _ShadowSampler=_Device.CreateSampler(sampler);
        if(!_ShadowSampler)return Fail(DeviceError("Create spot shadow sampler"));
    }

    struct Tile {
        GRHI::Viewport Viewport;
        std::vector<ShadowCandidate> Casters;
        std::vector<ShadowBatch> Batches;
        bool Dirty=false;
    };
    std::array<Tile,MaxSpotShadows> tiles;
    const auto sceneID=view.Scene->GetInstanceID();
    const auto& scene=static_cast<const Scene&>(*view.Scene);
    const auto revision=scene.GetRenderRevision(),skinPoseRevision=scene.GetSkinPoseRevision();
    const auto cameraMask=view.Camera.Projection.CullingMask;
    const bool validAtlas=_SpotShadowValid&&_SpotShadowSceneID==sceneID&&_SpotShadowTileStride==tileStride&&
        ((_SpotShadowCount>1)==(previousCount>1));
    const bool sameScene=validAtlas&&_SpotShadowSceneRevision==revision&&_SpotShadowSkinPoseRevision==skinPoseRevision&&
        _SpotShadowViewMask==cameraMask;
    const auto& eye=view.Camera.Position;
    const bool sameBillboardView=_SpotShadowCamera.Position.X==eye.X&&_SpotShadowCamera.Position.Y==eye.Y&&
        _SpotShadowCamera.Position.Z==eye.Z&&
        std::memcmp(_SpotShadowCamera.View.Data,view.Camera.View.Data,sizeof(view.Camera.View.Data))==0;
    bool hasSkinned=sameScene&&_SpotShadowHasSkinned;
    _SpotShadowInstances.Indices.clear();
    for(std::size_t slot=0;slot<_SpotShadowCount;++slot) {
        const auto& light=_LocalLights[_SpotShadowIndices[slot]-1];const auto& shadow=light.Shadows;
        auto& key=keys[slot];const auto& previous=_SpotShadowKeys[slot];
        auto& tile=tiles[slot];
        const auto x=std::uint32_t(slot%columns)*tileStride,y=std::uint32_t(slot/columns)*tileStride;
        tile.Viewport={float(x),float(y),float(key.Edge),float(key.Edge),0,1};
        const float footprint=2*std::tan(light.OuterAngle*.5f)/key.Edge;
        const float depthFactor=shadow.NearPlane/(1-shadow.NearPlane/light.Range);
        _SpotShadowUniform.WorldToShadow[slot]=key.Projection;
        _SpotShadowUniform.Atlas[slot]={float(key.Edge)/width,float(key.Edge)/height,float(x)/width,float(y)/height};
        _SpotShadowUniform.Parameters[slot]={shadow.Strength,shadow.DepthBias*footprint*depthFactor,
            shadow.NormalBias*footprint,shadow.Soft?float(static_cast<unsigned>(shadow.FilterQuality)+1):0};
        _SpotShadowUniform.Distance[slot]={shadow.Distance,shadow.FadeStart*shadow.Distance,1.f/width,1.f/height};
        const bool sameLight=validAtlas&&slot<previousCount&&key.ObjectID==previous.ObjectID&&
            (!previous.HasBillboards||sameBillboardView)&&
            key.ComponentID==previous.ComponentID&&key.Refresh==previous.Refresh&&key.Edge==previous.Edge&&
            key.CullingMask==previous.CullingMask&&std::memcmp(key.Projection.Data,previous.Projection.Data,sizeof(key.Projection.Data))==0;
        if(sameScene&&sameLight&&!_SpotShadowHasSkinned&&!previous.MaskPending) {
            key.HasBillboards=previous.HasBillboards;
            continue;
        }

        bool skinned=false;
        const RenderFrustum::Frustum frustum(key.Projection);
        std::vector<StaticShadowCasterKey> casters;
        for(std::size_t i=0;i<_SceneObjects.size();++i) {
            const auto& object=_SceneObjects[i];
            if(object.Vegetation) {
                const auto& cell=*object.Vegetation->Cell;
                if(i==cell.First&&cell.HasBounds&&!frustum.Intersects(cell.WorldBox)) {
                    i+=cell.LocalTransforms.size()-1;continue;
                }
            }
            if(object.Inactive||object.SurfaceFailed()||object.VegetationRangeCulled||object.ShadowMode==ShadowCastingMode::Off||!object.Geometry||
                !(light.CullingMask&(1u<<object.Layer))||(object.Skinned&&!object.SkinPoseReady))continue;
            if(!frustum.Intersects(DrawBounds(object,*object.Geometry)))continue;
            const auto collectGeometry=[&](MeshGPU* geometry,std::uint8_t fade) {
                for(const auto& section:geometry->Data.Sections) {
                    if(!section.IndexCount)continue;
                    const auto* material=ShadowSectionMaterial(object,section);
                    if(!material)continue;
                    const Material* mask=nullptr;
                    if(!PrepareShadowMask(object,section,*material,mask,key.MaskPending))continue;
                    key.HasBillboards|=mask&&(material->Billboard||
                        (object.Vegetation&&material->AlphaClip&&_VegetationEffects.DistanceAAStrength>0));
                    const bool doubleSided=material->DoubleSided||object.ShadowMode==ShadowCastingMode::TwoSided;
                    tile.Casters.push_back({&object,geometry,{},section.FirstIndex,section.IndexCount,doubleSided,
                        bool(object.Vegetation)||(material->Shader.Guid.empty()&&material->EnableGPUInstancing),mask,fade});
                    casters.push_back({object.ObjectID,geometry,object.Model,{},section.FirstIndex,section.IndexCount,doubleSided,mask,fade});
                    skinned|=object.Skinned;
                }
            };
            collectGeometry(object.RenderGeometry(),object.VegetationFade);
            if(object.HasSecondaryLOD())collectGeometry(object.RenderGeometry(true),object.VegetationFade^64);
        }
        hasSkinned|=skinned;
        tile.Dirty=!sameLight||skinned||_SpotShadowCasters[slot]!=casters;
        _SpotShadowCasters[slot]=std::move(casters);
        if(!tile.Dirty)continue;
        SortShadowCandidates(tile.Casters);
        for(const auto& caster:tile.Casters)
            AppendShadowBatch(caster,view.EnableGPUInstancing,tile.Batches,_SpotShadowInstances.Indices);
    }
    _SpotShadowCamera=view.Camera;
    _SpotShadowKeys=keys;_SpotShadowSceneID=sceneID;_SpotShadowSceneRevision=revision;
    _SpotShadowSkinPoseRevision=skinPoseRevision;
    _SpotShadowViewMask=cameraMask;_SpotShadowHasSkinned=hasSkinned;_SpotShadowTileStride=tileStride;
    if(std::none_of(tiles.begin(),tiles.end(),[](const Tile& tile){return tile.Dirty;}))return true;

    _SpotShadowValid=false;
    if(_HasMorphs)for(const auto& tile:tiles)for(const auto& batch:tile.Batches)
        if(!RecordMorph(command,*batch.Caster->Object))return false;
    if(!UploadInstanceStream(command,_SpotShadowInstances))return false;
    GRHI::RenderPassDesc description;
    description.DepthTarget=_SpotShadowAtlas->GetDepthTargetView();
    description.DepthLoad=validAtlas?GRHI::LoadOp::Load:GRHI::LoadOp::Clear;
    description.DepthStore=GRHI::StoreOp::Store;
    description.ClearDepth=1;
    auto* pass=command.BeginRenderPass(description);
    if(!pass)return Fail(DeviceError("Begin depth-only spot shadow atlas"));
    TagGpuPass(GpuStage::SpotShadow);
    SpotPassScope scope{command,pass};
    const auto startDraws=_Statistics.ShadowDrawCalls;
    for(std::size_t slot=0;slot<_SpotShadowCount;++slot) {
        const auto& tile=tiles[slot];
        if(!tile.Dirty)continue;
        pass->SetViewport(tile.Viewport);
        if(validAtlas&&!ClearShadowRegion(*pass))return false;
        ++_Statistics.SpotShadowTilesUpdated;
        for(const auto& batch:tile.Batches)
            if(!DrawShadow(*pass,batch,keys[slot].Projection,_SpotShadowInstances,view.Camera))return false;
    }
    command.EndRenderPass(pass);scope.Pass=nullptr;
    _Statistics.SpotShadowDrawCalls=_Statistics.ShadowDrawCalls-startDraws;
    ++_Statistics.ShadowMapUpdates;
    _SpotShadowRecorded=true;
    return true;
}
}
