#include "RuntimeRenderer.h"
#include "RuntimePickingMath.h"
#include "RuntimeVegetationCoverage.h"
#include "RuntimeVegetationDistance.h"
#include "Resources/BuiltinMeshes.h"
#include "GRuntime.h"
#include "GameObject.h"
#include "Scene.h"
#include <exception>
#include <cmath>
#include <limits>

namespace {
struct QueryScope {
    bool& Busy;
    explicit QueryScope(bool& busy):Busy(busy) {Busy=true;}
    ~QueryScope() {Busy=false;}
};
}
namespace GRuntime {
struct Renderer::MeshRayQuery {
    using Vector=PickingMath::Vector;
    const Renderer& View;
    Vector Origin,Direction;
    const RenderedCamera* Camera=nullptr;
    double Nearest=std::numeric_limits<double>::infinity();
    SceneRaycastHit Hit{};

    WorldPoint Eye() const {return Camera?Camera->Camera.Position:WorldPoint{}+Origin;}

    struct Surface {
        const MaterialRenderData* Mask=nullptr;
        const TextureGPU* Texture=nullptr;
    };
    static bool PrepareSurface(Renderer& renderer,MeshGPU& mesh,const ResourceReference& reference,
            Material& material,Surface& surface) {
        const auto& data=material.Data;
        const bool masked=data.ShadingModel==MaterialShadingModel::Lit&&(data.AlphaClip||data.Billboard);
        PreparedDraw draw;
        draw.Mesh=&mesh;draw.Material=&data;draw.CachedMaterial=&material;
        if(!renderer.PrepareMaterialTextures(draw))return false;
        if(!masked)return true;
        // Do not retain normals/UVs or duplicate texture payloads for the
        // ordinary opaque path. These caches are evicted with the GPU entries.
        if(mesh.PickVertices.empty()) {
            MeshRenderData vertices;
            std::string error;
            const auto loaded=IsBuiltinResource(reference)?BuiltinMeshes::Load(reference,vertices,error):
                renderer._Resources.LoadMesh(reference,vertices,error);
            if(!loaded||!mesh.CachePickVertices(vertices)) {
                renderer.Diagnostic("Cannot read picking attributes for mesh "+reference.Guid+": "+error);
                return false;
            }
        }
        if(data.AlphaClip&&mesh.Data.UVOffset>=0&&!data.BaseColorTexture.Guid.empty()) {
            if(!draw.Texture)return false; // A pending masked texture is not drawable.
            if(draw.Texture->PickMips.empty()) {
                TextureRenderData pixels;
                std::string error;
                if(!renderer._Resources.LoadTexture(data.BaseColorTexture,pixels,error)||!draw.Texture->CachePickAlpha(pixels)) {
                    renderer.Diagnostic("Cannot read picking alpha for texture "+data.BaseColorTexture.Guid+": "+error);
                    return false;
                }
            }
            surface.Texture=draw.Texture;
        }
        surface.Mask=&data;
        return true;
    }

