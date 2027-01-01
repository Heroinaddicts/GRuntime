#include "RuntimeSurfaceGPUFixture.h"
#include "RuntimeMorphDriver.h"
#include "RuntimeSurfaceBinding.h"

namespace {
using namespace SurfaceFixture;

// Both one-sided reverse motion (-1.5 * delta) and two-knot continuation
// (-delta[0] + 2 * delta[1]) reach the same analytic result at |w| = 1.5.
MeshRenderData Extrapolated(bool skin,bool reverse,bool precision) {
    auto mesh=Quad(skin,[](Vector3 p){return Vertex{p};});
    MorphChannel channel{1,"Continued",-2,2,0,{},MorphEvaluationMode::LinearExtrapolation};
    const auto add=[&](float w,float scale) {
        MorphTarget target{w};
        for(unsigned i=0;i<4;++i) {
            if(precision)target.Deltas.push_back({i,{scale,0,0},{scale,0,0},{0,scale,0}});
            else if(!(i&1))target.Deltas.push_back({i,{-scale,0,0},{},{}});
        }
        channel.Targets.push_back(std::move(target));
    };
    if(reverse)add(1,-.5f);
    else if(precision) {add(.5f,.125f);add(1,.4375f);}
    else {add(.5f,-.5f);add(1,.125f);}
    mesh.MorphChannels.push_back(std::move(channel));
    return mesh;
}

void PrecisionPixels(const Pixels& image,bool correct) {
    unsigned area=0;
    for(std::size_t i=0;i<image.size();i+=4) {
        if(!image[i]&&!image[i+1]&&!image[i+2])continue;
        Require(image[i+(correct?1:0)]&&!image[i+(correct?0:1)],"Local P/N/T precision or negative control");
        ++area;
    }
    Require(area>100,"Empty precision probe");
}

void PrecisionCheck(const Probe& probe,bool skin,bool reverse) {
    const auto view=probe.Scene();
    const auto part=probe.Add(view,Extrapolated(skin,reverse,true),Precision);
    // The existing precision shader reads local attributes before skinning.
    // At .75 displacement N=(.6,0,.8), T=unit(.64,.75,-.48), handedness -1.
    // Perturb by 0.25 mm, below one screen pixel but above the 0.1 mm limit.
    for(bool correct:{false,true}) {
        const float error=correct?0.f:.00025f;
        part.Weight(1,reverse?-1.5f-2*error:1.5f+error/.625f);
        PrecisionPixels(probe.Read(view),correct);
    }
}

void Extrapolation(const Probe& probe) {
    for(bool skin:{false,true})for(bool reverse:{false,true}) {
        std::cout<<"Extrapolation skin="<<skin<<" reverse="<<reverse<<std::endl;
        PrecisionCheck(probe,skin,reverse);
        auto view=probe.Scene(2);
        // Only built-in vertex programs have known displacement bounds.
        // Author shaders probe attributes separately, without CPU culling.
        const auto part=probe.Add(view,Extrapolated(skin,reverse,false),Preview,{1.5f,0,0});
        const auto& stats=probe.Stats();
        const auto rest=probe.Read(view);
        Require(!stats.VisibleObjects&&!stats.MorphDispatches,"Rest mesh should be outside the frustum");
        part.Weight(1,reverse?-1.5f:1.5f);
        const auto moved=probe.Read(view);
        Require(stats.VisibleObjects==1&&stats.MorphDispatches==1&&stats.DepthPrepassDrawCalls==1&&
            !stats.SurfaceDispatches&&!stats.SurfaceBindingUploadBytes&&moved!=rest,
            "Signed interval culled visible geometry or scheduled unrelated work");
        probe.Hit(view,part,{.7f,0,0});
        const auto baked=probe.Scene(2);
        // Only the left pair of vertices moved. Swapping min/max incorrectly
        // under a negative coefficient puts that edge outside the frustum.
        probe.Add(baked,Quad(false,[&](Vector3 p){
            if(p.X<0)p.X-=.75f;
            if(skin)p={1.25f*p.X+.125f,.75f*p.Y,0};
            return Vertex{p};
        }),Preview,{1.5f,0,0});
        Same(moved,probe.Read(baked),"Signed frustum crossing");
        part.Weight(1,0);
        Require(probe.Read(view)==rest&&!stats.VisibleObjects&&!stats.MorphDispatches,"Restored mesh still visible");
        SceneRaycastHit stale;
        Require(!probe.Viewport.Raycast(view.Scene,{{.7,0,4},{0,0,-1}},stale),"Stale picking geometry");
    }
}

// The source rest triangle has a unit X/Y tangent frame. Its deformed
// vertices are tabulated independently of the follower's expected stream.
constexpr std::array<Vector3,3> Bind{{{-1,-1,0},{3,-1,0},{-1,3,0}}};
constexpr std::array<Vector3,3> Tilt{{{0,1,-.5f},{0,-3,-.5f},{3,1,3.5f}}};

struct Fixture {
    MeshRenderData Source,Target;
    std::shared_ptr<const SurfaceBindingData> Mapping;

