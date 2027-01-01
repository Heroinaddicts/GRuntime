#include "GRuntimeExport.h"
#include "RuntimeResourceApi.h"
#include "RuntimeRenderChanges.h"
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
using namespace GRuntime;
void Check(bool value,const std::string& message) {
    if(!value)throw std::runtime_error(message);
}
void Near(float actual,float expected,const char* what) {
    Check(std::abs(actual-expected)<1.e-5f,std::string(what)+" got "+std::to_string(actual)+", expected "+std::to_string(expected));
}
ResourceReference Ref(std::uint64_t id){return {"0123456789abcdef0123456789abcdef",id};}
constexpr MorphChannelID Channel=0x100000001ull;
enum Asset : unsigned {
    Mesh=1, Rig, Model, Relative, Absolute, Other, Reference, Body, Mixed, Both,
    Mask, Graph, Additive, Synced, BadGraph, BadIK, BadReference, BadMask, BodyGraph, Replacement
};
struct Resources final : IRuntimeResourceProvider {
    std::uint64_t GetRevision() const override {return 1;}
    bool LoadMesh(const ResourceReference&,MeshRenderData& mesh,std::string&) override {
        mesh={};mesh.VertexCount=3;
        mesh.MorphChannels={{Channel,"A",0,1,.35f,{{1,{{0,{0,1,0}}}}}},
                            {2,"B",0,1,.35f,{{1,{{1,{1,0,0}}}}}}};
        return true;
    }
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&) override {return false;}
    bool LoadMaterial(const ResourceReference&,MaterialRenderData&,std::string&) override {return false;}
    bool LoadModel(const ResourceReference&,ModelData& model,std::string&) override {
        model={};ModelNode node;node.Path="face";node.Name="part";node.Mesh=Ref(Mesh);
        model.Nodes={node};model.Animations={Ref(Relative)};return true;
    }
    bool LoadSkeleton(const ResourceReference&,SkeletonData& skeleton,std::string&) override {
        skeleton.Nodes={{"body","body",-1,{}},{"free","free",-1,{}}};return true;
    }
    bool LoadAnimationClip(const ResourceReference& ref,AnimationClipData& clip,std::string&) override {
        clip={};clip.Duration=1;
        if(ref.LocalID==Body||ref.LocalID==Mixed) {
            clip.Tracks={"body"};
            TransformPose p;p.Position.X=2;clip.Frames.push_back({0,{p}});
            p.Position.X=4;clip.Frames.push_back({1,{p}});
        }
        if(ref.LocalID==Relative)clip.MorphTracks={{"face",Channel,.1f,true,{{0,.1f},{1,.9f}}}};
        if(ref.LocalID==Absolute||ref.LocalID==Mixed||ref.LocalID==Both)
            clip.MorphTracks.push_back({"face",Channel,0,false,{{0,.8f}}});
        if(ref.LocalID==Other||ref.LocalID==Both)clip.MorphTracks.push_back({"face",2,0,false,{{0,.6f}}});
        if(ref.LocalID==Reference)clip.MorphTracks.push_back({"face",Channel,0,false,{{0,.1f},{1,.3f}}});
        clip.Events={{.25f,"tick",""}};return true;
    }
    bool LoadAvatarMask(const ResourceReference& ref,AvatarMaskData& mask,std::string&) override {
        mask={};mask.Mode=AvatarMaskMode::Morph;
        mask.DefaultMorphWeight=0;mask.Morphs={{"face",Channel,.5f}};
        if(ref.LocalID==BadMask)mask.Morphs.push_back(mask.Morphs.front());
        return true;
    }
    bool LoadAnimatorController(const ResourceReference& ref,AnimatorControllerData& graph,std::string&) override {
        graph={};AnimatorLayer base;base.Name="base";
        base.States={{"absolute",Ref(Absolute)},{"other",Ref(Other)},{"relative",Ref(Relative)}};
        AnimatorState tree;tree.Name="tree";tree.BlendParameter="t";
        tree.Motions={{Ref(Absolute),0,1},{Ref(ref.LocalID==BadGraph?Body:Other),1,1}};
        base.States.push_back(tree);
        graph.Parameters={{"t",AnimatorParameterType::Float,.25}};
        base.IKPass=ref.LocalID==BadIK;
        if(ref.LocalID==BodyGraph)base.States={{"body",Ref(Body)},{"mixed",Ref(Mixed)},{"face",Ref(Relative)}};
        graph.Layers={base};
        if(ref.LocalID==Synced) {
            AnimatorLayer sync;sync.Name="sync";sync.SyncedLayerIndex=0;sync.DefaultWeight=.5f;
            sync.MotionOverrides={{"absolute",Ref(Other)},{"other",Ref(Absolute)}};
            graph.Layers.push_back(sync);
        }
        if(ref.LocalID==Additive||ref.LocalID==BadReference||ref.LocalID==BadMask) {
            graph.Layers[0].DefaultState=1;
            AnimatorLayer add;add.Name="add";add.BlendingMode=AnimatorLayerBlendingMode::Additive;
            add.DefaultWeight=.5f;add.Mask=Ref(ref.LocalID==BadMask?BadMask:Mask);
            add.ReferenceClip=Ref(ref.LocalID==BadReference?Body:Reference);add.ReferenceTime=.5f;
            add.States={{"add",Ref(Both)}};graph.Layers.push_back(add);
        }
        return true;
    }
};
struct Events final : IRuntimeListener {
    int Clips=0,IK=0,Root=0,Notifications=0;
    void OnSceneNodeEvent(const SceneNodeEvent&) override {}
    void OnAnimationEvent(const AnimationNotification& e) override {++Notifications;if(e.Type==AnimationNotificationType::ClipEvent)++Clips;}
    void OnAnimatorIK(const AnimatorIKNotification&) override {++IK;}
    bool OnRootMotion(const RootMotionNotification&) override {++Root;return false;}
};
struct Part {
    IGameObject* Object;
    IMeshRendererComponent* Renderer;
    explicit Part(IScene& scene):Object(scene.CreateGameObject("part")) {
        Object->AddComponent<IMeshComponent>()->SetMesh(Ref(Mesh));
        Renderer=Object->AddComponent<IMeshRendererComponent>();
    }
    float Read(MorphChannelID id=Channel,MorphSource source=MorphSource::Evaluated) const {
        MorphHandle handle;float value=-1;
        Check(Renderer->ResolveMorph(id,handle)&&Renderer->ReadMorphWeight(handle,source,value),Renderer->GetAppearanceError());
        return value;
    }
    MorphBinding Route(MorphChannelID from=Channel,MorphChannelID to=Channel) const {
        return {"face",from,Object->GetInstanceID(),to};
    }
};