    // The UV plane is periodic for Repeat, folded for MirroredRepeat, and
    // clamped at the outside texel for ClampToEdge. Linear taps straddle seams.
    static double Address(double u,TextureAddressMode mode) {
        if(mode==TextureAddressMode::Repeat)return u-std::floor(u);
        if(mode==TextureAddressMode::MirroredRepeat)return 1-std::abs(1-std::fmod(std::abs(u),2.));
        return std::clamp(u,0.,1.);
    }
    static double Alpha(const TextureGPU::PickMip& mip,const SamplerSettings& sampler,
            double u,double v,TextureFilter filter) {
        const auto index=[](std::int64_t i,std::uint32_t count,TextureAddressMode mode) {
            if(mode==TextureAddressMode::Repeat)return std::size_t((i+count)%count);
            return std::size_t(std::clamp<std::int64_t>(i,0,count-1));
        };
        const auto texel=[&](std::int64_t x,std::int64_t y) {
            const auto i=index(y,mip.Height,sampler.AddressV)*mip.Width+index(x,mip.Width,sampler.AddressU);
            if(mip.Alpha.size()==std::size_t(mip.Width)*mip.Height)return mip.Alpha[i]/255.;
            // RGBA16Float alpha is linear even for HDR textures.
            const unsigned half=mip.Alpha[2*i]|(mip.Alpha[2*i+1]<<8);
            const int exponent=(half>>10)&31;
            const double value=std::ldexp(double((half&1023)+(exponent?1024:0)),std::max(1,exponent)-25);
            return half&0x8000?-value:value;
        };
        const auto x=Address(u,sampler.AddressU)*mip.Width;
        const auto y=Address(v,sampler.AddressV)*mip.Height;
        if(filter==TextureFilter::Nearest)
            return texel(std::min<std::int64_t>(std::int64_t(x),mip.Width-1),
                         std::min<std::int64_t>(std::int64_t(y),mip.Height-1));
        const auto x0=std::int64_t(std::floor(x-.5)),y0=std::int64_t(std::floor(y-.5));
        const auto fx=x-.5-x0,fy=y-.5-y0;
        return std::lerp(std::lerp(texel(x0,y0),texel(x0+1,y0),fx),
                         std::lerp(texel(x0,y0+1),texel(x0+1,y0+1),fx),fy);
    }
    // Differentiate projected triangle edges at the intersection. This uses
    // the submitted camera's physical pixels even for a rotated or scaled mesh.
    double Footprint(WorldPoint hit,Vector e1,Vector e2,Vector2 uv1,Vector2 uv2,
            const TextureGPU::PickMip& mip) const {
        if(!Camera)return 0;
        const auto& m=Camera->ViewProjection;
        const auto clip=m*Vector4d{hit.X,hit.Y,hit.Z,1};
        if(!(clip.W>0))return 0;
        const auto screen=[&](Vector edge) {
            const auto q=m*Vector4d{edge.X,edge.Y,edge.Z,0};
            const auto rows=View._SceneSampleRows;
            return Vector{(q.X-clip.X/clip.W*q.W)*Camera->Width*(rows?2:1)/(2*clip.W),
                          (q.Y-clip.Y/clip.W*q.W)*Camera->Height*(rows?rows:1)/(2*clip.W),0};
        };
        const auto a=screen(e1),b=screen(e2);
        const double det=a.X*b.Y-b.X*a.Y;
        if(std::abs(det)<1e-15)return 0;
        const auto extent=[&](double da,double db) {
            return std::hypot((da*uv1.X+db*uv2.X)*mip.Width,(da*uv1.Y+db*uv2.Y)*mip.Height)/std::abs(det);
        };
        return std::max(extent(b.Y,-a.Y),extent(-b.X,a.X));
    }
    bool Covers(const Surface& surface,const MeshGPU& mesh,std::uint32_t first,Vector weights,
            WorldPoint hit,Vector e1,Vector e2) const {
        const auto& material=*surface.Mask;
        const auto& a=mesh.PickVertices[mesh.Indices[first]];
        const auto& b=mesh.PickVertices[mesh.Indices[first+1]];
        const auto& c=mesh.PickVertices[mesh.Indices[first+2]];
        float alpha=material.BaseColor.A*float(a.Alpha*weights.X+b.Alpha*weights.Y+c.Alpha*weights.Z);
        if(surface.Texture) {
            const auto& mips=surface.Texture->PickMips;
            const auto& sampler=surface.Texture->PickSampler;
            const auto st=material.BaseColorTextureST;
            const double u=(a.UV.X*weights.X+b.UV.X*weights.Y+c.UV.X*weights.Z)*st.X+st.Z;
            const double v=(a.UV.Y*weights.X+b.UV.Y*weights.Y+c.UV.Y*weights.Z)*st.Y+st.W;
            const auto delta=[&](Vector2 uv){return Vector2{(uv.X-a.UV.X)*st.X,(uv.Y-a.UV.Y)*st.Y};};
            const double extent=Footprint(hit,e1,e2,delta(b.UV),delta(c.UV),mips[0]);
            const auto filter=extent>1?sampler.MinFilter:sampler.MagFilter;
            const auto lod=std::min(std::log2(std::max(1.,extent)),double(mips.size()-1));
            const auto level=std::size_t(lod+(sampler.MipFilter==TextureFilter::Nearest?.5:0));
            double sampled=Alpha(mips[level],sampler,u,v,filter);
            if(sampler.MipFilter==TextureFilter::Linear&&level+1<mips.size())
                sampled=std::lerp(sampled,Alpha(mips[level+1],sampler,u,v,filter),lod-level);
            alpha*=float(sampled);
        }
        // A single ray samples the actual triangle at the cursor, not the
        // resolved background. At half coverage use the authored cutoff.
        return alpha>=material.AlphaCutoff;
    }

