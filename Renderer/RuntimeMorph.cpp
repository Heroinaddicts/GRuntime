#include "RuntimeRenderer.h"
#include "Api/RuntimeMaterialOverrides.h"
#include "GRuntime.h"
#include "RuntimeMath.h"
#include "Shaders/GeneratedMorphShaders.h"
#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstring>
#include <limits>
#include <set>

namespace GRuntime {
namespace {
using namespace EmbeddedShaders;
#define MORPH_CODE(Type) {GRHI::ShaderCodeFormat::Type,MorphVertices##Type,sizeof(MorphVertices##Type),MorphVertices##Type##Entry, \
    MorphVerticesSamplers,MorphVerticesUniforms,MorphVerticesStorageBuffers}
static_assert(MorphVerticesStorageBuffers==3&&MorphVerticesUniforms==1&&!MorphVerticesSamplers);
constexpr GRHI::ShaderCode MorphCodes[]={MORPH_CODE(SPIRV),MORPH_CODE(MSL),MORPH_CODE(DXIL)};
#undef MORPH_CODE

bool Finite(Vector3 v) {return std::isfinite(v.X)&&std::isfinite(v.Y)&&std::isfinite(v.Z);}
Vector3 Lower(Vector3 a,Vector3 b) {return {std::min(a.X,b.X),std::min(a.Y,b.Y),std::min(a.Z,b.Z)};}
Vector3 Upper(Vector3 a,Vector3 b) {return {std::max(a.X,b.X),std::max(a.Y,b.Y),std::max(a.Z,b.Z)};}
}

bool Renderer::BuildMorphSource(MeshGPU& mesh) {
    auto& data=mesh.Data;
    if(data.MorphChannels.empty()&&data.TangentOffset<0)return true;
    const auto invalid=[&](const char* error) {mesh.Error=error;return false;};
    constexpr auto limit=std::numeric_limits<std::uint32_t>::max()/sizeof(MorphSource::Vertex);
    std::shared_ptr<MorphSource> source;
    if(!data.MorphChannels.empty()) {
        if(data.VertexCount>limit)return invalid("Morph vertex buffer exceeds device address range");
        source=std::make_shared<MorphSource>();
        source->Base.resize(data.VertexCount);
    }
    for(std::uint32_t i=0;i<data.VertexCount;++i) {
        const auto* input=data.Bytes.data()+std::size_t(i)*data.VertexStride;
        Vector4 tangent{1,0,0,1};
        if(data.TangentOffset>=0) {
            std::memcpy(&tangent,input+data.TangentOffset,16);
            if(!Finite({tangent.X,tangent.Y,tangent.Z})||std::abs(tangent.W)!=1)
                return invalid("Invalid vertex tangent or handedness");
        }
        if(!source)continue;
        auto& base=source->Base[i];
        std::memcpy(&base.Position,input+data.PositionOffset,12);
        std::memcpy(&base.Normal,input+data.NormalOffset,12);
        base.Tangent=tangent;
    }
    if(!source)return true;

    std::set<MorphChannelID> ids;
    std::size_t count=0;
    for(auto& channel:data.MorphChannels) {
        if(!channel.ID||!ids.insert(channel.ID).second||channel.Name.empty()||channel.Name.find('\0')!=channel.Name.npos||
           !IsValidMorphEvaluation(channel))
            return invalid("Invalid morph channel identity, range or default weight");
        float previous=-std::numeric_limits<float>::infinity();
        for(auto& target:channel.Targets) {
            if(!std::isfinite(target.Weight)||target.Weight==0||target.Weight<=previous||
                target.Deltas.size()>limit-count||source->Ranges.size()>=limit)
                return invalid("Invalid morph target order or buffer size");
            previous=target.Weight;
            const auto zero=[](Vector3 v) {return v.X==0&&v.Y==0&&v.Z==0;};
            auto& range=source->Ranges.emplace_back();
            std::uint32_t next=0;
            for(const auto& delta:target.Deltas) {
                if(delta.Vertex<next||delta.Vertex>=data.VertexCount||!Finite(delta.Position)||!Finite(delta.Normal)||!Finite(delta.Tangent))
                    return invalid("Invalid morph delta, duplicate or out-of-range vertex");
                next=delta.Vertex+1;
                if(zero(delta.Position)&&zero(delta.Normal)&&zero(delta.Tangent))continue;
                ++source->Base[delta.Vertex].Count;
                range.Minimum=Lower(range.Minimum,delta.Position);
                range.Maximum=Upper(range.Maximum,delta.Position);
            }
            // Keep the target knot (and validate all its indices), but do not
            // treat explicitly zero sparse records as an effective deformation.
            std::erase_if(target.Deltas,[&](const auto& d){return zero(d.Position)&&zero(d.Normal)&&zero(d.Tangent);});
            count+=target.Deltas.size();
        }
    }
    // Stable transpose. Each thread gathers one original vertex, never a triangle corner.
    source->Deltas.resize(std::max<std::size_t>(1,count));
    source->JointRanges.resize(data.Bones.size());
    std::uint32_t offset=0;
    for(auto& v:source->Base) {v.First=offset;offset+=v.Count;v.Count=0;}
    std::uint32_t index=0;
    for(const auto& channel:data.MorphChannels)for(const auto& target:channel.Targets) {
        for(const auto& delta:target.Deltas) {
            // Expand only the joints influencing each sparse vertex. The
            // initial zero also covers untouched vertices within the joint.
            if(!data.Bones.empty()) {
                const auto* input=data.Bytes.data()+std::size_t(delta.Vertex)*data.VertexStride;
                for(unsigned slot=0;slot<4;++slot) {
                    float weight;
                    std::memcpy(&weight,input+data.BoneWeightsOffset+4*slot,4);
                    if(weight==0)continue;
                    std::uint32_t bone;
                    std::memcpy(&bone,input+data.BoneIndicesOffset+4*slot,4);
                    auto& entries=source->JointRanges[bone];
                    if(entries.empty()||entries.back().Target!=index)entries.push_back({index,{}});
                    auto& bounds=entries.back().Delta;
                    bounds.Minimum=Lower(bounds.Minimum,delta.Position);
                    bounds.Maximum=Upper(bounds.Maximum,delta.Position);
                }
            }
            auto& v=source->Base[delta.Vertex];
            source->Deltas[v.First+v.Count++]={delta.Position,index,delta.Normal,0,
                {delta.Tangent.X,delta.Tangent.Y,delta.Tangent.Z,0}};
        }
        ++index;
    }
    mesh.Morph=std::move(source);
    return true;
}