void Direct(IGRuntime& runtime,IScene& scene,Events& events) {
    auto* owner=scene.CreateGameObject("direct");
    auto* animator=owner->AddComponent<IAnimatorComponent>();
    Part a(scene),b(scene);
    auto mapped=b.Route(Channel,2);mapped.Scale=.5f;mapped.Bias=.1f;
    MorphBinding optional{"face",2,0,2,1,0,true};
    std::array routes{a.Route(),mapped,optional};
    Check(animator->SetMorphBindings(routes),animator->GetLastError());
    Check(a.Renderer->SetMorphWeight(Channel,-.05f,MorphLayer::LiveDelta),"Cannot set live delta");
    Check(animator->PlayClip(Ref(Relative),.25f,1,false),animator->GetLastError());
    runtime.Update(.25f);
    Near(a.Read(),.70f,"relative + live");Near(b.Read(2),.55f,"fan-out relative scale");
    Check(animator->SetClipPlaybackPlaying(false)&&animator->SeekClip(.5f),animator->GetLastError());
    const auto snapshot=animator->GetClipPlaybackState();
    runtime.Update(.5f);Near(a.Read(),.70f,"paused drift");
    Near(a.Read(Channel,MorphSource::Base),.35f,"authoring changed");
    Check(events.Clips==0&&events.IK==0&&events.Root==0,"Direct clip emitted gameplay signals");
    auto bad=routes;bad[1].OutputChannel=99;
    Check(!animator->SetMorphBindings(bad)&&!animator->GetLastError().empty(),"Missing required route accepted");
    Near(a.Read(),.70f,"partial replacement");
    auto duplicate=routes;duplicate[2]=a.Route(2,Channel);
    Check(animator->SetMorphBindings(duplicate)&&!animator->PlayClip(Ref(Both)),"Duplicate direct output accepted");
    Near(a.Read(),.70f,"failed direct switch");
    Check(animator->SetMorphBindings(routes)&&!animator->RestoreClipPlaybackState(snapshot),"Old route revision accepted");
    Check(animator->PlayClip(Ref(Absolute)),animator->GetLastError());
    Near(a.Read(),.75f,"absolute override");Near(b.Read(2),.5f,"mapped bias");
    Check(animator->SetMorphBindings(std::span(routes).first(1)),animator->GetLastError());
    Near(b.Read(2),.35f,"retired route still driven");
    animator->StopClip();Near(a.Read(),.30f,"StopClip retained contribution");
    Check(a.Renderer->ClearMorphWeights(MorphLayer::LiveDelta),"Cannot clear LiveDelta");
    Near(a.Read(),.35f,"restoring base");
    Check(animator->PlayClip(Ref(Absolute))&&scene.DestroyGameObject(a.Object),"Delete target");
    Check(!animator->GetClipPlaybackState().Active&&animator->GetMorphBindings()[0].ObjectID==0,
          "Destroy left an active required route");
}

