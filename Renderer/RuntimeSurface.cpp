#include "RuntimeRenderer.h"
#include "Api/RuntimeSurfaceBinding.h"
#include "GRuntime.h"
#include "GameObject.h"
#include "Shaders/GeneratedMorphShaders.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace GRuntime {
namespace {
using namespace EmbeddedShaders;
#define SURFACE_CODE(Type) {GRHI::ShaderCodeFormat::Type,FollowSurface##Type,sizeof(FollowSurface##Type),FollowSurface##Type##Entry, \
    FollowSurfaceSamplers,FollowSurfaceUniforms,FollowSurfaceStorageBuffers}
constexpr GRHI::ShaderCode Codes[]={SURFACE_CODE(SPIRV),SURFACE_CODE(MSL),SURFACE_CODE(DXIL)};
#undef SURFACE_CODE
static_assert(FollowSurfaceStorageBuffers==3&&FollowSurfaceUniforms==1&&!FollowSurfaceSamplers);

struct SurfaceRecord {
    std::uint32_t Indices[3]; float Weight;
    Vector3 Barycentric; float OffsetX;
    Vector3 Tangent; float OffsetY;
    Vector3 Normal; float OffsetZ;
    Vector3 Anchor; float Pad0=0;
    Vector3 Position; float Pad1=0;
    Vector3 OwnNormal; float Pad2=0;
    Vector4 OwnTangent;
};
static_assert(sizeof(SurfaceRecord)==128);

float Extent(Vector3 v) {return std::max({std::abs(v.X),std::abs(v.Y),std::abs(v.Z)});}
}

// Each mesh generation owns its own weak index. No live object, scene,
// provider callback or borrowed mesh pointer is kept by a compiled mapping.
struct Renderer::SurfaceCache {
    struct Mapping {
        std::shared_ptr<const SurfaceBindingData> Data;
        std::shared_ptr<SurfaceCache> Source;
        std::vector<SurfaceRecord> Records;
        std::unique_ptr<GRHI::IBuffer> Buffer;
        std::vector<std::weak_ptr<MorphShape>> Shapes;
        float Radius=0;
    };
    struct Basis {Vector3 Normal{}; Vector4 Tangent{};};
    std::vector<Basis> Base;
    std::vector<std::weak_ptr<Mapping>> Mappings;
};
struct Renderer::SurfaceShape {
    std::shared_ptr<SurfaceCache::Mapping> Map;
    std::shared_ptr<MorphShape> Driver,Own;
    std::unique_ptr<MorphSource::ExactQuery> Query;
};

bool Renderer::CaptureSurfaceBase(const MeshGPU& mesh,const MeshRenderData& data) {
    if(data.VertexCount!=mesh.Positions.size()||data.Bytes.empty())return false;
    if(!mesh.Surface)mesh.Surface=std::make_shared<SurfaceCache>();
    auto& base=mesh.Surface->Base;
    base.resize(data.VertexCount);
    for(std::size_t i=0;i<base.size();++i) {
        const auto* vertex=data.Bytes.data()+i*data.VertexStride;
        auto& v=base[i];
        std::memcpy(&v.Normal,vertex+data.NormalOffset,12);
        if(data.TangentOffset>=0)std::memcpy(&v.Tangent,vertex+data.TangentOffset,16);
    }
    return true;
}

bool Renderer::ResolveGeometry(DrawObject& draw,const MeshGPU& mesh,bool measure) {
    if(!draw.FollowsSurface()) {
        ResolveMorph(draw,mesh,measure);
        return true;
    }
    auto previous=std::move(draw.Shape);
    std::string error;
    const bool ok=ResolveSurface(draw,mesh,previous,measure,error);
    draw.MorphResolved=ok;
    draw.Look->BindingFailed=!ok;
    if(!ok) {
        draw.Shape.reset();
        Diagnostic("Surface binding "+std::to_string(draw.Look->Binding.SourceObjectID)+" -> "+
            std::to_string(draw.ObjectID)+": "+error);
    }
    return ok;
}