bool Renderer::CaptureAppearance(DrawObject& draw,const IMeshRendererComponent& renderer) {
    const auto* snapshot=renderer.GetAppearanceSnapshot();
    const auto* binding=renderer.GetSurfaceBinding();
    if(!snapshot&&!binding&&!draw.Look)return false;
    // Source geometry dirties the follower through the same scene journal
    // even if the follower's own appearance revision did not change.
    const bool surfaceChange=binding||draw.FollowsSurface();
    if(surfaceChange) {
        draw.BoundsInitialized=draw.CullBoxKnown=draw.MorphResolved=false;
        if(!binding) {draw.Shape.reset();draw.SkinPoseReady=false;}
    }
    if(!snapshot&&!draw.Look&&binding) {
        draw.Look=std::make_shared<Appearance>();
        draw.Look->Binding=*binding;
        return true;
    }
    // Attaching or clearing a material-only snapshot must not invalidate
    // the effective default weights of an otherwise unmodified mesh.
    if(snapshot&&draw.Look&&!surfaceChange) {
        if(draw.Look->Values.Revision==snapshot->Revision&&draw.Look->Values.Weights==snapshot->Weights)return false;
    }
    const bool sameWeights=snapshot&&draw.Look?draw.Look->Values.Weights==snapshot->Weights:
        (snapshot?snapshot->Weights.empty():draw.Look->Values.Weights.empty());
    if(!sameWeights) {
        draw.MorphResolved=false;
        draw.BoundsInitialized=draw.CullBoxKnown=false;
    }
    if(snapshot&&draw.Look&&std::equal(snapshot->Materials.begin(),snapshot->Materials.end(),
        draw.Look->Values.Materials.begin(),draw.Look->Values.Materials.end(),[](const auto& a,const auto& b) {
            return a.Slot==b.Slot&&a.Name==b.Name&&SameMaterialValue(a.Value,b.Value);
        })) {
        // Keep private texture and shader bindings alive when only weights change.
        draw.Look->Binding=binding?*binding:SurfaceBinding{};
        draw.Look->BindingFailed=false;
        draw.Look->Values.Weights=snapshot->Weights;
        draw.Look->Values.Revision=snapshot->Revision;
        return true;
    }
    if(snapshot||binding) {
        draw.Look=std::make_shared<Appearance>();
        if(snapshot)draw.Look->Values=*snapshot;
        if(binding)draw.Look->Binding=*binding;
    } else draw.Look.reset();
    return true;
}

