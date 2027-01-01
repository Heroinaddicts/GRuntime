#include "GRuntimeExport.h"
#include "Internal/RuntimeScriptBindings.h"
#include "RuntimeResourceApi.h"
#include "RuntimeRenderChanges.h"
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using namespace GRuntime;
using Source=MorphDriverSource;
using Op=MorphDriverOp;
enum Asset { Mesh=1,Compatible,MissingOutput,MissingInput,BadMode,BadClamp,Rig,Clip };
constexpr MorphChannelID Input=0x100000001ULL, Output=12, Angle=13, Distance=14;
constexpr std::uint64_t Gain=0x200000001ULL,Divisor=2;
ResourceReference Ref(Asset asset) {return {"123456789abcdef0123456789abcdef0",std::uint64_t(asset)};}
void Check(bool ok,const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
struct Assets final : IRuntimeResourceProvider {
    std::function<void()> DuringLoad;
    std::uint64_t Revision=1;
    bool HideInput=false;
    float Limit=8;
    std::uint64_t GetRevision() const override {return Revision;}
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&) override {return false;}
    bool LoadMaterial(const ResourceReference&,MaterialRenderData&,std::string&) override {return false;}
    bool LoadMesh(const ResourceReference& ref,MeshRenderData& mesh,std::string&) override {
        if (auto callback=std::exchange(DuringLoad,{})) callback();
        mesh={};mesh.VertexCount=3;
        if (!HideInput && ref.LocalID!=MissingInput)
            mesh.MorphChannels.push_back({Input,"input",0,1,.2f,{{1,{{0,{1,0,0}}}}}});
        for (auto id : {Output,Angle,Distance}) {
            if (id==Output && ref.LocalID==MissingOutput) continue;
            auto mode=MorphEvaluationMode::LinearExtrapolation;
            if (ref.LocalID==BadMode) mode=static_cast<MorphEvaluationMode>(88);
            if (ref.LocalID==BadClamp) mode=MorphEvaluationMode::Clamped;
            mesh.MorphChannels.push_back({id,std::to_string(id),-8,Limit,0,{{1,{{1,{0,1,0}}}}},mode});
        }
        return true;
    }
    bool LoadSkeleton(const ResourceReference&,SkeletonData& skeleton,std::string&) override {
        skeleton.Nodes={{"a","a",-1,{}},{"b","b",-1,{}}};return true;
    }
    bool LoadAnimationClip(const ResourceReference&,AnimationClipData& clip,std::string&) override {
        clip={};clip.Duration=1;clip.Tracks={"a"};
        TransformPose pose;pose.Rotation={0,0,-.70710678f,-.70710678f};
        clip.Frames.push_back({0,{pose}});
        pose.Position.X=2;clip.Frames.push_back({1,{pose}});
        clip.MorphTracks={{"part",Input,0,false,{{0,.1f},{1,.9f}}},{"part",Output,0,false,{{0,.4f}}}};
        return true;
    }
};
struct Part {
    IGameObject* Object;
    IMeshComponent* Geometry;
    IMeshRendererComponent* Renderer;
    explicit Part(IScene& scene):Object(scene.CreateGameObject("part")),
        Geometry(Object->AddComponent<IMeshComponent>()),Renderer(Object->AddComponent<IMeshRendererComponent>()) {
        Geometry->SetMesh(Ref(Mesh));
    }
    void Expect(MorphChannelID id,float expected,MorphSource source=MorphSource::Evaluated) const {
        MorphHandle handle;float value;
        if (!Renderer->ResolveMorph(id,handle) || !Renderer->ReadMorphWeight(handle,source,value))
            throw std::runtime_error(Renderer->GetAppearanceError());
        Check(std::abs(value-expected)<1e-5f,"Channel "+std::to_string(id)+" expected "+
              std::to_string(expected)+", got "+std::to_string(value));
    }
};
MorphDriverSet Scalars() {
    MorphDriverSet set;
    set.Parameters={{Gain,.5f},{Divisor,2}};
    set.Drivers={{Output,{Source::Channel,Input},{{Op::Multiply,{Source::Parameter,Gain}}}},
                 {Angle,{Source::Constant,0,1},{{Op::Divide,{Source::Parameter,Divisor}}}}};
    return set;
}
void Expressions(IScene& scene,Assets& assets) {
    Part a(scene),b(scene);
    auto& r=*a.Renderer;
    std::string error;
    const auto channels=r.GetMorphLayout();
    Check(channels.size()==4 && channels[0].Mode==MorphEvaluationMode::Clamped &&
          channels[1].Mode==MorphEvaluationMode::LinearExtrapolation,"Lost layout evaluation mode");
    Check(r.SetMorphWeight(Input,2) && r.SetMorphWeight(Input,-4,MorphLayer::LiveDelta) &&
          r.SetMorphWeight(Output,7.5f) && r.SetMorphWeight(Output,-2,MorphLayer::LiveDelta),"Cannot set inputs");
    auto set=Scalars();
    Check(r.SetMorphDrivers(&set,error),error);
    Check(b.Renderer->SetMorphDrivers(&set,error),error);
    set.Drivers.clear();
    Check(r.GetMorphDrivers() && *r.GetMorphDrivers()==Scalars(),"Configuration not copied");
    a.Expect(Input,0);a.Expect(Output,6.5f);a.Expect(Output,7.5f,MorphSource::Base);
    a.Expect(Output,-2,MorphSource::LiveDelta);a.Expect(Angle,.5f);
    const auto revision=r.GetAppearanceSnapshot()->Revision;
    Check(r.EvaluateMorphDrivers(error)&&r.GetAppearanceSnapshot()->Revision==revision,"Repeated evaluation drifted");
    Check(!r.SetMorphDriverParameter(Gain,NAN)&&!r.SetMorphDriverParameter(8,1),"Bad parameter accepted");
    Check(r.SetMorphDriverParameter(Gain,1)&&r.SetMorphDriverParameter(Divisor,0),"Cannot set parameters");
    Check(!r.EvaluateMorphDrivers(error)&&!error.empty()&&!r.GetAppearanceError().empty(),"Zero divisor not diagnosed");
    a.Expect(Output,6.5f);a.Expect(Angle,.5f);
    Check(r.SetMorphDriverParameter(Divisor,4)&&r.EvaluateMorphDrivers(error),error);
    a.Expect(Output,7.5f);a.Expect(Angle,.25f);b.Expect(Output,.1f);
    Check(*r.GetMorphDrivers()==Scalars(),"Transient parameters changed authored defaults");
    auto bad=Scalars();bad.Drivers.front().Input.ID=Output;
    Check(!r.SetMorphDrivers(&bad,error)&&!error.empty(),"Self-reference accepted");
    bad=Scalars();bad.Parameters.back().DefaultValue=0;
    Check(!r.SetMorphDrivers(&bad,error)&&!error.empty(),"Invalid initial divisor accepted");
    a.Expect(Output,7.5f);
    bool rejected=false;
    std::thread other([&] {
        std::string message;
        rejected=!r.SetMorphDrivers(nullptr,message)&&!r.SetMorphDriverParameter(Gain,-1)&&!r.EvaluateMorphDrivers(message);
    });
    other.join();
    Check(rejected,"Worker write accepted");
    bool guarded=false;
    assets.DuringLoad=[&] {
        std::string nested;
        guarded=!r.EvaluateMorphDrivers(nested)&&!nested.empty()&&!r.SetMorphDrivers(nullptr,nested)&&
                !r.SetMorphDriverParameter(Gain,0);
    };
    ++assets.Revision;
    Check(r.EvaluateMorphDrivers(error)&&guarded,"Recursive evaluation or replacement accepted");
    assets.DuringLoad=[] {throw std::runtime_error("mesh read interrupted");};
    ++assets.Revision;
    Check(!r.EvaluateMorphDrivers(error)&&error.find("interrupted")!=error.npos,"Load exception not reported");
    Check(r.EvaluateMorphDrivers(error),error);
    a.Expect(Output,7.5f);
    const auto before=r.GetAppearanceSnapshot()->Revision;
    assets.Limit=4;++assets.Revision;
    Check(r.SetMorphDriverParameter(Divisor,0)&&!r.EvaluateMorphDrivers(error)&&!error.empty()&&
          r.GetAppearanceSnapshot()->Revision==before,"Failed reimport changed a live snapshot");
    Check(r.SetMorphDriverParameter(Divisor,4)&&r.EvaluateMorphDrivers(error),error);
    a.Expect(Output,4);
    const auto after=r.GetAppearanceSnapshot()->Revision;
    Check(after==before+1,"Reimport should publish one complete snapshot");
    assets.Limit=8;
    assets.HideInput=true;++assets.Revision;
    Check(!r.EvaluateMorphDrivers(error)&&!error.empty()&&r.GetAppearanceSnapshot()->Revision==after,
          "Stale layout silently replaced a valid snapshot");
    assets.HideInput=false;++assets.Revision;
    Check(r.EvaluateMorphDrivers(error),error);
    a.Expect(Output,7.5f);
    guarded=false;
    assets.DuringLoad=[&] {
        std::string nested;
        guarded=!r.SetMorphDrivers(nullptr,nested)&&!nested.empty()&&!r.EvaluateMorphDrivers(nested)&&
                !r.SetMorphDriverParameter(Gain,0);
    };
    ++assets.Revision;
    Check(r.SetMorphDrivers(r.GetMorphDrivers(),error)&&guarded,"Recursive transaction accepted");
    a.Expect(Output,6.5f);
    Check(r.SetMorphDrivers(nullptr,error)&&!r.GetMorphDrivers()&&!r.SetMorphDriverParameter(Gain,1),"Detach failed");
    a.Expect(Output,5.5f);a.Expect(Angle,0);
}
void Rebind(IScene& scene) {
    Part a(scene);
    auto& r=*a.Renderer;
    auto set=Scalars();std::string error;
    Check(r.SetMorphDrivers(&set,error)&&r.SetMorphDriverParameter(Gain,-2)&&r.EvaluateMorphDrivers(error),error);
    a.Expect(Output,-.4f);
    RenderChangeSet changes;
    auto& part=changes.Parts.emplace_back();
    part.ObjectID=a.Object->GetInstanceID();part.PreserveOverrides=true;
    for (auto asset : {BadMode,BadClamp,MissingInput,MissingOutput}) {
        part.Mesh=Ref(asset);
        Check(!scene.ApplyRenderChanges(changes,error)&&!error.empty(),"Bad mesh retained active drivers");
        Check(a.Geometry->GetMesh()==Ref(Mesh),"Failed rebind changed mesh");
        a.Expect(Output,-.4f);
    }
    part.Mesh=Ref(Compatible);
    Check(scene.ApplyRenderChanges(changes,error),error);
    a.Expect(Output,-.4f);
    part.Mesh=Ref(MissingOutput);part.Drivers=MorphDriverSet{};
    part.Drivers->Drivers={{Distance,{Source::Channel,Input}}};
    Check(scene.ApplyRenderChanges(changes,error),error);
    a.Expect(Distance,.2f);
    a.Geometry->SetMesh(Ref(Mesh));
    Check(!r.GetMorphDrivers(),"Direct mesh replacement retained obsolete drivers");
    a.Expect(Distance,0);
}
class LateWrite final : public ScriptBehaviour {
public:
    explicit LateWrite(IGRuntime*) {}
    void LateUpdate(IGRuntime*,float) override {
        GetGameObject()->GetComponent<IMeshRendererComponent>()->SetMorphDriverParameter(Gain,.25f);
    }
};
void Pose(IGRuntime& runtime,IScene& scene) {
    Internal::RegisterScriptClass<LateWrite>("driver-probe","LateWrite",__FILE__,{"probe-source",1});
    const auto registration=Internal::ScriptModuleTypes().back();
    std::string error;
    Check(runtime.ReplaceGameLogicTypes({}, {registration}, {},error),error);
    Part a(scene);
    auto& r=*a.Renderer;
    auto* root=scene.CreateGameObject("rig");
    auto* animator=root->AddComponent<IAnimatorComponent>();
    auto* first=scene.CreateGameObject("first");
    auto* second=scene.CreateGameObject("second");
    animator->SetSkeleton(Ref(Rig));
    Check(animator->SetNodeBindings({{"a",first->GetInstanceID()},{"b",second->GetInstanceID()}}),"Node binding failed");
    Check(animator->SetMorphBindings(std::array{MorphBinding{"part",Input,a.Object->GetInstanceID(),Input},
                                               MorphBinding{"part",Output,a.Object->GetInstanceID(),Output}}),
          animator->GetLastError());
    MorphDriverSet set;
    set.AnimatorObjectID=root->GetInstanceID();
    set.Parameters={{Gain,0}};
    set.Drivers={{Angle,{Source::JointAngle,0,0,"a"}},{Distance,{Source::JointDistance,0,0,"a","b"}},
                 {Output,{Source::Channel,Input},{{Op::Add,{Source::Parameter,Gain}}}}};
    Check(r.SetMorphDrivers(&set,error),error);
    Check(r.SetMorphWeight(Input,.7f,MorphLayer::LiveDelta)&&r.SetMorphWeight(Output,-.1f,MorphLayer::LiveDelta),
          "Cannot set live offsets");
    r.SetVisible(false); // hidden meshes can still be deformation sources
    Check(runtime.AddScriptComponent(a.Object,registration.Info.TypeID,registration.Source,0,error)!=nullptr,error);
    Check(runtime.BeginExecution(error),error);
    Check(animator->PlayClip(Ref(Clip),0,1,false),animator->GetLastError());
    runtime.Update(.5f);
    a.Expect(Angle,1.57079633f);a.Expect(Distance,1);a.Expect(Input,1);a.Expect(Output,1.05f);
    animator->StopClip();
    Check(runtime.EndExecution(error),error);
    auto* alternate=scene.CreateGameObject("other");
    alternate->GetTransform()->SetLocalPosition({3,4,0});
    Check(animator->SetNodeBindings({{"a",alternate->GetInstanceID()},{"b",second->GetInstanceID()}}),"Rebind failed");
    Check(r.EvaluateMorphDrivers(error),error);
    a.Expect(Angle,0);a.Expect(Distance,5);
    auto bad=set;bad.Drivers[0].Input.Bone="missing";
    Check(!r.SetMorphDrivers(&bad,error)&&!error.empty(),"Missing joint accepted");
    auto* other=runtime.CreateScene("foreign");
    auto* foreign=other->CreateGameObject("rig");
    foreign->AddComponent<IAnimatorComponent>();
    bad=set;bad.AnimatorObjectID=foreign->GetInstanceID();
    Check(!r.SetMorphDrivers(&bad,error)&&!error.empty(),"Foreign Animator accepted");
    a.Expect(Distance,5);
    Check(scene.DestroyGameObject(alternate),"Could not destroy joint");
    Check(!r.EvaluateMorphDrivers(error)&&!error.empty(),"Destroyed bone still resolved");
    Check(root->RemoveComponent<IAnimatorComponent>()&&!r.GetMorphDrivers(),"Lost Animator retained driver links");
    a.Expect(Distance,0);
}
}
int main(int argc,char** argv) {
    if (argc!=2) return 2;
    Assets assets;
    std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
    if (!runtime) return 3;
    try {
        runtime->SetResourceProvider(&assets);
        auto* scene=runtime->CreateScene("drivers");
        Check(scene!=nullptr,"Cannot create scene");
        Expressions(*scene,assets);Rebind(*scene);
        Check(runtime->DestroyScene(scene),"Scene release failed");
        auto* pose=runtime->CreateScene("pose");
        Check(pose!=nullptr,"Cannot create pose scene");
        Pose(*runtime,*pose);
        runtime->SetResourceProvider(nullptr);
        std::cout<<"Morph driver checks passed\n";return 0;
    } catch (const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