    explicit Fixture(float influence=1) {
        Source=Mesh(std::array{Vertex{Bind[0]},Vertex{Bind[1]},Vertex{Bind[2]}},true);
        Target=Quad(true,[](Vector3 p){p.Z=.125f;return Vertex{p};});
        MorphTarget turn{1},slide{1},own{1};
        for(unsigned i=0;i<3;++i) {
            turn.Deltas.push_back({i,Tilt[i]-Bind[i],{},{}});
            slide.Deltas.push_back({i,{.5f,0,0},{},{}});
        }
        for(unsigned i=0;i<4;++i)own.Deltas.push_back({i,{0,.25f,0},{},{}});
        Source.MorphChannels={{1,"Tilt",0,1,0,{turn}},
            {2,"Shift",-2,2,0,{slide},MorphEvaluationMode::LinearExtrapolation}};
        Target.MorphChannels={{3,"Local",0,1,0,{own}}};

        // Exact projections on the rest triangle. No nearest-point solver
        // or production deformation evaluator participates in the oracle.
        auto data=std::make_shared<SurfaceBindingData>();
        data->SourceVertexCount=data->SourceIndexCount=3;
        std::string error;
        if(!ComputeSurfaceSignature(Source,data->SourceSignature,error)||
           !ComputeSurfaceSignature(Target,data->TargetSignature,error))throw std::runtime_error(error);
        for(unsigned i=0;i<4;++i) {
            const auto p=Corner(i);
            const float b=(p.X+1)*.25f,c=(p.Y+1)*.25f;
            data->Points.push_back({0,{1-b-c,b,c},{0,0,.125f},influence});
        }
        if(!ValidateSurfaceBinding(*data,Source,Target,error))throw std::runtime_error(error);
        Mapping=std::move(data);
    }
};

// For Tilt, anchor=(.75+.75y,-x,.5+y). Frame columns are
// (0,-1,0), (.6,0,.8), (-.8,0,.6). The .125 offset follows N;
// the follower's .25 local displacement follows B, not the stretched edge.
Vertex Expected(Vector3 p,float shift,float own) {
    return {{.65f+.75f*p.Y+shift+.15f*own,-p.X,.575f+p.Y+.2f*own},
            {-.8f,0,.6f},{0,-1,0,-1}};
}
Vector3 Pose(Vector3 p,float x) {return {1.25f*p.X+x,.75f*p.Y,p.Z};}

void CheckReferences() {
    for(bool reverse:{false,true})for(bool precision:{false,true}) {
        const auto mesh=Extrapolated(false,reverse,precision);
        const auto& channel=mesh.MorphChannels.front();
        Require(IsValidMorphEvaluation(channel),"Invalid synthetic curve");
        const auto segment=ResolveMorphSegment(channel,reverse?-1.5f:1.5f);
        for(unsigned i=0;i<4;++i) {
            const auto d=SampleMorphDelta(channel,segment,i);
            Require(d.Position.X==(precision?.75f:i&1?0.f:-.75f)&&
                d.Normal.X==(precision?.75f:0.f)&&d.Tangent.Y==d.Normal.X,"CPU extrapolation reference");
        }
    }
    const Fixture f;
    SurfaceFrame frame;
    Require(MakeSurfaceFrame(Bind[0],Bind[1],Bind[2],frame),"Rest frame");
    for(unsigned i=0;i<4;++i) {
        const auto corner=Corner(i);
        const auto base=corner+Vector3{0,0,.125f};
        const SurfaceVertex own{base+Vector3{0,.25f,0},{0,0,1},{1,0,0,-1}};
        SurfaceVertex result;
        const auto v=Expected(corner,0,1);
        Require(EvaluateSurfacePoint(f.Mapping->Points[i],frame,Tilt[0],Tilt[1],Tilt[2],base,own,result)&&
            (v.P-result.Position).Length()<1.e-5f&&(v.N-result.Normal).Length()<1.e-5f&&
            std::abs(result.Tangent.X)<1.e-5f&&std::abs(result.Tangent.Y+1)<1.e-5f&&
            std::abs(result.Tangent.Z)<1.e-5f&&result.Tangent.W==-1,"CPU frame differs from analytic fixture");
    }
}

void Attach(const Part& source,const Part& target,std::shared_ptr<const SurfaceBindingData> mapping) {
    SurfaceBinding binding{source.Object->GetInstanceID(),std::move(mapping)};
    std::string error;
    if(!target.Renderer->SetSurfaceBinding(&binding,error))throw std::runtime_error("Bind: "+error);
}

void Resident(const Probe& probe) {
    const auto& stats=probe.Stats();
    Require(stats.SurfaceCacheHits&&!stats.SurfaceDispatches&&!stats.SurfaceBindingUploadBytes&&!stats.MorphDispatches&&
        !stats.MorphWeightUploadBytes,"Stationary local surface re-evaluated or re-uploaded");
}

void ShadowScene(const Probe& probe,const RenderView& view,const Part& caster) {
    auto floor=probe.Add(view,Quad(false,[](Vector3 p){return Vertex{p*7.f};}),Receiver,{0,0,-1});
    Require(floor.Renderer->SetShadowCastingMode(ShadowCastingMode::Off)&&
        caster.Renderer->SetShadowCastingMode(ShadowCastingMode::ShadowsOnly),"Cannot isolate shadow caster");
    auto* light=view.Scene->CreateGameObject("Key");
    light->GetTransform()->SetLocalRotation({0,1,0,0});
    auto* sun=light->AddComponent<ILightComponent>();
    auto settings=sun->GetSettings();
    settings.Type=LightType::Directional;settings.Shadows.Enabled=true;settings.Shadows.Soft=false;
    settings.Shadows.Resolution=512;settings.Shadows.CascadeCount=1;
    Require(sun->SetSettings(settings),"Cannot set directional light");
}

void NarrowSurface(const Probe& probe) {
    // A nondegenerate but nearly parallel pair of edges. Bind only triangle
    // zero, then force a real source stream even when only vertex 3 moves.
    const Vector3 b{.91f,.7f,.53f},c=b*.7f+Vector3{10*1.e-7f,0,0};
    auto mesh=Mesh(std::array{Vertex{},Vertex{b},Vertex{c},Vertex{{0,1,0}}},false);
    const Vector3 shift{.0625f,0,0};
    const MorphDelta unrelated{3,{0,0,.25f},{},{}};
    mesh.MorphChannels={{1,"Motion",0,1,0,{{.5f,{unrelated}},
        {1,{{0,shift,{},{}},{1,shift,{},{}},{2,shift,{},{}},unrelated}}}}};
    const std::array<std::uint32_t,1> region{0};
    const auto quad=[](float x) {
        return Quad(false,[&](Vector3 p) {
            const float d=std::sqrt(.64f+.75f*.75f);
            return Vertex{p+Vector3{x,0,0},{.6f,0,.8f},{.64f/d,.75f/d,-.48f/d,-1}};
        });
    };
    // The same precision shader must report green for both final streams
    // (position within 0.1 mm and directions within 0.1 degrees).
    const auto baked=probe.Scene();
    probe.Add(baked,quad(.75f),Precision);
    const auto expected=probe.Read(baked);
    PrecisionPixels(expected,true);
    for(bool move:{false,true}) {
        auto targetMesh=quad(move?.75f-shift.X:.75f);
        std::shared_ptr<const SurfaceBindingData> binding;
        std::string error;
        if(!BuildSurfaceBinding(mesh,targetMesh,{{},region},binding,error))throw std::runtime_error(error);
        const auto view=probe.Scene();
        const auto source=probe.Add(view,mesh);
        source.Renderer->SetVisible(false);
        const auto target=probe.Add(view,std::move(targetMesh),Precision);
        Attach(source,target,binding);
        const auto rest=probe.Read(view);
        PrecisionPixels(rest,!move);
        if(!move)Same(rest,expected,"Narrow rest frame");
        source.Weight(1,move?1.f:.5f);
        const auto actual=probe.Read(view);
        const auto& s=probe.Stats();
        Require(s.MorphDispatches==1&&s.SurfaceDispatches==1,"Narrow probe missed a compute pass");
        Require((actual!=rest)==move,"Narrow frame moved unexpectedly or ignored translation");
        Same(actual,expected,move?"Narrow translated triangle":"Narrow unchanged triangle");
        PrecisionPixels(actual,true);
        probe.Hit(view,target,{.96875f,.0625f,0});
        source.Weight(1,0);
        Same(probe.Read(view),rest,"Narrow frame did not return to rest");
    }
}

void SharedFollowers(const Probe& probe,const Fixture& f,std::uint64_t singleUpload) {
    const auto view=probe.Scene();
    const auto source=probe.Add(view,f.Source);
    source.Renderer->SetVisible(false);
    source.Weight(2,-1);
    const auto left=probe.Add(view,f.Target,Inspect,{-.5f,0,0});
    // Add() registers a new mesh each time. Bind this instance to the exact
    // same provider identity, not just a copy of the same vertex bytes.
    auto* node=view.Scene->CreateGameObject("Second follower");
    node->GetTransform()->SetLocalPosition({1.5f,0,0});
    node->AddComponent<IMeshComponent>()->SetMesh(left.Object->GetComponent<IMeshComponent>()->GetMesh());
    Part right{node,node->AddComponent<IMeshRendererComponent>(),nullptr};
    Require(right.Renderer->SetMaterials({left.Renderer->GetMaterial(0)}),"Second follower material");
    right.Skin=node->AddComponent<ISkinnedMeshRendererComponent>();
    right.Pose(.125f);
    for(const auto& follower:{left,right}) {
        Attach(source,follower,f.Mapping);
        follower.Weight(3,1);
    }
    // Local shift -.5, then x'=1.25x+.125, y'=.75y. The two quads
    // are centred at x=-1,+1. Y spans [0,.375] or [-.140625,.234375].
    const auto rays=[&](bool split) {
        probe.Hit(view,left,{-1,.3125f,.125f});
        probe.Hit(view,right,{1,split?-.0625f:.3125f,.125f});
        SceneRaycastHit hit;
        Require(!probe.Viewport.Raycast(view.Scene,{{1,split?.3125:-.0625,4},{0,0,-1}},hit)&&
            probe.Viewport.GetLastError().empty(),"Right follower retained a stale silhouette");
    };
    const auto& s=probe.Stats();
    const auto shared=probe.Read(view);
    Require(s.VisibleObjects==2&&s.SurfaceDispatches==1&&s.SurfaceVertices==4&&s.SurfaceCacheHits&&
        s.SurfaceOutputBytes==192&&s.SurfaceBindingUploadBytes==singleUpload&&s.MorphDispatches==2&&
        s.MorphWeightUploadBytes==3*sizeof(float),"Identical followers did not share mapping and shape");
    rays(false);
    right.Weight(3,.25f);
    const auto split=probe.Read(view);
    Require(split!=shared&&s.VisibleObjects==2&&s.SurfaceDispatches==1&&s.SurfaceVertices==4&&
        s.SurfaceOutputBytes==384&&s.SurfaceCacheHits&&!s.SurfaceBindingUploadBytes&&!s.MorphSourceUploadBytes&&
        s.MorphDispatches==1&&s.MorphWeightUploadBytes==sizeof(float),"Editing one follower invalidated its sibling");
    rays(true);
    right.Weight(3,1);
    Same(probe.Read(view),shared,"Rejoined followers");
    Resident(probe);
    Require(s.VisibleObjects==2&&s.SurfaceOutputBytes==192&&!s.SurfaceVertices&&!s.MorphSourceUploadBytes,
        "Restoring the weight did not reuse the surviving output");
    rays(false);
    const auto baked=probe.Scene();
    for(float x:{-1.f,1.f})probe.Add(baked,Quad(false,[x](Vector3 p) {
        return Vertex{{x+1.25f*p.X,.75f*p.Y+(x<0?.1875f:.046875f),.125f}};
    }));
    Same(split,probe.Read(baked),"Independent split silhouettes");
}

void Wrap(const Probe& probe) {
    const Fixture f;
    const auto view=probe.Scene();
    const auto source=probe.Add(view,f.Source,Inspect,{-.5f,.25f,0});
    source.Renderer->SetVisible(false);
    source.Pose(-.625f);
    const auto target=probe.Add(view,f.Target);
    Attach(source,target,f.Mapping);
    source.Weight(1,1);
    target.Weight(3,1);
    const auto& stats=probe.Stats();
    const auto first=probe.Read(view);
    const auto singleUpload=stats.SurfaceBindingUploadBytes;
    Require(stats.VisibleObjects==1&&stats.DrawCalls==1&&stats.DepthPrepassDrawCalls==1&&
        stats.SurfaceDispatches==1&&stats.SurfaceVertices==4&&stats.SurfaceBindingUploadBytes>0,
        "Hidden source or initial wrap dispatch");
    Same(probe.Read(view),first,"Unchanged binding");
    Resident(probe);
    source.Pose(.5f);
    Same(probe.Read(view),first,"Source bones leaked into common bind space");
    Resident(probe);

    // Keep this scene active between edits. A full scene switch here would
    // conceal missed source notifications in the incremental renderer.
    source.Weight(2,-1.5f);
    const auto shifted=probe.Read(view);
    Require(shifted!=first&&stats.SurfaceDispatches==1&&!stats.SurfaceBindingUploadBytes,
        "Hidden source edit did not update just the dependent shape");
    probe.Hit(view,target,Pose({.05f,0,.775f},.125f));
    target.Weight(3,0);
    const auto edited=probe.Read(view);
    Require(edited!=shifted&&stats.SurfaceDispatches==1&&!stats.SurfaceBindingUploadBytes,
        "Local edit did not update just the follower");
    target.Pose(-.25f);
    const auto posed=probe.Read(view);
    Require(edited!=posed,"Follower pose ignored");
    Resident(probe);
    probe.Hit(view,target,Pose({-.1f,0,.575f},-.25f));

    const auto bake=[&](float shift,float own,float pose) {
        return Quad(false,[&](Vector3 p){
            auto v=Expected(p,shift,own);
            v.P=Pose(v.P,pose);
            return v;
        });
    };
    const auto reference=[&](float shift,float own,float pose) {
        const auto baked=probe.Scene();
        probe.Add(baked,bake(shift,own,pose));
        return probe.Read(baked);
    };
    Same(first,reference(0,1,.125f),"Offset and rotated local displacement");
    Same(shifted,reference(-.75f,1,.125f),"Hidden source continuation");
    Same(edited,reference(-.75f,0,.125f),"Follower morph removal");
    auto baked=probe.Scene();
    const auto expected=probe.Add(baked,bake(-.75f,0,-.25f));
    Same(posed,probe.Read(baked),"Single follower skin transform and rotated N/T");
    for(auto mode:{ClusterDebugView::SceneDepth,ClusterDebugView::Overdraw}) {
        auto actual=view;
        actual.ClusterDebug=baked.ClusterDebug=mode;
        const auto debug=probe.Read(actual);
        Same(debug,probe.Read(baked),mode==ClusterDebugView::SceneDepth?"Depth":"Overdraw");
    }
    baked.ClusterDebug=ClusterDebugView::None;
    ShadowScene(probe,view,target);
    ShadowScene(probe,baked,expected);
    const auto shadow=probe.Read(view);
    Require(stats.ShadowDrawCalls&&stats.DrawCalls==1,"No shadow-only surface draw");
    Same(shadow,probe.Read(baked),"Shadow-only surface");
    expected.Renderer->SetVisible(false);
    Require(shadow!=probe.Read(baked),"Shadow comparison had no caster contribution");

    // Replace binding with 1/2 influence under pure translation. After a
    // failed replacement, the previous mapping and rendered shape must survive.
    const auto partial=probe.Scene(2);
    const Fixture half(.5f);
    const auto driver=probe.Add(partial,half.Source);
    driver.Renderer->SetVisible(false);
    std::string error;
    const MorphDriverSet drivers{0,{{7,0}},{{2,{MorphDriverSource::Parameter,7},{}}}};
    if(!driver.Renderer->SetMorphDrivers(&drivers,error))throw std::runtime_error("Drivers: "+error);
    const auto follower=probe.Add(partial,half.Target,Preview,{1.25f,0,0});
    const auto outside=probe.Read(partial);
    Require(!stats.VisibleObjects&&!stats.SurfaceDispatches,"Unexpected unbound work");
    Attach(driver,follower,half.Mapping);
    // Consume the binding journal entry before the parameter edit. Only a
    // hidden source notification can now move the follower into the view.
    Require(probe.Read(partial)==outside,"Rest binding moved the off-screen follower");
    Require(driver.Renderer->SetMorphDriverParameter(7,-2),"Cannot edit hidden driver's scalar");
    if(!driver.Renderer->EvaluateMorphDrivers(error))throw std::runtime_error("Evaluate: "+error);
    const auto crossed=probe.Read(partial);
    Require(crossed!=outside&&stats.VisibleObjects==1&&stats.SurfaceDispatches==1,"Wrapped bounds did not re-enter");
    probe.Hit(partial,follower,{.75f,0,.125f});
    if(!driver.Renderer->EvaluateMorphDrivers(error))throw std::runtime_error("Repeat: "+error);
    Same(probe.Read(partial),crossed,"Unchanged driver");
    Resident(probe);
    auto invalid=std::make_shared<SurfaceBindingData>(*half.Mapping);
    invalid->Points[0].Triangle=invalid->SourceIndexCount/3;
    SurfaceBinding bad{driver.Object->GetInstanceID(),invalid};
    Require(!follower.Renderer->SetSurfaceBinding(&bad,error)&&!error.empty(),"Accepted invalid triangle");
    Same(probe.Read(partial),crossed,"Failed rebind changed pixels");
    Resident(probe);
    const auto halfRef=probe.Scene(2);
    probe.Add(halfRef,Quad(false,[](Vector3 p){return Vertex{Pose({p.X-.5f,p.Y,.125f},.125f)};}),Preview,{1.25f,0,0});
    Same(crossed,probe.Read(halfRef),"Half influence");
    if(!follower.Renderer->SetSurfaceBinding(nullptr,error))throw std::runtime_error("Unbind: "+error);
    Require(probe.Read(partial)==outside&&!stats.VisibleObjects&&!stats.SurfaceDispatches,
        "Unbound shape or surface work persisted");
    SharedFollowers(probe,f,singleUpload);
    NarrowSurface(probe);
}
} // namespace

int main(int argc,char** argv) try {
    CheckReferences();
    if(argc==1) {
        std::cout<<"PASS analytical references (CPU)\n";
        return 0;
    }
    Require(argc==3,"Expected SDK directory and extrapolation or wrap");
    const std::string_view mode=argv[2];
    Require(mode=="extrapolation"||mode=="wrap","Unknown surface test mode");
    Provider provider;
    std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
    Require(bool(runtime),"Cannot load matching Runtime SDK");
    runtime->SetResourceProvider(&provider);
    std::string error;
    std::unique_ptr<IRuntimeViewport> viewport(runtime->CreateOffscreenRenderer(Side,Side,&provider,error));
    if(!viewport) {std::cout<<"SKIP "<<error<<'\n';return 77;}
    const Probe probe{*runtime,*viewport,provider};
    if(mode=="extrapolation")Extrapolation(probe);
    else Wrap(probe);
    viewport.reset();
    runtime->SetResourceProvider(nullptr);
    std::cout<<"PASS "<<mode<<" offscreen\n";
    return 0;
} catch(const std::exception& e) {
    std::cerr<<"FAIL "<<e.what()<<'\n';
    return 1;
}