Renderer::Material* Renderer::ResolveAppearance(DrawObject& object,std::uint32_t slot,Material* base) {
    if(!object.Look||object.Look->Values.Materials.empty())return base;
    auto& look=*object.Look;
    auto& values=look.Values.Materials;
    const auto it=std::lower_bound(values.begin(),values.end(),slot,[](const auto& entry,auto s){return entry.Slot<s;});
    if(it==values.end()||it->Slot!=slot)return base;
    auto [found,created]=look.Materials.try_emplace(slot);
    auto& local=found->second;
    if(created) {
        // An explicitly empty slot denotes the built-in default material.
        // Never use it for a named resource that failed to load.
        static const Material unbound;
        const auto* original=base?base:&unbound;
        local.Template=original;
        const auto last=std::find_if(it,values.end(),[&](const auto& e){return e.Slot!=slot;});
        local.Parameters={it,last};
        local.Data=original->Data;
        local.Surface=original->Surface;
        local.ResourceRevision=original->ResourceRevision;
        local.SortRank=original->SortRank;
        local.Loaded=ApplyMaterialValues(local.Data,slot,values,local.Error);
        // Built-in overrides cannot change the packed surface-map extensions.
        // Custom material textures and uniforms are resolved from local.Data.
    }
    if(local.Loaded)return &local;
    Diagnostic("Material override on "+object.Name+": "+local.Error);
    return nullptr;
}

void Renderer::ResolveMorph(DrawObject& draw,const MeshGPU& mesh,bool measure) {
    struct Measure {
        using Clock=std::chrono::steady_clock;
        std::uint64_t* Total;
        Clock::time_point Start=Total?Clock::now():Clock::time_point{};
        ~Measure() {if(Total)*Total+=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-Start).count();}
    } timer{measure?&_Statistics.MorphResolveNanoseconds:nullptr};
    auto previous=std::move(draw.Shape);
    draw.MorphResolved=true;
    if(!mesh.Morph)return;
    auto& source=*mesh.Morph;
    std::vector<float> weights;
    weights.reserve(mesh.Data.MorphChannels.size());
    std::uint32_t active=0;
    for(const auto& channel:mesh.Data.MorphChannels) {
        auto value=channel.DefaultWeight;
        if(draw.Look) {
            const auto& entries=draw.Look->Values.Weights;
            const auto it=std::lower_bound(entries.begin(),entries.end(),channel.ID,[](const auto& e,auto id){return e.ID<id;});
            if(it!=entries.end()&&it->ID==channel.ID)value=std::clamp(it->Value,channel.MinWeight,channel.MaxWeight);
        }
        if(value!=0) {
            const auto s=ResolveMorphSegment(channel,value);
            if((!s.FirstFactor||channel.Targets[s.First].Deltas.empty())&&
               (!s.SecondFactor||channel.Targets[s.Second].Deltas.empty()))value=0;
        }
        weights.push_back(value);
        if(value!=0)++active;
    }
    if(!active)return;

    auto& cache=source.Shapes;
    if(const auto it=cache.find(weights);it!=cache.end()) {
        draw.Shape=it->second.lock();
        if(draw.Shape)return;
    }
    auto shape=std::make_shared<MorphShape>();
    shape->Source=mesh.Morph;
    // Transfer only exclusively owned allocations. Cycling each entire write
    // lets GRHI protect earlier submissions still referencing the old content.
    if(previous&&previous.use_count()==1&&!previous->Pending&&previous->Source==mesh.Morph) {
        shape->Output=std::move(previous->Output);
        shape->Weights=std::move(previous->Weights);
    }
    shape->Active=active;
    shape->Factors.resize(source.Ranges.size());
    std::size_t offset=0;
    for(std::size_t i=0;i<weights.size();++i) {
        const auto& channel=mesh.Data.MorphChannels[i];
        const auto segment=ResolveMorphSegment(channel,weights[i]);
        shape->Factors[offset+segment.First]+=segment.FirstFactor;
        shape->Factors[offset+segment.Second]+=segment.SecondFactor;
        offset+=channel.Targets.size();
    }
    // The implicit zero delta is part of every range, including sparse targets.
    // Round outwards after each operation, in the same order as the GPU gather.
    Vector3 low{},high{};
    constexpr auto infinity=std::numeric_limits<float>::infinity();
    const auto accumulate=[](float a,float b,float w,float direction) {
        return std::nextafter(a+std::nextafter(b*w,direction),direction);
    };
    const auto expand=[&](const MorphSource::Range& range,float w) {
        if(!w)return;
        // Linear extrapolation can multiply either endpoint by a negative
        // factor. Reverse its interval before rounding outward, for joints too.
        const auto& a=w<0?range.Maximum:range.Minimum;
        const auto& b=w<0?range.Minimum:range.Maximum;
        low={accumulate(low.X,a.X,w,-infinity),accumulate(low.Y,a.Y,w,-infinity),accumulate(low.Z,a.Z,w,-infinity)};
        high={accumulate(high.X,b.X,w,infinity),accumulate(high.Y,b.Y,w,infinity),accumulate(high.Z,b.Z,w,infinity)};
    };
    for(std::size_t i=0;i<shape->Factors.size();++i)expand(source.Ranges[i],shape->Factors[i]);
    const auto guard=(2.f+4.f*active)*std::numeric_limits<float>::epsilon();
    const auto pad=[&](float a,float b,float delta){return guard*(std::max(std::abs(a),std::abs(b))+std::abs(delta));};
    const auto& a=mesh.CullMinimum;
    const auto& b=mesh.CullMaximum;
    low=low-Vector3{pad(a.X,b.X,low.X),pad(a.Y,b.Y,low.Y),pad(a.Z,b.Z,low.Z)};
    high=high+Vector3{pad(a.X,b.X,high.X),pad(a.Y,b.Y,high.Y),pad(a.Z,b.Z,high.Z)};
    shape->CullMinimum=a+low;shape->CullMaximum=b+high;
    shape->JointBounds=mesh.JointBounds;
    shape->MinimumSkinWeightSum=mesh.MinimumSkinWeightSum;
    shape->MaximumSkinWeightSum=mesh.MaximumSkinWeightSum;
    for(auto& joint:shape->JointBounds) {
        low=high=Vector3{};
        for(const auto& entry:source.JointRanges[joint.Joint])expand(entry.Delta,shape->Factors[entry.Target]);
        const double lo[]={low.X,low.Y,low.Z},hi[]={high.X,high.Y,high.Z};
        for(unsigned axis=0;axis<3;++axis) {
            const auto margin=guard*(joint.Magnitude[axis]+std::max(std::abs(lo[axis]),std::abs(hi[axis])));
            joint.Center[axis]+=(lo[axis]+hi[axis])*.5;
            joint.Extent[axis]+=(hi[axis]-lo[axis])*.5+margin;
            joint.Magnitude[axis]=std::abs(joint.Center[axis])+joint.Extent[axis];
        }
    }
    // Amortize stale-key removal. Do not walk every live instance on each edit.
    if(cache.size()>=source.NextSweep) {
        std::erase_if(cache,[](const auto& entry){return entry.second.expired();});
        source.NextSweep=std::max<std::size_t>(64,2*cache.size());
    }
    cache[std::move(weights)]=shape;
    draw.Shape=std::move(shape);
}