bool Renderer::ResolveSurface(DrawObject& draw,const MeshGPU& mesh,const std::shared_ptr<MorphShape>& previous,
                              bool measure,std::string& error) {
    const auto binding=draw.Look->Binding;
    const auto reject=[&](const char* reason) {error=reason;return false;};
    auto* target=_Runtime.Find(draw.ObjectID);
    auto* driver=_Runtime.Find(binding.SourceObjectID);
    if(driver==target||!_Runtime.IsInScene(driver)||!_Runtime.IsInScene(target)||driver->SceneOwner!=target->SceneOwner)
        return reject("missing or foreign source");
    auto* node=_Runtime.QueryGameObject(binding.SourceObjectID);
    if(!node)return reject("source object is no longer available");
    auto* component=node->GetComponent<IMeshComponent>();
    auto* renderer=node->GetComponent<IMeshRendererComponent>();
    if(!component||!renderer||renderer->GetSurfaceBinding())return reject("missing source components or chained binding");
    DrawObject source;
    source.ObjectID=binding.SourceObjectID;
    source.Mesh=component->GetMesh();
    CaptureAppearance(source,*renderer);
    const auto preview=_MeshPreviews.find(binding.SourceObjectID);
    const auto* geometry=preview!=_MeshPreviews.end()?&preview->second->Geometry:Mesh(source.Mesh);
    if(!geometry||!geometry->Buffer)return reject("source geometry unavailable");
    if(!mesh.Surface)mesh.Surface=std::make_shared<SurfaceCache>();
    if(!geometry->Surface)geometry->Surface=std::make_shared<SurfaceCache>();
    auto& cache=*mesh.Surface;
    auto& index=cache.Mappings;
    std::shared_ptr<SurfaceCache::Mapping> map;
    std::erase_if(index,[&](const auto& weak) {
        const auto item=weak.lock();
        if(item&&item->Source==geometry->Surface&&item->Data==binding.Data)map=item;
        return !item;
    });
    if(!map) {
        const auto& data=*binding.Data;
        if(data.Points.size()>UINT32_MAX/sizeof(SurfaceRecord))return reject("binding exceeds device address range");
        if(!ValidateSurfaceBinding(data,geometry->Positions,geometry->Indices,mesh.Positions,mesh.Indices,error))
            return false;
        if(!mesh.Morph&&cache.Base.empty()&&!LoadSurfaceBase(mesh,draw))return reject("target vertex attributes unavailable");
        map=std::make_shared<SurfaceCache::Mapping>();
        map->Data=binding.Data;
        map->Source=geometry->Surface;
        const auto& positions=geometry->Positions;
        map->Records.reserve(data.Points.size());
        for(std::size_t i=0;i<data.Points.size();++i) {
            const auto& point=data.Points[i];
            const auto* ids=&geometry->Indices[std::size_t(point.Triangle)*3];
            const auto a=positions[ids[0]],b=positions[ids[1]],c=positions[ids[2]];
            SurfaceFrame frame;
            if(!MakeSurfaceFrame(a,b,c,frame))return reject("degenerate source rest triangle");
            const auto w=point.Barycentric;
            const auto d=point.Offset;
            const auto& normal=mesh.Morph?mesh.Morph->Base[i].Normal:cache.Base[i].Normal;
            const auto& tangent=mesh.Morph?mesh.Morph->Base[i].Tangent:cache.Base[i].Tangent;
            map->Radius=std::max(map->Radius,d.Length());
            map->Records.push_back({{ids[0],ids[1],ids[2]},point.Weight,w,d.X,frame.Tangent,d.Y,frame.Normal,d.Z,
                a*w.X+b*w.Y+c*w.Z,0,mesh.Positions[i],0,normal,0,tangent});
        }
        index.push_back(map);
    }
    if(geometry->Morph)ResolveMorph(source,*geometry,measure);
    if(mesh.Morph)ResolveMorph(draw,mesh,measure);
    auto own=std::move(draw.Shape);
    std::erase_if(map->Shapes,[&](const auto& weak) {
        const auto current=weak.lock();
        if(current&&current->Surface->Driver==source.Shape&&current->Surface->Own==own)draw.Shape=current;
        return !current;
    });
    if(draw.Shape)return true;

    auto result=std::make_shared<MorphShape>();
    auto surface=std::make_shared<SurfaceShape>();
    surface->Map=map;surface->Driver=std::move(source.Shape);surface->Own=std::move(own);
    result->Surface=surface;
    if(previous&&previous.use_count()==1&&previous->Surface&&previous->Surface->Map==map&&!previous->Pending) {
        result->Output=std::move(previous->Output);
        // Keep allocating proportional to live shapes, not animation length.
        // Another follower, viewport or source draw may still use the old input.
        const auto recycle=[](const auto& old,const auto& next) {
            if(!old||!next||old.use_count()!=1||old->Pending||next->Output||old->Source!=next->Source)return;
            next->Output=std::move(old->Output);
            next->Weights=std::move(old->Weights);
        };
        recycle(previous->Surface->Driver,surface->Driver);
        recycle(previous->Surface->Own,surface->Own);
    }
    // The deformed anchor is a convex combination of source vertices.
    // Rotation preserves the lengths of the rest offset and own delta.
    // Blend with the entire possible pre-skin follower envelope (w in [0,1]).
    const auto lo=surface->Driver?surface->Driver->CullMinimum:geometry->CullMinimum;
    const auto hi=surface->Driver?surface->Driver->CullMaximum:geometry->CullMaximum;
    const auto min=surface->Own?surface->Own->CullMinimum:mesh.CullMinimum;
    const auto max=surface->Own?surface->Own->CullMaximum:mesh.CullMaximum;
    const auto d0=mesh.CullMinimum-min,d1=max-mesh.CullMaximum;
    const float delta=Vector3{std::max(d0.X,d1.X),std::max(d0.Y,d1.Y),std::max(d0.Z,d1.Z)}.Length();
    const float size=std::max({Extent(lo),Extent(hi),Extent(min),Extent(max),map->Radius,delta,1.f});
    const float margin=size*64*std::numeric_limits<float>::epsilon();
    const float radius=map->Radius+delta+margin;
    if(!std::isfinite(radius)||size>std::numeric_limits<float>::max()/16)return reject("surface bounds overflow");
    result->CullMinimum={std::min(min.X-margin,lo.X-radius),std::min(min.Y-margin,lo.Y-radius),std::min(min.Z-margin,lo.Z-radius)};
    result->CullMaximum={std::max(max.X+margin,hi.X+radius),std::max(max.Y+margin,hi.Y+radius),std::max(max.Z+margin,hi.Z+radius)};
    result->MinimumSkinWeightSum=mesh.MinimumSkinWeightSum;
    result->MaximumSkinWeightSum=mesh.MaximumSkinWeightSum;
    result->JointBounds=mesh.JointBounds;
    const auto& a=result->CullMinimum;
    const auto& b=result->CullMaximum;
    const double lower[]={a.X,a.Y,a.Z},upper[]={b.X,b.Y,b.Z};
    for(auto& joint:result->JointBounds)for(unsigned axis=0;axis<3;++axis) {
        joint.Center[axis]=(upper[axis]+lower[axis])*.5;
        joint.Extent[axis]=(upper[axis]-lower[axis])*.5;
        joint.Magnitude[axis]=std::abs(joint.Center[axis])+joint.Extent[axis];
    }
    map->Shapes.push_back(result);
    draw.Shape=std::move(result);
    return true;
}