void Controller(IGRuntime& runtime,IScene& scene,Events& events) {
    Part a(scene);
    auto* animator=scene.CreateGameObject("graph")->AddComponent<IAnimatorComponent>();
    const std::array routes{a.Route(),a.Route(2,2)};
    Check(animator->SetMorphBindings(routes),animator->GetLastError());
    for(const auto invalid:{BadGraph,BadIK,BadReference,BadMask}) {
        animator->SetController(Ref(invalid));
        Check(!animator->Play()&&!animator->GetLastError().empty(),"Invalid rigless controller accepted");
    }
    animator->SetController(Ref(Graph));
    const std::array conflict{a.Route(),a.Route(2,Channel)};
    Check(animator->GetLayerCount()==1&&!animator->SetMorphBindings(conflict),"Ambiguous layer mapping accepted");
    Check(animator->Play("tree"),animator->GetLastError());
    Near(a.Read(),.6875f,"sparse blend coverage");Near(a.Read(2),.4125f,"sparse incoming");
    Check(animator->Play("absolute")&&animator->CrossFade("other",1),animator->GetLastError());
    runtime.Update(.5f);Near(a.Read(),.575f,"outgoing fade");
    Check(animator->CrossFade("relative",1),animator->GetLastError());
    runtime.Update(.25f);animator->Pause();
    const auto snapshot=animator->GetPlaybackState();
    Check(snapshot.FrozenLayers.size()==1&&!snapshot.Stopped&&!snapshot.Playing,"Paused morph transition disappeared");
    Near(a.Read(),.56875f,"interrupted fade");
    Check(animator->Play("other")&&a.Renderer->SetMorphWeight(Channel,.55f),"Cannot change base");
    Check(animator->RestorePlaybackState(snapshot),animator->GetLastError());
    Near(a.Read(),.69375f,"snapshot did not use current base");
    auto bad=snapshot;bad.FrozenLayers[0].Morphs[0].AbsoluteCoverage=2;
    Check(!animator->RestorePlaybackState(bad),"Malformed frozen contribution accepted");
    Near(a.Read(),.69375f,"invalid restore wrote through");
    Check(a.Renderer->ClearMorphWeights(MorphLayer::Base),"Cannot reset base");
    animator->SetController(Ref(Additive));
    Check(animator->Play(),animator->GetLastError());
    Near(a.Read(),.5f,"reference sample and mask");Near(a.Read(2),.6f,"mask default");
    Check(animator->SetLayerWeight(1,1),animator->GetLastError());Near(a.Read(),.65f,"live layer weight");
    animator->SetController(Ref(Synced));
    Check(animator->Play("other")&&animator->CrossFade("absolute",0),animator->GetLastError());
    Near(a.Read(2),.475f,"zero-second synchronized layer lag");
    Check(animator->Play("absolute")&&animator->CrossFade("other",1),animator->GetLastError());
    runtime.Update(.5f);
    Check(animator->CrossFade("relative",1),animator->GetLastError());runtime.Update(.25f);
    const auto paired=animator->GetPlaybackState(1);const auto before=a.Read();
    const int notifications=events.Notifications;
    Check(animator->Seek(.5f,1),animator->GetLastError());runtime.Update(0);
    Check(events.Notifications==notifications&&events.Root==0&&events.IK==0,"Seeking re-emitted signals");
    Check(paired.FrozenLayers.size()==2&&animator->Play("other")&&animator->RestorePlaybackState(paired),
          "Synchronized group snapshot failed");
    Near(a.Read(),before,"sync layer lost frozen contribution");
    const auto stale=animator->GetPlaybackState();
    a.Object->GetComponent<IMeshComponent>()->SetMesh(Ref(Replacement));
    Check(!animator->RestorePlaybackState(stale),"Frozen snapshot crossed a replacement mesh layout");
    animator->Stop();Near(a.Read(),.35f,"stop leaked animation");
}