Vector3 Renderer::MorphPosition(const MeshGPU& mesh,const MorphShape* shape,std::uint32_t index) {
    if(shape&&shape->Surface)return SurfacePosition(*shape->Surface,index);
    auto p=mesh.Positions[index];
    if(shape) {
        const auto& source=*shape->Source;
        const auto& v=source.Base[index];
        for(std::uint32_t i=0;i<v.Count;++i) {
            const auto& delta=source.Deltas[v.First+i];
            p=p+delta.Position*shape->Factors[delta.First];
        }
    }
    return p;
}

Renderer::MorphSubmission::~MorphSubmission() {
    // CommandScope finishes first, including when an acquired swapchain image
    // forces submission on failure. Never publish results from that path.
    for(auto& shape:Pending) {
        if(shape->Source&&shape->Source->Pending) {
            shape->Source->Ready=Submitted;
            shape->Source->Pending=false;
        }
        shape->Ready=Submitted;
        shape->Pending=false;
    }
}

bool Renderer::RecordMorphDraws(GRHI::ICommandBuffer& command) {
    const PreparedDraw* previous=nullptr;
    for(const auto& draw:_PreparedDraws) {
        if(draw.Object->Shape&&!RecordMorph(command,*draw.Object))return false;
        if(previous&&previous->Mesh==draw.Mesh&&previous->Section.FirstIndex==draw.Section.FirstIndex&&
           previous->Object->Shape!=draw.Object->Shape)++_Statistics.MorphBatchSplits;
        previous=&draw;
    }
    return true;
}

bool Renderer::RecordMorph(GRHI::ICommandBuffer& command,const DrawObject& draw) {
    if(!draw.Shape)return true;
    auto* scope=_PlanarShadowSource?_PlanarShadowSource->_MorphSubmission:_MorphSubmission;
    if(!scope)return Fail("Missing morph submission scope");
    if(!scope->has_value())scope->emplace();
    auto* submission=&scope->value();
    if(!submission->Instances.insert(&draw).second)return true;
    return RecordShape(command,draw.Shape,*submission);
}

