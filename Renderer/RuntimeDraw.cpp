#include "RuntimeRenderer.h"
#include "RuntimeEnvironment.h"
#include <algorithm>
#include <cmath>

namespace GRuntime {
bool Renderer::DrawBuiltin(GRHI::IRenderPass& pass,const PreparedDraw& draw,const FrameView& view,
    const MeshProjection& projection,GRHI::TextureFormat format,const std::vector<DirectionalLight>& lights,
    const RenderEnvironment::Uniform& environment,const EnvironmentGPU* reflections,
    std::size_t firstInstance,std::uint32_t instanceCount,bool depthOnly,bool overdraw,bool tinted) {
    const auto& data=draw.Mesh->Data;
    PipelineKey key;key.Format=format;key.Stride=data.VertexStride;key.Position=data.PositionOffset;key.Normal=data.NormalOffset;
    key.Color=draw.Object->Skinned&&!draw.Mesh->SkinHasNonWhiteVertexColor?-1:data.ColorOffset;
    key.UV=data.UVOffset;key.DoubleSided=draw.Material->DoubleSided;key.Negative=draw.Object->Negative;
    key.TerrainOverlay=draw.TerrainChannel!=0;
    if(key.TerrainOverlay)key.DoubleSided=draw.TerrainDoubleSided;
    else if(!data.TerrainMaterials.empty())key.Color=-1;
    key.Lit=draw.Material->ShadingModel==MaterialShadingModel::Lit;
    key.Instanced=firstInstance!=NoInstanceStream||RequiresSkinStorage(*draw.Object);
    const auto* surface=draw.CachedMaterial?&draw.CachedMaterial->Surface:nullptr;
    const bool hasTransmission=surface&&surface->TransmissionStrength>0;
    const bool constantTransmission=hasTransmission&&surface->Transmission.Guid.empty();
    const bool transmits=constantTransmission||(hasTransmission&&draw.TransmissionTexture);
    // A file-backed surface may become resident many frames after the mesh.
    // Choose its final layout now. Only the uniform flags below depend on
    // texture readiness, so publication cannot trigger pipeline compilation.
    const bool usesMaps=surface&&data.UVOffset>=0&&(!surface->ORM.Guid.empty()||hasTransmission);
    key.MappedLit=key.Lit&&(usesMaps||constantTransmission);
    const bool skyReflection=key.Lit&&draw.Material->EnvironmentReflections&&reflections;
    key.SpatialLighting=key.Lit&&(draw.ReflectionProbeIndex||UsesPlanarReflection(draw)||UsesIndirectLighting(draw));
    key.EnvironmentReflections=skyReflection&&!key.SpatialLighting;
    key.Prepass=depthOnly;
    key.Overdraw=overdraw;
    if(depthOnly||overdraw) {
        key.MaskedShadow=overdraw||draw.Object->Vegetation||
            (key.Lit&&(draw.Material->AlphaClip||draw.Material->Billboard));
        key.MappedLit=key.SpatialLighting=key.EnvironmentReflections=false;
    }
    key.Morph=bool(draw.Object->Shape);key.Tinted=tinted;
    auto* vertices=draw.Object->Skinned?SkinVertexInput(key,*draw.Mesh):draw.Mesh->Buffer;
    auto* pipeline=Pipeline(key);if(!pipeline)return false;
    DrawUniform uniform;
    if(key.Instanced) {
        uniform.ViewProjection=projection.WorldToClip;
        uniform.ProjectionOrigin=_Space.GpuOrigin();
#if defined(__APPLE__) && TARGET_OS_OSX
        if(draw.Object->Vegetation&&view.Camera.Projection.Projection==CameraProjection::Orthographic) {
            // Metal rasterization can expose cancellation between a scaled tile
            // position and the orthographic offset. Compose in double and keep
            // horizontal distances in world units until the homogeneous divide.
            auto clip=projection.CameraRelativeToClip;
            const auto offset=_Space.Origin-projection.Eye;
            const double scale=std::hypot(clip(0,0),clip(0,1),clip(0,2));
            if(scale>0) {
                for(int row=0;row<4;++row)
                    clip(row,3)+=clip(row,0)*offset.X+clip(row,1)*offset.Y+clip(row,2)*offset.Z;
                for(auto& value:clip.Data)value/=scale;
                Mat4 normalized;
                if(RuntimeMath::TryNarrow(clip,normalized))uniform.ViewProjection=normalized;
            }
        }
#endif
    } else {
        uniform.Model=draw.Object->Model;
        uniform.Normal=draw.Object->Normal;
        uniform.ViewProjection=projection.ObjectToClip(draw.Object->WorldModel);
    }
    uniform.BaseColor=tinted?Color{1,1,1,1}:draw.Material->BaseColor;uniform.TextureST=draw.Material->BaseColorTextureST;
    if(draw.Object->Vegetation) {
        uniform.Wind=_VegetationWind;
        if(key.Lit&&(draw.Material->AlphaClip||draw.Material->Billboard)) {
            const auto& tint=_VegetationEffects.SeasonTint;
            uniform.BaseColor.R*=tint.R;
            uniform.BaseColor.G*=tint.G;
            uniform.BaseColor.B*=tint.B;
        }
    }
    if(key.Lit&&draw.Material->Billboard&&!key.TerrainOverlay) {
        uniform.ProjectionOrigin.W=BillboardMode(*draw.Mesh);
        uniform.CardEye={view.Camera.Position.X,view.Camera.Position.Y,view.Camera.Position.Z,std::abs(view.Camera.View(2,1))};
    } else uniform.ProjectionOrigin.W=0;
    TerrainLayerUniform layer{};
    if(key.TerrainOverlay) {
        // The vertex stage forwards the raw weights. The fragment stage
        // applies the material tint and computes coverage after interpolation.
        const auto& color=draw.Material->BaseColor;
        layer.Tint={color.R,color.G,color.B,1};
        for(std::size_t channel=0;channel<layer.Mask.size();++channel)
            if(draw.LaterTerrainChannels&(1u<<channel))layer.Mask[channel]=-1;
        layer.Mask[draw.TerrainChannel-1]=1;
        uniform.BaseColor={1,1,1,1};
    }
    pass.SetPipeline(pipeline);
    if(!key.Morph||key.MorphSlot())pass.SetVertexBuffer(0,vertices,0);
    if(key.Morph)pass.SetVertexBuffer(key.MorphSlot(),draw.Object->Shape->Output.get(),0);
    if(key.Tinted)pass.SetVertexBuffer(key.TintSlot(),_TintBuffer,0);
    const auto instanceBase=key.Instanced?BindResidentInstances(pass,*draw.Object,_ColorInstances,firstInstance):0u;
    auto* skinIndices=draw.Object->Skinned&&!key.Morph?draw.Mesh->SkinColorIndices.get():nullptr;
    if(draw.Object->Skinned&&!key.Morph&&!draw.Transparent&&draw.Mesh->SkinOrderedColorIndices)
        skinIndices=draw.Mesh->SkinOrderedColorIndices.get();
    pass.SetIndexBuffer(skinIndices?skinIndices:draw.Mesh->Buffer,GRHI::IndexFormat::UInt32,
        skinIndices?0:static_cast<std::size_t>(data.IndexOffset));
    pass.SetVertexUniform(0,&uniform,sizeof(uniform));
    if(draw.Object->Skinned&&!key.Instanced) {
        SkinUniform skin;
        std::copy(draw.Object->SkinMatrices.begin(),draw.Object->SkinMatrices.end(),skin.Bones);
        pass.SetVertexUniform(1,&skin,sizeof(skin));
    }
    if(depthOnly||overdraw) {
        if(key.MaskedShadow) {
            auto aa=VegetationAA(*draw.Object);
            if(_SceneSampleRows)aa.W=float(_SceneSampleRows);else aa.Z=0;
            const Vector4 mask[]{
                {view.Camera.Position.X,view.Camera.Position.Y,view.Camera.Position.Z,0},
                {key.Lit&&draw.Material->AlphaClip&&!key.TerrainOverlay?draw.Material->AlphaCutoff:-1.f,
                 uniform.ProjectionOrigin.W,std::abs(view.Camera.View(2,1)),0},aa};
            pass.SetFragmentUniform(0,mask,sizeof(mask));
            pass.SetFragmentTextureSampler(0,draw.Texture?draw.Texture->Texture:_White,draw.Texture?draw.Texture->Sampler:_DefaultSampler);
        }
        pass.DrawIndexed(draw.Section.IndexCount,instanceCount,draw.Section.FirstIndex,0,instanceBase);
        return true;
    }
    pass.SetFragmentTextureSampler(0,draw.Texture?draw.Texture->Texture:_White,draw.Texture?draw.Texture->Sampler:_DefaultSampler);
    if(key.Lit) {
        BindClusterBuffers(pass);
        auto lightUniform=MakeLitUniform(view,draw,lights);
        lightUniform.TerrainLayer=layer;
        if(key.SpatialLighting) {
            auto spatialEnvironment=environment;
            if(!BindSpatialEnvironment(pass,draw,view.Scene->GetEnvironmentLighting(),
                skyReflection?reflections:nullptr,spatialEnvironment))return false;
            BindPlanarReflection(pass,draw,lightUniform);
            BindIndirectLighting(pass,draw,spatialEnvironment);
            pass.SetFragmentUniform(1,&spatialEnvironment,sizeof(spatialEnvironment));
        } else {
            pass.SetFragmentUniform(1,&environment,sizeof(environment));
            if(key.EnvironmentReflections)pass.SetFragmentTextureSampler(5,reflections->Specular.get(),EnvironmentSampler());
        }
        if(key.MappedLit) {
            const MappedLitUniform mapped{lightUniform,surface->ORMTextureST,surface->TransmissionTextureST,
                {draw.ORMTexture?1.f:0.f,transmits?1.f:0.f,surface->TransmissionStrength,0},surface->TransmissionTint,
                surface->ORMTextureRemapScale,surface->ORMTextureRemapBias};
            pass.SetFragmentUniform(0,&mapped,sizeof(mapped));
            const std::uint32_t slot=key.SpatialLighting?9:key.EnvironmentReflections?6:5;
            const auto bind=[&](std::uint32_t index,const TextureGPU* texture) {
                pass.SetFragmentTextureSampler(index,texture?texture->Texture:_White,texture?texture->Sampler:_DefaultSampler);
            };
            bind(slot,draw.ORMTexture);
            bind(slot+1,draw.TransmissionTexture);
        } else pass.SetFragmentUniform(0,&lightUniform,sizeof(lightUniform));
        const auto& shadowSource=_PlanarShadowSource?*_PlanarShadowSource:*this;
        pass.SetFragmentUniform(2,&_ShadowUniform,sizeof(_ShadowUniform));
        pass.SetFragmentUniform(3,&_SpotShadowUniform,sizeof(_SpotShadowUniform));
        auto* shadowAtlas=shadowSource._ShadowAtlas?shadowSource._ShadowAtlas:_White;
        auto* shadowSampler=shadowSource._ShadowSampler?shadowSource._ShadowSampler:_DefaultSampler;
        pass.SetFragmentTextureSampler(2,shadowAtlas,shadowSampler);
        pass.SetFragmentTextureSampler(3,shadowSource._DynamicShadowAtlas?shadowSource._DynamicShadowAtlas:shadowAtlas,shadowSampler);
        pass.SetFragmentTextureSampler(4,shadowSource._SpotShadowCount?shadowSource._SpotShadowAtlas:_White,shadowSampler);
        pass.SetFragmentTextureSampler(1,draw.NormalTexture?draw.NormalTexture->Texture:_White,
            draw.NormalTexture?draw.NormalTexture->Sampler:_DefaultSampler);
    } else if(key.TerrainOverlay)pass.SetFragmentUniform(0,&layer,sizeof(layer));
    pass.DrawIndexed(draw.Section.IndexCount,instanceCount,draw.Section.FirstIndex,0,instanceBase);
    ++_Statistics.DrawCalls;_Statistics.Triangles+=std::uint64_t(draw.Section.IndexCount/3)*instanceCount;
    if(draw.ReflectionProbeIndex)++_Statistics.ReflectionProbeDrawCalls;
    return true;
}
}