void ChannelOwnership(IScene& scene,bool extraComponent) {
    Part part(scene);
    auto* animator=scene.CreateGameObject("graph")->AddComponent<IAnimatorComponent>();
    animator->SetController(Ref(Graph));
    Check(animator->SetMorphBindings(std::array{part.Route(),part.Route(2,2)}),"Cannot route controller");
    auto* other=scene.CreateGameObject("rival");
    // Neither equal nor different owner-local component ordinals may alias
    // two Animator instances writing to a third object.
    if(extraComponent)Check(other->AddComponent<IMeshComponent>()!=nullptr,"Cannot vary component order");
    auto* rival=other->AddComponent<IAnimatorComponent>();
    Check(rival->SetMorphBindings(std::array{part.Route(2,2)})&&rival->PlayClip(Ref(Other)),"Rival setup failed");
    const auto owners=" objects "+std::to_string(animator->GetGameObject()->GetInstanceID())+" and "+
        std::to_string(other->GetInstanceID())+", component serials "+std::to_string(animator->GetComponentInstanceID())+
        " and "+std::to_string(rival->GetComponentInstanceID());
    const bool started=animator->Play("absolute",.2f);
    Check(started,"Different channel rejected for"+owners+". "+animator->GetLastError());
    Near(part.Read(),.8f,"first channel not published");
    Near(part.Read(2),.6f,("publishing a different channel displaced rival for"+owners).c_str());
    Check(!animator->Play("other"),"Second Animator claimed an occupied channel for"+owners);
    Check(!animator->GetLastError().empty(),"Rejected channel claim did not report a reason");
    const auto retained=animator->GetPlaybackState();
    Check(retained.Playing&&retained.CurrentState=="absolute","Rejected play changed controller");
    Near(retained.Time,.2f,"rejected play advanced clock");
    Near(part.Read(2),.6f,"rejected play displaced rival");
    rival->StopClip();
    Near(part.Read(),.8f,"stopping rival cleared another Animator's channel");
    Near(part.Read(2),.35f,"stopping rival retained its channel");
    Check(animator->Play("other"),"Freed channel could not be claimed");
    Near(part.Read(2),.6f,"new owner's publication missing");
    animator->Stop();Near(part.Read(2),.35f,"controller release retained its channel");
}