    unsigned PixelRank(WorldPoint hit) const {
        // Raycast also accepts rays unrelated to the eye, so project each
        // candidate hit to the physical pixel used by the coverage shader.
        if(!Camera)return VegetationCoverage::Rank(0,0);
        const auto p=hit-Eye();
        const auto clip=Mat4d(Camera->RelativeViewProjection)*Vector4d{p.X,p.Y,p.Z,1};
        if(!(clip.W>0))return VegetationCoverage::Rank(0,0);
        const auto pixel=[](double ndc,unsigned size) {
            return size&&std::isfinite(ndc)?unsigned(std::clamp((ndc+1)*.5*size,0.,double(size-1))):0u;
        };
        const auto rows=View._SceneSampleRows;
        return VegetationCoverage::Rank(pixel(clip.X/clip.W,Camera->Width*(rows?2:1)),
                                        pixel(-clip.Y/clip.W,Camera->Height*(rows?rows:1)));
    }
    bool BillboardVisible(const MeshGPU& mesh,std::uint32_t first,Vector weights,std::span<const Mat4> palette,
            const Mat4d& model,const Mat4d& inverse,unsigned rank,float mode) const {
        // ClipLitSurface uses the non-interpolated local top flag and the
        // interpolated transformed normal, before the normal map.
        const auto a=CardNormal(mesh,mesh.Indices[first],palette);
        const auto transformed=[&](Vector localNormal) {
            const auto axis=[&](unsigned col) {
                return localNormal.X*inverse(0,col)+localNormal.Y*inverse(1,col)+localNormal.Z*inverse(2,col);
            };
            const Vector normal{axis(0),axis(1),axis(2)};
            const auto square=normal.Dot(normal);
            return square>1e-12?normal/std::sqrt(square):Vector{0,1,0};
        };
        const auto normal=transformed(a)*weights.X+
            transformed(CardNormal(mesh,mesh.Indices[first+1],palette))*weights.Y+
            transformed(CardNormal(mesh,mesh.Indices[first+2],palette))*weights.Z;
        const auto toEye=Eye()-model.Translation();
        const auto tilt=float(std::abs(Camera?Camera->Camera.View(2,1):Direction.Y));
        Vector3 worldNormal,worldEye,localNormal,localEye;
        if(!RuntimeMath::TryNarrow(normal,worldNormal)||!RuntimeMath::TryNarrow(toEye,worldEye)||
           !RuntimeMath::TryNarrow(a,localNormal)||!RuntimeMath::TryNarrow(inverse.TransformVector(toEye),localEye))return false;
        return VegetationCoverage::Card(rank,mode,worldNormal,a.Y>.5,worldEye,tilt,localNormal,localEye);
    }
    static Vector CardNormal(const MeshGPU& mesh,std::uint32_t index,std::span<const Mat4> palette) {
        const Vector normal(mesh.PickVertices[index].Normal);
        if(palette.empty())return normal;
        // Same inverse-transpose of the blended skin matrix as the vertex shader.
        const auto& skin=mesh.Skin[index];
        Vector axis[3];
        for(unsigned i=0;i<4;++i) {
            const auto& m=palette[skin.Bones[i]];
            for(unsigned j=0;j<3;++j)axis[j]=axis[j]+Vector{m(0,j),m(1,j),m(2,j)}*skin.Weights[i];
        }
        const auto x=axis[1].Cross(axis[2]);
        const double determinant=axis[0].Dot(x);
        if(std::abs(determinant)<=1e-12)return normal;
        return (x*normal.X+axis[2].Cross(axis[0])*normal.Y+axis[0].Cross(axis[1])*normal.Z)/determinant;
    }