std::unique_ptr<Renderer::MorphSource::ExactQuery>& Renderer::SurfaceQuery(SurfaceShape& surface) {
    return surface.Query;
}

Vector3 Renderer::SurfacePosition(const SurfaceShape& shape,std::uint32_t index) {
    const auto& map=*shape.Map;
    const auto& r=map.Records[index];
    const auto position=[](const std::shared_ptr<MorphShape>& local,Vector3 base,std::uint32_t vertex) {
        if(local) {
            const auto& src=*local->Source;
            const auto& v=src.Base[vertex];
            for(std::uint32_t i=0;i<v.Count;++i) {
                const auto& delta=src.Deltas[v.First+i];
                // MorphVertices rounds each product before adding it. On
                // FMA targets a single ulp here can rotate a thin triangle.
                // Materialize only on CPU queries, never during GPU setup.
                const auto change=delta.Position*local->Factors[delta.First];
                const volatile float x=change.X,y=change.Y,z=change.Z;
                base=base+Vector3{x,y,z};
            }
        }
        return base;
    };
    const SurfaceFrame frame{r.Tangent,r.Normal.Cross(r.Tangent),r.Normal};
    const SurfaceVertex own{position(shape.Own,r.Position,index),{},{}};
    // With no active source morph the GPU uses the stored anchor and frame.
    // A single anchor with unit weight reuses the reference evaluator's rest
    // frame exactly, without retaining another copy of the source mesh.
    auto point=map.Data->Points[index];
    Vector3 a=r.Anchor,b=r.Anchor,c=r.Anchor;
    if(shape.Driver) {
        const auto source=[&](std::uint32_t i){return position(shape.Driver,shape.Driver->Source->Base[i].Position,i);};
        a=source(r.Indices[0]);b=source(r.Indices[1]);c=source(r.Indices[2]);
    } else point.Barycentric={1,0,0};
    SurfaceVertex result;
    if(!EvaluateSurfacePoint(point,frame,a,b,c,r.Position,own,result))
        throw std::runtime_error("Cannot evaluate bound surface point");
    return result.Position;
}

