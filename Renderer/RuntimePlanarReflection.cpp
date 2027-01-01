#include "RuntimeRenderer.h"
#include "RuntimeMainDepth.h"
#include "RuntimeRenderResourceCache.h"
#include "RuntimeMath.h"
#include "RuntimeEnvironment.h"
#include "GRuntime.h"
#include "Scene.h"
#include <algorithm>
#include <cmath>

namespace GRuntime {
namespace {
bool MakeReflectedView(const FrameView& source,const PlanarReflectionSettings& settings,float aspect,
        RenderSpace& captureSpace,FrameView& reflected,MeshProjection& meshProjection) {
    constexpr float clipBias=.001f;
    RenderView world=source;
    auto& absoluteCamera=world.Camera;
    if(!(absoluteCamera.Position.Y-settings.Height>clipBias))return false;
    absoluteCamera.Position.Y=settings.Height+(settings.Height-absoluteCamera.Position.Y);
    Mat4d mirror,flipX;
    mirror(1,1)=-1;mirror(1,3)=2*settings.Height;
    // Two reflections preserve the original winding. The water sampler undoes X.
    flipX(0,0)=-1;
    absoluteCamera.View=flipX*absoluteCamera.View*mirror;
    absoluteCamera.Projection.CullingMask&=settings.LayerMask;
    absoluteCamera.Projection.FarPlane=std::min(settings.MaxDistance,absoluteCamera.Projection.FarPlane);
    captureSpace=RenderSpace::Near(absoluteCamera.Position);
    reflected=FrameView(world,captureSpace);
    const auto& camera=reflected.Camera;
    const auto& lens=camera.Projection;
    const bool perspective=lens.Projection==CameraProjection::Perspective;
    Mat4 projection,viewToWorld;
    if(!RuntimeMath::TryInverseAffine(camera.View,viewToWorld)||
       !(perspective?TryMakePerspective(lens.VerticalFovRadians,aspect,lens.NearPlane,lens.FarPlane,projection):
         TryMakeOrthographic(lens.OrthographicHeight,aspect,lens.NearPlane,lens.FarPlane,projection)))return false;

    // The oblique near plane is w-z=0. Preserve the opposite far corner
    // at z=0 by making row W minus row Z the scaled water plane.
    const Vector4 plane{viewToWorld(1,0),viewToWorld(1,1),viewToWorld(1,2),
        static_cast<float>(viewToWorld(1,3)-(settings.Height-captureSpace.Origin.Y)-clipBias)};
    const auto sign=[](float component){return component>=0?1.0f:-1.0f;};
    const double x=sign(plane.X)/projection(0,0),y=sign(plane.Y)/projection(1,1);
    const double z=perspective?-1.0:lens.FarPlane*-1.0;
    const double w=perspective?1.0/lens.FarPlane:1.0;
    const double scale=plane.X*x+plane.Y*y+plane.Z*z+plane.W*w;
    if(!std::isfinite(scale)||scale<=1e-6)return false;
    const double nearRow[]={plane.X/scale,plane.Y/scale,plane.Z/scale,plane.W/scale};
    for(std::size_t col=0;col<4;++col)
        projection(2,col)=float(double(projection(3,col))-nearRow[col]);
    meshProjection=MeshProjection(projection,camera,absoluteCamera);
    reflected.EnablePlanarReflections=false;
    return RuntimeMath::IsFinite(camera.Position)&&RuntimeMath::IsFinite(meshProjection.WorldToClip);
}

struct CapturePassScope {
    GRHI::ICommandBuffer& Command;
    GRHI::IRenderPass* Pass;
    ~CapturePassScope(){if(Pass)Command.EndRenderPass(Pass);}
};
}

bool Renderer::IsPlanarReceiver(const PreparedDraw& draw,const PlanarReflectionSettings& settings,Vector3 eye) const {
    if(draw.Shader||draw.Material->ShadingModel!=MaterialShadingModel::Lit||!draw.Material->PlanarReflection)return false;
    const auto bounds=DrawBounds(*draw.Object,*draw.Mesh);
    if(!bounds.Valid)return false;
    const double camera[]={eye.X,eye.Y,eye.Z};
    double distanceSquared=0;
    for(std::size_t i=0;i<3;++i) {
        const double extent=std::abs(bounds.Axis[0][i])+std::abs(bounds.Axis[1][i])+std::abs(bounds.Axis[2][i]);
        if(i==1&&std::abs(settings.Height-bounds.Center[i])>extent+.05)return false;
        const double gap=std::max(0.0,std::abs(camera[i]-bounds.Center[i])-extent);
        distanceSquared+=gap*gap;
    }
    return distanceSquared<=double(settings.MaxDistance)*settings.MaxDistance;
}

bool Renderer::UsesPlanarReflection(const PreparedDraw& draw) const {
    return _PlanarParameters.X>0&&draw.Material->PlanarReflection;
}

bool Renderer::ExtractPlanarObjects(const FrameView& view,const Renderer& source) {
    const auto& scene=static_cast<const Scene&>(*view.Scene);
    const auto revision=scene.GetRenderRevision();
    const auto mask=view.Camera.Projection.CullingMask;
    // A dormant cell has no draw but can re-enter solely on reflected camera motion.
    if(!_ObjectSnapshotKnown||_ObjectSceneID!=scene.GetInstanceID()||_ObjectCullingMask!=mask||
       _ObjectRequiredStaticFlags!=view.RequiredStaticFlags||!scene.HasSameRenderStructure(_ObjectSceneRevision)||
       scene.HasMeshAttachments(_ObjectSceneRevision)||scene.HasRenderLayerChanges(_ObjectSceneRevision)||
       !_VegetationCells.empty()||!_VegetationStream.Empty()||
       _SceneObjectIndices.size()!=_SceneObjects.size()||!RefreshSceneBindings(scene))
        return Extract(view,_SceneObjects);
    if(_ObjectSceneRevision!=revision) {
        if(revision-_ObjectSceneRevision<_SceneObjects.size())return Extract(view,_SceneObjects);
        // The reflected layer mask is a subset of the main camera's mask.
        // Read those drawables from the already extracted scene instead of
        // visiting changed descendants excluded by the reflection mask.
        const bool meshesChanged=scene.HasRenderMeshChanges(_ObjectSceneRevision);
        const bool renderersChanged=scene.HasRendererChanges(_ObjectSceneRevision);
        const RenderFrustum::Frustum frustum(_PreparedViewProjection);
        for(auto& draw:_SceneObjects) {
            const auto match=source._SceneObjectIndices.find(draw.ObjectID);
            // Rescan through the ordinary path when a transform is no longer
            // renderable. It also tracks singular objects becoming valid.
            if(match==source._SceneObjectIndices.end()||match->second>=source._SceneObjects.size())
                return Extract(view,_SceneObjects);
            const auto& current=source._SceneObjects[match->second];
            const bool changedMesh=meshesChanged&&draw.Mesh!=current.Mesh;
            const bool changedRenderer=renderersChanged&&(draw.Inactive!=current.Inactive||draw.Materials!=current.Materials||
                bool(draw.Look)!=bool(current.Look)||(draw.Look&&current.Look&&draw.Look->Values.Revision!=current.Look->Values.Revision));
            if(changedMesh||changedRenderer) {
                const auto* node=_Runtime.QueryGameObject(draw.ObjectID);
                if(!node||(changedMesh&&!UpdateDrawMesh(draw,*node))||
                   (changedRenderer&&!UpdateDrawRenderer(draw,*node)))return Extract(view,_SceneObjects);
            }
            const RenderObjectTransform transform{current.WorldModel,current.Normal,true,current.Negative};
            if(!UpdateDrawTransform(draw,transform,frustum))return Extract(view,_SceneObjects);
        }
        _ObjectSceneRevision=revision;
    }
    _Statistics.SkippedObjects+=_ExtractionSkipped;
    Diagnostic(_ExtractionDiagnostic);
    return true;
}

void Renderer::BindPlanarReflection(GRHI::IRenderPass& pass,const PreparedDraw& draw,LitUniform& uniform) {
    const bool enabled=UsesPlanarReflection(draw);
    if(enabled)uniform.PlanarReflection=_PlanarParameters;
    pass.SetFragmentTextureSampler(7,enabled?_PlanarColor.get():_White,_DefaultSampler);
}

bool Renderer::RenderPlanarReflection(GRHI::ICommandBuffer& command,const FrameView& view,
        std::uint32_t width,std::uint32_t height,const RenderEnvironment::Uniform& environment,
        const EnvironmentGPU* sky,const EnvironmentGPU* reflections) {
    const auto& settings=view.Scene->GetEnvironmentLighting();
    auto plane=settings.PlanarReflection;
    plane.Height-=_Space.Origin.Y;
    if(!view.EnablePlanarReflections||!plane.Enabled||plane.Strength==0||plane.LayerMask==0) {
        _PlanarCapture.reset();
        _PlanarColor.reset();
        return true;
    }
    if(!std::any_of(_PreparedDraws.begin(),_PreparedDraws.end(),[&](const PreparedDraw& draw) {
        return IsPlanarReceiver(draw,plane,view.Camera.Position);
    }))return true;

    const float aspect=float(width)/float(height);
    FrameView reflected;
    MeshProjection reflectedProjection;
    RenderSpace captureSpace;
    if(!MakeReflectedView(view,settings.PlanarReflection,aspect,captureSpace,reflected,reflectedProjection))return true;
    reflected.ClusterDebug=ClusterDebugView::None;

    const auto scale=std::min(double(plane.ResolutionScale),double(plane.MaxResolution)/std::max(width,height));
    const auto desiredWidth=std::max(1u,static_cast<std::uint32_t>(std::lround(width*scale)));
    const auto desiredHeight=std::max(1u,static_cast<std::uint32_t>(std::lround(height*scale)));
    constexpr auto format=GRHI::TextureFormat::RGBA16_Float;
    if(!_PlanarColor||_PlanarColor->GetWidth()!=desiredWidth||_PlanarColor->GetHeight()!=desiredHeight) {
        GRHI::TextureDesc description;
        description.Width=desiredWidth;description.Height=desiredHeight;
        description.Format=format;description.Usage=GRHI::TextureUsage::ColorTarget|GRHI::TextureUsage::Sampled;
        auto* color=_Device.CreateTexture(description);
        if(!color) {
            Diagnostic(DeviceError("Allocate planar reflection color target"));
            return true;
        }
        _PlanarColor.reset(color);
    }
    if(!_PlanarCapture) {
        _PlanarCapture=std::make_unique<Renderer>(_Runtime,_Device,_Resources);
        _PlanarCapture->_PlanarShadowSource=this;
    }
    auto& capture=*_PlanarCapture;
    capture.SetRenderSpace(captureSpace);
    capture.SetVegetationLODEnabled(_VegetationLODEnabled);
    capture.SetVegetationEffects(_VegetationEffects);
    capture._VegetationWind=_VegetationWind;
    ++capture._Frame;
    capture._Error.clear();capture._Statistics={};
    // A recorded buffer update belongs to this same command. Use the parent's
    // submission history before trusting updates from a previous mirrored view.
    if(!capture._InstanceFrameSubmitted)capture.InvalidateInstanceUploads();
    capture._InstanceFrameSubmitted=false;
    capture.SyncRevision();
    if(capture._TexturePrefetchEnabled!=_TexturePrefetchEnabled||
        capture._SeenTexturePrefetchRevision!=_SeenTexturePrefetchRevision)capture._PreparedKnown=false;
    capture._TexturePrefetchEnabled=_TexturePrefetchEnabled;
    capture._SeenTexturePrefetchRevision=_SeenTexturePrefetchRevision;

    auto* depth=capture.DepthTarget(desiredWidth,desiredHeight);
    if(!depth)return Fail("Planar reflection: "+capture._Error);
    if(!capture.ExtractPlanarObjects(reflected,*this))return Fail("Planar reflection: "+capture._Error);
    capture.ApplyMeshPreviews(view.MeshPreviews);
    // ExtractLights is camera-independent. Retain the capture's own view
    // caches while sharing the submitted frame's light values and revision.
    if(!capture._LightSnapshotKnown||capture._LightGeneration!=_LightGeneration) {
        capture._SceneLights=_SceneLights;
        capture._LocalLights=_LocalLights;
        for(auto& light:capture._LocalLights)light.Position=captureSpace.Point(light.WorldPosition);
        capture._LightGeneration=_LightGeneration;
        capture._LightSnapshotKnown=true;
    }
    capture.Diagnostic(_LightDiagnostic);
    capture._ShaderFrame=_ShaderFrame;
    const auto eye=reflected.RenderView::Camera.Position;
    capture._ShaderFrame.CameraPosition={float(eye.X),float(eye.Y),float(eye.Z),1};
    auto reflectedEnvironment=environment;
    capture.PrepareWeatherView(reflected,reflectedEnvironment);
    capture.PrepareDraws(reflected,reflectedProjection.WorldToClip);
    capture.PrepareReflectionProbes(reflected,settings);
    if(_IndirectLightingAtlas)capture.PrepareIndirectLighting(settings,reflectedEnvironment);
    else capture._IndirectLightingAtlas=nullptr;
    if(!RenderSpotShadows(command,view,&capture))return false;
    // The depth atlases belong to the main pass. Their sampling matrices must
    // consume positions expressed in the reflected pass's own coordinate frame.
    capture._ShadowUniform=_ShadowUniform;
    capture._SpotShadowUniform=_SpotShadowUniform;
    if(captureSpace.Origin!=_Space.Origin) {
        Mat4d toPrimary;
        const auto offset=captureSpace.Origin-_Space.Origin;
        toPrimary(0,3)=offset.X;toPrimary(1,3)=offset.Y;toPrimary(2,3)=offset.Z;
        const auto remap=[&](Mat4& matrix){matrix=RenderSpace::GpuMatrix(matrix*toPrimary);};
        remap(capture._ShadowUniform.CameraView);
        for(auto& row:capture._ShadowUniform.DynamicDepth)
            row.W=float(double(row.W)+row.X*offset.X+row.Y*offset.Y+row.Z*offset.Z);
        for(auto& matrix:capture._ShadowUniform.WorldToShadow)remap(matrix);
        for(auto& matrix:capture._SpotShadowUniform.WorldToShadow)remap(matrix);
    }
    if(!capture.PrepareColorInstances(command,reflected)||
       !capture.PrepareClusters(command,reflected,reflectedProjection,*depth,reflectedEnvironment))
        return Fail("Planar reflection: "+capture._Error);

    GRHI::RenderPassDesc pass;
    pass.ColorTarget=_PlanarColor->GetColorTargetView();
    pass.ClearColor={view.ClearColor.R,view.ClearColor.G,view.ClearColor.B,view.ClearColor.A};
    pass.DepthTarget=depth->GetDepthTargetView();pass.DepthLoad=GRHI::LoadOp::Load;
    CapturePassScope scope{command,command.BeginRenderPass(pass)};
    if(!scope.Pass)return Fail(DeviceError("Begin planar reflection pass"));
    capture.TagGpuPass(GpuStage::Reflection);
    if(!capture.DrawSky(*scope.Pass,reflected,format,aspect,capture._SceneLights,sky)||
       !capture.DrawPrepared(*scope.Pass,capture._PreparedDraws,reflected,reflectedProjection,format,
            capture._SceneLights,reflectedEnvironment,reflections)||
       !capture.DrawWeatherLightning(*scope.Pass,reflected,reflectedProjection.WorldToClip,format))
        return Fail("Planar reflection: "+capture._Error);
    const auto& reflectedStats=capture._Statistics;
    _Statistics.SurfaceDispatches+=reflectedStats.SurfaceDispatches;
    _Statistics.SurfaceCacheHits+=reflectedStats.SurfaceCacheHits;
    _Statistics.SurfaceVertices+=reflectedStats.SurfaceVertices;
    _Statistics.SurfaceBindingUploadBytes+=reflectedStats.SurfaceBindingUploadBytes;
    _Statistics.SurfaceOutputBytes+=reflectedStats.SurfaceOutputBytes;
    _Statistics.MorphActiveChannels+=reflectedStats.MorphActiveChannels;
    _Statistics.MorphDirtyInstances+=reflectedStats.MorphDirtyInstances;
    _Statistics.MorphDispatches+=reflectedStats.MorphDispatches;
    _Statistics.MorphUniqueShapes+=reflectedStats.MorphUniqueShapes;
    _Statistics.MorphVertices+=reflectedStats.MorphVertices;
    _Statistics.MorphCacheHits+=reflectedStats.MorphCacheHits;
    _Statistics.MorphSourceUploadBytes+=reflectedStats.MorphSourceUploadBytes;
    _Statistics.MorphWeightUploadBytes+=reflectedStats.MorphWeightUploadBytes;
    _Statistics.MorphOutputBytes+=reflectedStats.MorphOutputBytes;
    _Statistics.MorphResolveNanoseconds+=reflectedStats.MorphResolveNanoseconds;
    _Statistics.MorphPeakOutputBytes=_MorphPeakBytes=std::max(_MorphPeakBytes,_Statistics.MorphOutputBytes);
    _Statistics.PlanarReflectionDrawCalls=capture._Statistics.DrawCalls;
    _Statistics.PlanarReflectionWidth=desiredWidth;_Statistics.PlanarReflectionHeight=desiredHeight;
    _Statistics.RequiresContinuousRendering|=capture._Statistics.RequiresContinuousRendering;
    _PlanarParameters={plane.Strength,1.0f/width,1.0f/height,static_cast<float>(plane.Height)};
    return true;
}
}