bool Renderer::RecordShape(GRHI::ICommandBuffer& command,const std::shared_ptr<MorphShape>& result,MorphSubmission& frame) {
    auto& shape=*result;
    if(shape.Surface)return RecordSurface(command,result,frame);
    auto& source=*shape.Source;
    auto* submission=&frame;
    _Statistics.MorphActiveChannels+=shape.Active;
    if(!shape.Ready)++_Statistics.MorphDirtyInstances;
    if(!submission->Seen.insert(&shape).second) {
        ++_Statistics.MorphCacheHits;
        return true;
    }
    const auto bytes=source.Base.size()*sizeof(MorphSource::Vertex);
    ++_Statistics.MorphUniqueShapes;
    _Statistics.MorphOutputBytes+=bytes;
    _Statistics.MorphPeakOutputBytes=_MorphPeakBytes=std::max(_MorphPeakBytes,_Statistics.MorphOutputBytes);
    if(shape.Ready) {++_Statistics.MorphCacheHits;return true;}
    if(shape.Pending||(source.Pending&&std::none_of(submission->Pending.begin(),submission->Pending.end(),
        [&](const auto& item){return item->Source==shape.Source;})))
        return Fail("Concurrent morph command buffers for the same geometry");
    if(!_MorphPipeline)_MorphPipeline.reset(_Device.CreateComputePipeline({MorphCodes,3,1,64,1,1}));
    if(!_MorphPipeline)return Fail(DeviceError("Create morph compute pipeline"));
    submission->Pending.push_back(result);
    shape.Pending=true;
    using Usage=GRHI::BufferUsage;
    GRHI::BufferUpload uploads[3];
    std::uint32_t count=0;
    const auto input=[&](auto& buffer,const auto& data) {
        const auto size=data.size()*sizeof(data.front());
        if(!buffer)buffer.reset(_Device.CreateBuffer({size,Usage::ComputeStorageRead,false}));
        if(!buffer)return false;
        uploads[count++]={buffer.get(),0,data.data(),size,true};
        return true;
    };
    const bool newSource=!source.Ready&&!source.Pending;
    if(newSource) {
        source.Pending=true;
        if(!input(source.Vertices,source.Base)||!input(source.Targets,source.Deltas))
            return Fail(DeviceError("Allocate morph sparse source"));
    }
    if(!input(shape.Weights,shape.Factors))return Fail(DeviceError("Allocate morph weights"));
    if(!shape.Output)shape.Output.reset(_Device.CreateBuffer({bytes,Usage::ComputeStorageWrite|Usage::ComputeStorageRead|Usage::Vertex,false}));
    if(!shape.Output)return Fail(DeviceError("Allocate morph geometry stream"));
    if(!command.UploadBuffers(uploads,count))return Fail(DeviceError("Upload morph inputs"));
    if(newSource)_Statistics.MorphSourceUploadBytes+=bytes+source.Deltas.size()*sizeof(MorphSource::Vertex);
    _Statistics.MorphWeightUploadBytes+=shape.Factors.size()*sizeof(float);
    GRHI::ComputeStorageBufferBinding output{shape.Output.get(),true};
    auto* pass=command.BeginComputePass({&output,1});
    if(!pass)return Fail(DeviceError("Begin morph compute"));
    struct End {GRHI::ICommandBuffer& Command; GRHI::IComputePass* Pass; ~End(){Command.EndComputePass(Pass);}} end{command,pass};
    const auto* owner=_PlanarShadowSource?_PlanarShadowSource:this;
    if(owner->_GpuTiming)owner->_GpuTiming->Tag(GpuStage::Morph);
    pass->SetPipeline(_MorphPipeline.get());
    pass->SetStorageBuffer(0,source.Vertices.get());
    pass->SetStorageBuffer(1,source.Targets.get());
    pass->SetStorageBuffer(2,shape.Weights.get());
    const auto vertices=static_cast<std::uint32_t>(source.Base.size());
    const auto groups=(vertices+63)/64;
    const auto width=std::min(65535u,groups);
    const std::uint32_t range[]={vertices,width*64,0,0};
    pass->SetUniform(0,range,sizeof(range));
    pass->Dispatch(width,(groups+width-1)/width,1);
    ++_Statistics.MorphDispatches;
    _Statistics.MorphVertices+=vertices;
    return true;
}
}