bool Renderer::RecordSurface(GRHI::ICommandBuffer& command,const std::shared_ptr<MorphShape>& shape,MorphSubmission& frame) {
    if(!frame.Seen.insert(shape.get()).second) {++_Statistics.SurfaceCacheHits;return true;}
    const auto& surface=*shape->Surface;
    auto& map=*surface.Map;
    const auto bytes=map.Records.size()*sizeof(MorphSource::Vertex);
    _Statistics.SurfaceOutputBytes+=bytes;
    if(shape->Ready) {++_Statistics.SurfaceCacheHits;return true;}
    if(shape->Pending)return Fail("Concurrent surface computation");
    if(surface.Driver&&!RecordShape(command,surface.Driver,frame))return false;
    if(surface.Own&&!RecordShape(command,surface.Own,frame))return false;
    if(!_SurfacePipeline)_SurfacePipeline.reset(_Device.CreateComputePipeline({Codes,3,1,64,1,1}));
    if(!_SurfacePipeline)return Fail(DeviceError("Create surface compute pipeline"));

    using Usage=GRHI::BufferUsage;
    if(!map.Buffer) {
        const auto size=map.Records.size()*sizeof(SurfaceRecord);
        GRHI::BufferInitialData data{map.Records.data(),size};
        map.Buffer.reset(_Device.CreateBuffer({size,Usage::ComputeStorageRead,false},&data));
        if(!map.Buffer)return Fail(DeviceError("Upload surface binding"));
        _Statistics.SurfaceBindingUploadBytes+=size;
    }
    if(!shape->Output)shape->Output.reset(_Device.CreateBuffer({bytes,Usage::ComputeStorageWrite|Usage::Vertex,false}));
    if(!shape->Output)return Fail(DeviceError("Allocate surface result"));
    frame.Pending.push_back(shape);
    shape->Pending=true;
    GRHI::ComputeStorageBufferBinding output{shape->Output.get(),true};
    auto* pass=command.BeginComputePass({&output,1});
    if(!pass)return Fail(DeviceError("Begin surface compute"));
    struct End {GRHI::ICommandBuffer& Command; GRHI::IComputePass* Pass; ~End(){Command.EndComputePass(Pass);}} end{command,pass};
    const auto* owner=_PlanarShadowSource?_PlanarShadowSource:this;
    if(owner->_GpuTiming)owner->_GpuTiming->Tag(GpuStage::Morph);
    pass->SetPipeline(_SurfacePipeline.get());
    pass->SetStorageBuffer(0,map.Buffer.get());
    pass->SetStorageBuffer(1,surface.Driver?surface.Driver->Output.get():map.Buffer.get());
    pass->SetStorageBuffer(2,surface.Own?surface.Own->Output.get():map.Buffer.get());
    const auto vertices=static_cast<std::uint32_t>(map.Records.size());
    const auto groups=(vertices+63)/64;
    const auto width=std::min(65535u,groups);
    const std::uint32_t range[]={vertices,width*64,surface.Driver?1u:0u,surface.Own?1u:0u};
    pass->SetUniform(0,range,sizeof(range));
    pass->Dispatch(width,(groups+width-1)/width,1);
    ++_Statistics.SurfaceDispatches;
    _Statistics.SurfaceVertices+=vertices;
    return true;
}
}