    struct LocalRay {Vector Origin,Direction;};
    LocalRay ToLocal(const Mat4d& inverse) const {
        // Keep t in world units under nonuniform scale.
        return {PickingMath::Transform(inverse,Origin,1),PickingMath::Transform(inverse,Direction,0)};
    }
    bool IntersectsWorldBounds(const Mat4d& model,Vector3 minimum,Vector3 maximum) const {
        const auto bounds=PickingMath::TransformBounds(model,minimum,maximum);
        return PickingMath::IntersectBounds(Origin,Direction,bounds.Min()-WorldPoint{},bounds.Max()-WorldPoint{},Nearest);
    }
    bool IntersectsMesh(const LocalRay& ray,const MeshGPU& mesh) const {
        return !mesh.CullBoundsKnown||PickingMath::IntersectBounds(ray.Origin,ray.Direction,
            Vector(mesh.CullMinimum),Vector(mesh.CullMaximum),Nearest);
    }
    void TestSection(std::uint64_t owner,const Mat4d& model,const Mat4d& inverse,const LocalRay& ray,const MeshGPU& mesh,
            const std::vector<Vector3>& positions,const MeshSection& section,std::uint32_t sectionIndex,
            const Surface& surface,std::span<const Mat4> palette={},std::uint32_t partIndex=0,std::uint64_t instanceID=0,
            unsigned fade=0,const Mat4d* originalPlantModel=nullptr) {
        const float mode=surface.Mask&&surface.Mask->Billboard?View.BillboardMode(mesh):0.f;
        // Wind moves the triangle and its UV footprint. Card selection uses
        // the original fan directions so that gusts cannot switch atlas views.
        const auto& cardModel=originalPlantModel?*originalPlantModel:model;
        const bool movingCard=mode>0&&originalPlantModel&&View._VegetationWind.W>0;
        Mat4d cardInverse;
        if(movingCard&&!RuntimeMath::TryInverseAffine(cardModel,cardInverse))return;
        for(std::uint32_t offset=0;offset<section.IndexCount;offset+=3) {
            const auto first=section.FirstIndex+offset;
            const Vector a(positions[mesh.Indices[first]]),b(positions[mesh.Indices[first+1]]),c(positions[mesh.Indices[first+2]]);
            double distance=0;
            Vector weights;
            if(!PickingMath::Intersect(ray.Origin,ray.Direction,a,b,c,distance,surface.Mask?&weights:nullptr)||distance>=Nearest)continue;
            const auto position=WorldPoint{}+(Origin+Direction*distance);
            const auto rank=fade||mode>=2?PixelRank(position):0u;
            if(fade&&!VegetationCoverage::Keep(rank,fade))continue;
            const auto firstEdge=model.TransformVector(b-a),secondEdge=model.TransformVector(c-a);
            if(surface.Mask) {
                // GPU winding is reversed for mirrored models. A local-space
                // face test therefore needs no additional determinant sign.
                if(!surface.Mask->DoubleSided&&(b-a).Cross(c-a).Dot(ray.Direction)>=0)continue;
                if(mode>0&&!BillboardVisible(mesh,first,weights,palette,cardModel,movingCard?cardInverse:inverse,rank,mode))continue;
                if(surface.Mask->AlphaClip&&!Covers(surface,mesh,first,weights,position,firstEdge,secondEdge))continue;
            }
            // Cross transformed edges directly. This is the inverse-transpose
            // normal with mirrored winding preserved, without subtracting world points.
            Vector normalized;
            if(!firstEdge.Cross(secondEdge).TryNormalize(normalized))continue;
            Vector3 worldNormal;
            if(!RuntimeMath::TryNarrow(normalized,worldNormal)||!RuntimeMath::IsFinite(position))continue;
            Nearest=distance;
            Hit={owner,distance,position,worldNormal,first/3,sectionIndex,partIndex,instanceID};
        }
    }
};

void Renderer::PickVegetation(const TerrainVegetationData& data,const Mat4d& world,std::uint64_t owner,
        const VegetationCell* resident,const Scene& scene,MeshRayQuery& query) {
    if(data.Instances.empty()||data.Parts.empty())return;
    const bool windy=_VegetationWind.W>0;
    if(!windy&&resident&&resident->HasBounds&&!query.IntersectsWorldBounds(world,resident->Minimum,resident->Maximum))return;

    struct Section {std::uint32_t Index;MeshRayQuery::Surface Surface;};
    struct Part {
        MeshGPU* Mesh=nullptr;
        Mat4 LocalTransform;
        std::vector<Section> Sections;
        VegetationPartRange Range;
    };
    const bool useResident=query.Camera&&resident&&resident->ResourcesReady&&!resident->SkippedTransforms;
    const bool authored=std::any_of(data.Parts.begin(),data.Parts.end(),[](const auto& part) {
        return part.MinDistance>0||part.MaxDistance>0;
    });
    const bool automatic=!authored&&_VegetationLODEnabled;
    const auto revision=scene.GetRenderRevision();
    std::vector<Part> parts(data.Parts.size());
    for(std::size_t i=0;i<parts.size();++i) {
        if(data.Parts[i].Casting==ShadowCastingMode::ShadowsOnly)continue;
        // Provider calls can replace component data. Borrow no part references across them.
        const auto source=data.Parts[i];
        auto& part=parts[i];
        part.LocalTransform=source.LocalTransform;
        if(!useResident&&authored)part.Range=MakeVegetationPartRange(source.MinDistance,source.MaxDistance,data.Parts);
        part.Mesh=Mesh(source.Mesh,!useResident&&automatic);
        if(part.Mesh&&part.Mesh->Data.Bones.empty()&&part.Mesh->Data.TerrainMaterials.empty()) {
            for(const auto& section:part.Mesh->Data.Sections) {
                if(!section.IndexCount)continue;
                MeshRayQuery::Surface surface;
                if(section.MaterialSlot<source.Materials.size()) {
                    const auto& reference=source.Materials[section.MaterialSlot];
                    if(!reference.Guid.empty()||reference.LocalID) {
                        auto* material=MaterialData(reference);
                        if(!material||!material->Data.Shader.Guid.empty())continue;
                        if(!MeshRayQuery::PrepareSurface(*this,*part.Mesh,source.Mesh,*material,surface))continue;
                    }
                }
                part.Sections.push_back({static_cast<std::uint32_t>(&section-part.Mesh->Data.Sections.data()),surface});
            }
        }
        if(scene.GetRenderRevision()!=revision)return;
    }
    const auto rootOf=[&](const TerrainVegetationInstance& plant) {
        const auto& t=plant.LocalTransform;
        return world.TransformPoint({t(0,3),t(1,3),t(2,3)});
    };
    const auto test=[&](std::uint32_t partIndex,std::uint64_t instanceID,WorldPoint root,
            const Mat4d& original,const MeshGPU* mesh,unsigned fade) {
        const auto& part=parts[partIndex];
        if(!mesh||part.Sections.empty())return;
        const auto model=windy?VegetationCoverage::WindModel(original,root,_VegetationWind):original;
        if(mesh->CullBoundsKnown&&!query.IntersectsWorldBounds(model,mesh->CullMinimum,mesh->CullMaximum))return;
        Mat4d inverse;
        if(!RuntimeMath::TryInverseAffine(model,inverse))return;
        const auto local=query.ToLocal(inverse);
        if(!query.IntersectsMesh(local,*mesh))return;
        for(const auto& binding:part.Sections) {
            const auto& section=mesh->Data.Sections[binding.Index];
            query.TestSection(owner,model,inverse,local,*mesh,mesh->Positions,section,binding.Index,binding.Surface,
                {},partIndex,instanceID,fade,&original);
        }
    };
    if(useResident) {
        // A complete cell stores every part in source order for every plant.
        for(std::size_t i=0;i<resident->LocalTransforms.size();++i) {
            const auto part=static_cast<std::uint32_t>(i%parts.size());
            const auto& draw=_SceneObjects[resident->First+i];
            if(draw.VegetationRangeCulled)continue;
            const auto& plant=data.Instances[draw.PlantOrdinal];
            const auto root=windy?rootOf(plant):WorldPoint{};
            test(part,plant.ID,root,draw.WorldModel,draw.RenderGeometry(),draw.VegetationFade);
            if(draw.HasSecondaryLOD())test(part,plant.ID,root,draw.WorldModel,draw.RenderGeometry(true),draw.VegetationFade^64u);
        }
    } else {
        const auto width=_VegetationEffects.LODTransitionWidth;
        for(const auto& plant:data.Instances) {
            const auto root=rootOf(plant);
            const auto delta=root-query.Eye();
            const auto distanceSquared=delta.Dot(delta);
            const auto lod=automatic?SelectAutomaticVegetationLOD(distanceSquared,width):VegetationDistanceSelection{};
            for(std::uint32_t i=0;i<parts.size();++i) {
                const auto& part=parts[i];
                if(!part.Mesh||part.Sections.empty())continue;
                const bool simplified=automatic&&part.Mesh->VegetationLODs[0];
                const auto choice=authored?SelectVegetationPart(part.Range,distanceSquared,width):
                    (simplified?ResolveAutomaticVegetationLOD(lod,bool(part.Mesh->VegetationLODs[1])):
                        VegetationDistanceSelection{});
                if(choice.Culled)continue;
                const auto model=world*(plant.LocalTransform*part.LocalTransform);
                const auto geometry=[&](unsigned level) {
                    return part.Mesh->VegetationGeometry(level);
                };
                test(i,plant.ID,root,model,geometry(choice.LOD),choice.Fade);
                if(simplified&&choice.Fade)test(i,plant.ID,root,model,geometry(choice.SecondaryLOD),choice.Fade^64u);
            }
        }
    }
}

bool Renderer::BeginQuery(IScene* scene) {
    if(_Rendering || _Runtime.IsExecuting() || _Runtime.IsConstructing()) return Fail("Renderer query cannot run inside a Runtime/provider callback, construction or Render");
    _Error.clear();
    auto* state=_Runtime.Find(scene);
    if(!_Runtime.IsUsable(state) || state->SceneOwner!=scene) return Fail("Renderer query requires a live scene owned by this Runtime");
    return true;
}
bool Renderer::QueryObject(IScene* scene,std::uint64_t objectID,IGameObject*& object,MeshGPU*& mesh,Mat4d& model) {
    object=nullptr;mesh=nullptr;
    auto* state=_Runtime.Find(objectID);
    if(!_Runtime.IsInScene(state) || state->SceneOwner!=scene) return false;
    object=_Runtime.QueryGameObject(objectID);
    auto* component=object->GetComponent<IMeshComponent>();
    if(!component) return false;
    model=object->GetTransform()->GetPresentationWorldMatrix();Mat4d inverse;
    if(!RuntimeMath::IsFinite(model) || !RuntimeMath::TryInverseAffine(model,inverse)) return false;
    const auto* renderer=object->GetComponent<IMeshRendererComponent>();
    const bool surface=renderer&&renderer->GetSurfaceBinding();
    if(surface) {
        const auto preview=_MeshPreviews.find(objectID);
        if(preview!=_MeshPreviews.end())mesh=&preview->second->Geometry;
    }
    if(!mesh)mesh=Mesh(component->GetMesh(),false,surface);
    return mesh!=nullptr;
}
bool Renderer::Raycast(IScene* scene,const WorldRay& worldRay,SceneRaycastHit& hit,std::uint32_t cullingMask) {
    hit={};
    if(!BeginQuery(scene)) return false;
    Vector3d direction;
    if(!RuntimeMath::IsFinite(worldRay.Origin) || !worldRay.Direction.TryNormalize(direction)) return Fail("Raycast requires a finite origin and a nonzero finite direction");
    QueryScope query(_Rendering);RuntimeOperation operation(_Runtime);
    try {
        SyncRevision();
        if(!cullingMask) return false;
        const auto* camera=_HasRenderedCamera&&_RenderedCamera.SceneID==scene->GetInstanceID()?&_RenderedCamera:nullptr;
        MeshRayQuery query{*this,worldRay.Origin-WorldPoint{},PickingMath::Vector(direction),camera};
        const auto& sceneState=static_cast<const Scene&>(*scene);
        std::vector<IGameObject*> pending{scene};
        while(!pending.empty()) {
            auto* object=pending.back();pending.pop_back();
            for(std::size_t index=object->GetChildCount();index>0;--index) pending.push_back(object->GetChild(index-1));
            if(!(cullingMask&(std::uint32_t{1}<<object->GetLayer())))continue;
            auto* renderer=object->GetComponent<IMeshRendererComponent>();
            auto* component=object->GetComponent<IMeshComponent>();
            auto* vegetation=object->GetComponent<ITerrainVegetationComponent>();
            const bool pickMesh=renderer&&component&&renderer->IsVisible()&&
                renderer->GetShadowCastingMode()!=ShadowCastingMode::ShadowsOnly;
            if((!pickMesh&&!vegetation)||!object->IsActiveInHierarchy())continue;
            const Mat4d model=object->GetTransform()->GetPresentationWorldMatrix();Mat4d inverse;
            if(!RuntimeMath::IsFinite(model) || !RuntimeMath::TryInverseAffine(model,inverse)) continue;
            const bool useDrawGeometry=_ObjectSnapshotKnown&&_ObjectSceneID==scene->GetInstanceID()&&
                _ObjectSceneRevision==sceneState.GetRenderRevision();
            if(vegetation) {
                const auto cell=useDrawGeometry?_VegetationCells.find(object->GetInstanceID()):_VegetationCells.end();
                if(const auto* data=_VegetationStream.Find(object->GetInstanceID(),vegetation->GetData()))
                    PickVegetation(*data,model,object->GetInstanceID(),
                        cell!=_VegetationCells.end()?&cell->second:nullptr,sceneState,query);
            }
            if(!pickMesh)continue;
            MeshGPU* mesh=nullptr;
            if(useDrawGeometry) {
                const auto found=_SceneObjectIndices.find(object->GetInstanceID());
                if(found!=_SceneObjectIndices.end()&&found->second<_SceneObjects.size()) {
                    const auto& draw=_SceneObjects[found->second];
                    if(!draw.MeshPreview)mesh=draw.Geometry;
                }
            }
            const bool surface=renderer->GetSurfaceBinding()!=nullptr;
            if(surface) {
                const auto preview=_MeshPreviews.find(object->GetInstanceID());
                if(preview!=_MeshPreviews.end())mesh=&preview->second->Geometry;
            }
            if(!mesh)mesh=Mesh(component->GetMesh(),false,surface);
            if(!mesh)continue;
            const auto local=query.ToLocal(inverse);
            const bool skinned=object->GetComponent<ISkinnedMeshRendererComponent>()!=nullptr;
            DrawObject look;
            CaptureAppearance(look,*renderer);
            if(surface) {
                look.ObjectID=object->GetInstanceID();
                look.Mesh=component->GetMesh();
                const auto preview=_MeshPreviews.find(look.ObjectID);
                if(preview!=_MeshPreviews.end())look.MeshPreview=preview->second->Source.Mesh.get();
            }
            if((mesh->Morph||surface)&&!ResolveGeometry(look,*mesh))continue;
            if(!skinned&&mesh->CullBoundsKnown&&!query.IntersectsWorldBounds(model,look.Minimum(*mesh),look.Maximum(*mesh)))continue;
            if(!skinned&&!look.Shape&&!query.IntersectsMesh(local,*mesh))continue;
            std::vector<Vector3> posedPositions;
            std::vector<Mat4> palette;
            if(skinned||look.Shape) {
                const auto pose=SkinMatrices(*object,*mesh,palette);
                if(!pose)continue;
                if(skinned&&(mesh->Morph||surface)) {
                    Bounds bounds;
                    if(!SkinPoseBounds(*mesh,*pose,bounds,look.Shape.get())||
                       !query.IntersectsWorldBounds(model,bounds.Min(),bounds.Max()))continue;
                }
                if(!PosedPositions(*mesh,*pose,posedPositions,look.Shape.get()))continue;
                // A provider callback below may replace the component's pose.
                if(pose->data()!=palette.data())palette.assign(pose->begin(),pose->end());
            }
            const auto& positions=skinned||look.Shape?posedPositions:mesh->Positions;
            for(const auto& section:mesh->Data.Sections) {
                // Only the terrain base determines coverage. Target layer
                // vertex weights are not an opacity channel.
                const auto& terrain=mesh->Data.TerrainMaterials;
                Material* cached=nullptr;
                if(!terrain.empty()&&!terrain.front().Guid.empty())cached=MaterialData(terrain.front());
                if(!cached&&section.MaterialSlot<renderer->GetMaterialCount()) {
                    const auto reference=renderer->GetMaterial(section.MaterialSlot);
                    if(!reference.Guid.empty()||reference.LocalID) {
                        if(auto* original=MaterialData(reference))cached=ResolveAppearance(look,section.MaterialSlot,original);
                        if(!cached&&terrain.empty())continue;
                    } else if(look.Look)cached=ResolveAppearance(look,section.MaterialSlot,nullptr);
                }
                MeshRayQuery::Surface surface;
                if(cached) {
                    const auto& data=cached->Data;
                    if(data.ShadingModel==MaterialShadingModel::Lit&&(data.AlphaClip||data.Billboard)) {
                        const auto meshReference=component->GetMesh();
                        if(!MeshRayQuery::PrepareSurface(*this,*mesh,meshReference,*cached,surface)&&terrain.empty())continue;
                    } else if(terrain.empty()&&mesh->Data.UVOffset>=0&&!data.BaseColorTexture.Guid.empty()&&
                              !Texture(data.BaseColorTexture))continue;
                }
                query.TestSection(object->GetInstanceID(),model,inverse,local,*mesh,positions,section,
                    static_cast<std::uint32_t>(&section-mesh->Data.Sections.data()),surface,palette);
            }
        }
        if(!query.Hit.ObjectID)return false;
        hit=query.Hit;return true;
    } catch(const std::exception& exception) {return Fail(std::string("Runtime Raycast: ")+exception.what());}
    catch(...) {return Fail("Unexpected Runtime Raycast failure");}
}
}