void MixedPlayback(IGRuntime& runtime,IScene& scene) {
    Part a(scene);
    auto* animator=scene.CreateGameObject("mixed")->AddComponent<IAnimatorComponent>();
    auto* bone=scene.CreateGameObject("bone");bone->GetTransform()->SetLocalPosition({7,0,0});
    auto* freeBone=scene.CreateGameObject("free");
    auto position=[&]{return float(bone->GetTransform()->GetWorldMatrix()(0,3));};
    animator->SetSkeleton(Ref(Rig));
    Check(animator->SetNodeBindings({{"body",bone->GetInstanceID()},{"free",freeBone->GetInstanceID()}})&&
          animator->SetMorphBindings(std::array{a.Route()}),
          "Mixed fixture binding failed");
    animator->SetController(Ref(BodyGraph));
    Check(animator->Play("mixed",.5f),animator->GetLastError());
    Near(position(),3,"mixed bone");Near(a.Read(),.8f,"mixed morph");
    Part replacement(scene);
    JointAdjustment edit;edit.PositionOffset.X=.25f;
    Check(animator->ResolveBoneHandle("body",edit.Bone),animator->GetLastError());
    RenderChangeSet batch;auto& change=batch.Animators.emplace_back();
    change.ObjectID=animator->GetGameObject()->GetInstanceID();
    change.Joints=std::vector{edit};change.Bindings=std::vector{replacement.Route(Channel,99)};
    std::string error;
    Check(!scene.ApplyRenderChanges(batch,error)&&!error.empty(),"Batch accepted missing channel");
    Near(position(),3,"invalid batch wrote joint");Near(a.Read(),.8f,"invalid batch released morph");
    change.Bindings=std::vector{replacement.Route()};
    Check(scene.ApplyRenderChanges(batch,error),error);
    Near(position(),3.25f,"joint edit");Near(a.Read(),.35f,"old part retained expression");
    Near(replacement.Read(),.8f,"new part lost expression");Near(animator->GetPlaybackState().Time,.5f,"batch restarted controller");
    Check(animator->ClearJointAdjustments()&&animator->SetMorphBindings(std::array{a.Route()}),animator->GetLastError());
    Check(animator->PlayClip(Ref(Relative),.25f),animator->GetLastError());runtime.Update(.25f);
    Near(position(),3,"pure preview changed body");Near(a.Read(),.75f,"preview");
    animator->StopClip();
    Check(animator->GetPlaybackState().Playing,"Morph preview did not resume controller");
    Near(a.Read(),.8f,"StopClip did not restore controller");
    runtime.Update(.125f);Near(position(),3.25f,"controller phase");
    animator->Pause();
    Check(animator->PlayClip(Ref(Relative)),animator->GetLastError());animator->StopClip();runtime.Update(.25f);
    Near(position(),3.25f,"preview resumed paused controller");
    Check(animator->PlayClip(Ref(Mixed),.75f),animator->GetLastError());
    Near(position(),3.5f,"mixed direct bone");Near(a.Read(),.8f,"mixed direct morph");
    animator->StopClip();Near(position(),7,"mixed stop");Near(a.Read(),.35f,"mixed morph stop");
    Check(animator->Play("mixed")&&animator->ApplyJointAdjustments(std::array{edit})&&animator->Play("face"),
          animator->GetLastError());
    runtime.Update(.25f);
    Near(position(),.25f,"pure morph lost adjusted reference");
    Check(!freeBone->GetTransform()->IsAnimationDriven(),"Pure morph with an adjustment acquired unedited nodes");
    Check(animator->ClearJointAdjustments(),animator->GetLastError());
    animator->SetController(Ref(Graph));
    Check(animator->Play("absolute"),animator->GetLastError());
    Check(!bone->GetTransform()->IsAnimationDriven(),"Face-only layer took ownership of the body");
    animator->Stop();
}

void Automatic(IGRuntime& runtime,IScene& scene) {
    std::string error;
    auto* root=runtime.InstantiateModel(&scene,Ref(Model),nullptr,error);
    Check(root!=nullptr,error);
    auto* animator=root->GetComponent<IAnimatorComponent>();
    Check(animator&&animator->GetMorphBindings().size()==2&&animator->GetNodeBindings().empty(),
          "Model morph binding required a fake skeleton");
    Check(animator->Play("",.5f),animator->GetLastError());
    auto* renderer=root->GetChild(0)->GetChild(0)->GetComponent<IMeshRendererComponent>();
    MorphHandle handle;float value=0;
    Check(renderer&&renderer->ResolveMorph(Channel,handle)&&renderer->ReadMorphWeight(handle,MorphSource::Evaluated,value),
          "Model route did not resolve");
    Near(value,.75f,"model automatic route");
}
}
int main(int argc,char** argv) {
    if(argc!=2)return 2;
    Resources resources;Events events;
    std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
    if(!runtime)return 3;
    try {
        runtime->SetResourceProvider(&resources);runtime->RegisterListener(&events);
        auto* scene=runtime->CreateScene("Morph animation");
        Check(scene!=nullptr,"Cannot create scene");
        Direct(*runtime,*scene,events);Controller(*runtime,*scene,events);MixedPlayback(*runtime,*scene);Automatic(*runtime,*scene);
        ChannelOwnership(*scene,true);ChannelOwnership(*scene,false);
        runtime->UnregisterListener(&events);runtime->SetResourceProvider(nullptr);
        std::cout<<"Morph animation checks passed\n";return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
