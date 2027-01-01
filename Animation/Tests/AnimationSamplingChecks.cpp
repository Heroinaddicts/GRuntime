#include "AnimationResources.h"
#include "AnimationSampling.h"
#include "HumanRetarget.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
using namespace GRuntime;
const ResourceReference rig{"0123456789abcdef0123456789abcdef",1};
const ResourceReference motion{rig.Guid,2};
const ResourceReference sourceAvatar{rig.Guid,3},targetAvatar{rig.Guid,4};

void Check(bool valid,const char* message) {
    if(!valid)throw std::runtime_error(message);
}
bool Near(float a,float b) {return std::fabs(a-b)<=1e-6f;}

struct Provider final:IRuntimeResourceProvider {
    SkeletonData Skeleton;
    AnimationClipData Clip;
    HumanoidAvatarData Source,Target;
    std::uint64_t Revision=1,ClipRevision=1,TargetRevision=1;
    std::uint64_t GetRevision() const override {return Revision;}
    std::uint64_t GetResourceRevision(const ResourceReference& ref) const override {
        return ref==motion?ClipRevision:ref==targetAvatar?TargetRevision:1;
    }
    bool LoadMesh(const ResourceReference&,MeshRenderData&,std::string&) override {return false;}
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&) override {return false;}
    bool LoadMaterial(const ResourceReference&,MaterialRenderData&,std::string&) override {return false;}
    bool LoadSkeleton(const ResourceReference&,SkeletonData& out,std::string&) override {
        out=Skeleton;
        return true;
    }
    bool LoadAnimationClip(const ResourceReference&,AnimationClipData& out,std::string&) override {
        out=Clip;
        return true;
    }
    bool LoadHumanoidAvatar(const ResourceReference& ref,HumanoidAvatarData& out,std::string&) override {
        out=ref==sourceAvatar?Source:Target;
        return true;
    }
};

void CheckRetarget() {
    Provider provider;
    // The human hierarchy is deliberately not parent-first. The two profiles
    // share one skeleton but have different mappings, reference poses and scales.
    provider.Source.Skeleton=rig;
    for(unsigned i=0;i<unsigned(HumanBone::Count);++i) {
        const auto role=HumanBone(i);
        const std::string path=HumanBoneName(role);
        provider.Skeleton.Nodes.push_back({path,path,HumanBoneParent(role),{}});
        provider.Source.Bones.push_back({role,path,{}});
        provider.Source.ReferencePose.emplace_back();
    }
    provider.Target=provider.Source;
    provider.Source.Bones.erase(provider.Source.Bones.begin()+unsigned(HumanBone::LeftEye));
    provider.Target.HumanScale=2;
    provider.Target.ReferencePose[0].Position.Y=3;
    const auto eye=unsigned(HumanBone::LeftEye);
    provider.Target.ReferencePose[eye].Position.X=4;
    provider.Clip.SourceAvatar=sourceAvatar;
    provider.Clip.Duration=1;
    provider.Clip.Tracks={"Hips"};
    provider.Clip.Frames={{0,{{}}},{1,{{{2,0,0}}}}};
    provider.Clip.RootMotionNodePath="Hips";
    provider.Clip.RootMotion={{{},{}},{{2,0,0},{}}};
    AnimationResources cache;
    cache.SetProvider(&provider);
    std::string error;
    std::vector<TransformPose> out;
    std::vector<float> coverage;
    const auto* skeleton=cache.Skeleton(rig,error);
    const auto* source=cache.Avatar(sourceAvatar,error);
    const auto* clip=cache.Clip(motion,error);
    Check(skeleton&&source&&clip,"Cannot prepare retarget fixture");
    const auto sample=[&](double time,bool strip,float x,float y) {
        const auto* target=cache.Avatar(targetAvatar,error);
        Check(target&&HumanRetarget::Sample(cache,*clip,*skeleton,*source,*skeleton,*target,time,true,
                                           strip,out,coverage,error),"Retarget failed");
        Check(Near(out[0].Position.X,x)&&Near(out[0].Position.Y,y)&&Near(out[eye].Position.X,4)&&
              coverage==std::vector<float>(out.size(),1),"Rig mapping, root motion or reference fallback changed");
    };
    sample(.5,false,2,3);
    sample(.5,true,0,3);
    sample(1.25,false,1,3);
    provider.Target.ReferencePose[0].Position.Y=7;
    ++provider.TargetRevision;++provider.Revision;
    sample(.5,false,2,7);
    provider.Target.Bones[0].Path="Missing";
    ++provider.TargetRevision;++provider.Revision;
    Check(!cache.Avatar(targetAvatar,error)&&!error.empty(),"Stale rig accepted after invalid reimport");
    provider.Target.Bones[0].Path="Hips";
    ++provider.TargetRevision;++provider.Revision;
    sample(.5,true,0,7);
}

void CheckMorphSampling() {
    AnimationClipData clip;
    clip.Duration=4;
    clip.MorphTracks={{"face",17,.25f,false,{
        {.25f,-1,0,0,MorphInterpolation::Step},{1,0,0,2,MorphInterpolation::Hermite},
        {3,1,-1,0,MorphInterpolation::Linear},{3.5f,0}}}};
    std::string error;
    Check(AnimationSampling::PrepareClip(clip,error),"Valid pure morph clip rejected");
    const auto sample=[&](double t){return AnimationSampling::SampleMorph(clip.MorphTracks.front(),t);};
    Check(sample(0)==-1&&sample(.99)==-1&&sample(1)==0&&sample(2)==1.25&&sample(3)==1&&
          sample(3.25)==.5&&sample(4)==0,"Morph endpoint, interpolation or second-based tangent mismatch");
    auto rejects=[&](auto mutate){
        auto invalid=clip;mutate(invalid);
        Check(!AnimationSampling::PrepareClip(invalid,error)&&!error.empty(),"Malformed morph clip accepted");
    };
    rejects([](auto& c){c.MorphTracks.clear();});
    rejects([](auto& c){c.MorphTracks.push_back(c.MorphTracks.front());});
    rejects([](auto& c){c.MorphTracks[0].Channel=0;});
    rejects([](auto& c){c.MorphTracks[0].Keys[1].Time=.25f;});
    rejects([](auto& c){c.MorphTracks[0].Keys.back().Time=5;});
    rejects([](auto& c){c.MorphTracks[0].Keys[0].Interpolation=MorphInterpolation(3);});
    rejects([](auto& c){c.MorphTracks[0].Keys[0].InSlope=std::numeric_limits<float>::infinity();});
    rejects([](auto& c){c.MorphTracks[0].Reference=std::numeric_limits<float>::quiet_NaN();});
    rejects([](auto& c){c.SourceAvatar=sourceAvatar;});
    rejects([](auto& c){c.Frames.push_back({});});
    rejects([](auto& c){c.RootMotion.push_back({});});
    std::vector<AnimatorMorphContribution> mixed={{"a",1,1,1},{"b",1,0,.5}};
    AnimationSampling::BlendMorphs(mixed,{{"b",1,1,1},{"a",2,1,.5}},.25);
    Check(mixed.size()==3&&mixed[0].AbsoluteCoverage==.75&&mixed[0].Offset==.75&&
          mixed[1].AbsoluteCoverage==.25&&mixed[1].Offset==.625&&
          mixed[2].AbsoluteCoverage==.25&&mixed[2].Offset==.125,"Sparse fade coverage was applied twice");
    AnimationClipData curve;curve.Duration=1;
    curve.MorphTracks={{"face",17,.1f,true,{{0,.1f},{1,.9f}}}};
    Check(AnimationSampling::PrepareClip(curve,error),"Relative morph rejected");
    AnimationSampling::SampleMorphs(curve,1.5,true,mixed);
    MorphBinding route{"face",17,1,17};
    double factor=1,offset=0;
    AnimationSampling::AccumulateMorph(mixed.at(0),route,.5,factor,offset);
    Check(Near(float(.35*factor+offset-.05),.50f),"Relative reference, loop or live delta mismatch");
    AnimationClipData reference;reference.Duration=1;
    reference.MorphTracks={{"face",18,0,false,{{0,.9f}}},{"face",17,0,false,{{0,.1f},{1,.3f}}}};
    Check(AnimationSampling::PrepareClip(reference,error),"Sparse reference rejected");
    AnimatorLayer layer;layer.BlendingMode=AnimatorLayerBlendingMode::Additive;layer.ReferenceTime=.5f;
    AnimationSampling::SampleMorphs(curve,1.5,false,mixed,&layer,&reference);
    Check(mixed.size()==1&&mixed[0].AbsoluteCoverage==0&&Near(float(mixed[0].Offset),.7f),"Reference channel/time mismatch");
    route.Scale=.5f;route.Bias=.3f;
    AnimationSampling::AccumulateMorph(mixed[0],route,1,factor,offset);
    Check(Near(float(offset),.55f),"Relative route did not cancel bias");
    AnimationSampling::AccumulateMorph({"face",17,.25,.2},route,.5,factor,offset);
    Check(Near(float(factor),.875f)&&Near(float(offset),.56875f),"Premultiplied absolute mapping mismatch");
}
void CheckSampling() {
    Provider source;
    source.Skeleton.Nodes={{"root","",-1,{}},{"untracked","",0,{}},{"joint","",0,{}}};
    source.Skeleton.Nodes[1].Transform.Position.X=7;
    source.Clip.Tracks={"joint","root"};
    source.Clip.Duration=1;
    const TransformPose a{{2,0,0},{0,0,0,3},{1,2,3}};
    const TransformPose b{{6,0,0},{0,-5,0,-5},{3,2,1}};
    source.Clip.Frames={{0,{a,b}},{1,{b,a}}};
    AnimationResources cache;
    cache.SetProvider(&source);
    std::string error;
    const auto* skeleton=cache.Skeleton(rig,error);
    const auto* clip=cache.Clip(motion,error);
    Check(skeleton&&clip,"Valid clip rejected");
    Check(clip->Frames[0].Poses[0].Rotation.W==1&&source.Clip.Frames[0].Poses[0].Rotation.W==3,
          "Normalize only the private cached copy");
    const ResourceReference otherGuid{"1123456789abcdef0123456789abcdef",motion.LocalID};
    const ResourceReference otherID{motion.Guid,std::numeric_limits<std::uint64_t>::max()};
    const auto* other=cache.Clip(otherGuid,error);
    const auto* last=cache.Clip(otherID,error);
    Check(other&&last&&clip!=other&&clip!=last&&other!=last,"Resource key collision");
    const auto generation=cache.GetGeneration();
    ++source.Revision;
    Check(cache.GetGeneration()==generation&&cache.Clip(motion,error)==clip,"Unrelated import discarded clip");

    std::vector<TransformPose> first,second;
    std::vector<float> coverage;
    Check(AnimationSampling::Sample(cache,*clip,*skeleton,2.5,true,first,error,&coverage)&&
          AnimationSampling::Sample(cache,*clip,*skeleton,2.5,false,second,error),"Sample failed");
    Check(coverage==std::vector<float>{1,0,1}&&first[1].Position.X==7,"Sparse track coverage or fallback changed");
    Check(first[2].Position.X==4&&first[2].Scale.Z==2&&Near(first[2].Rotation.Y,.38268343f)&&
          Near(first[2].Rotation.W,.92387953f)&&Near(first[0].Rotation.Y,-.38268343f),
          "Independent sample or shortest arc changed");
    Check(second[2].Position.X==6&&Near(second[2].Rotation.W,-.70710678f),"Non-looping endpoint changed");
    const auto start=AnimationSampling::Blend(a,b,-1),end=AnimationSampling::Blend(a,b,2);
    Check(start.Rotation.W==1&&start.Position.X==2&&Near(end.Rotation.Y,.70710678f)&&
          Near(end.Rotation.W,.70710678f)&&end.Position.X==6&&end.Scale.Z==1,"Full override lost hemisphere or TRS");

    std::swap(source.Clip.Tracks[0],source.Clip.Tracks[1]);
    ++source.ClipRevision;
    ++source.Revision;
    clip=cache.Clip(motion,error);
    Check(clip&&cache.GetGeneration()!=generation&&cache.Skeleton(rig,error)==skeleton&&
          cache.Clip(otherGuid,error)==other&&cache.Clip(otherID,error)==last,"Selective reload failed");
    Check(AnimationSampling::Sample(cache,*clip,*skeleton,0,true,first,error)&&first[0].Position.X==2,
          "Stale track mapping after reload");
    for(float invalid:{0.f,std::numeric_limits<float>::quiet_NaN(),std::numeric_limits<float>::infinity()}) {
        source.Clip.Frames[0].Poses[0].Rotation.W=invalid;
        ++source.ClipRevision;
        ++source.Revision;
        error.clear();
        Check(!cache.Clip(motion,error)&&!error.empty(),"Invalid rotation accepted");
    }
    source.Clip.Frames[0].Poses[0].Rotation.W=std::numeric_limits<float>::max();
    Check(cache.Clip(motion,error)!=nullptr,"Failed load poisoned cache or rejected finite rotation");
}

void CheckLayerEndpoints() {
    // A rounding difference at an endpoint can reverse the shortest arc
    // when the next layer is a half-turn away.
    TransformPose input,expected,upper;
    input.Rotation={-2.578852654f,1.594783783f,3.152689457f,1.803787231f};
    Quaternion unit;
    Check(input.Rotation.TryNormalize(unit)&&unit.TryNormalize(expected.Rotation),"Invalid test rotation");
    const auto& q=expected.Rotation;
    upper.Rotation={q.Y,-q.X,q.W,-q.Z};
    const auto reference=AnimationSampling::Blend(expected,upper,.5f).Rotation;
    for(float weight:{0.f,1.f}) {
        const auto lower=AnimationSampling::Blend(input,input,weight);
        const auto mixed=AnimationSampling::Blend(lower,upper,.5f).Rotation;
        Check(Near(mixed.X,reference.X)&&Near(mixed.Y,reference.Y)&&
              Near(mixed.Z,reference.Z)&&Near(mixed.W,reference.W),"Layer endpoint changed the next rotation arc");
    }
}

void Benchmark() {
    constexpr int bones=48,instances=440;
    Provider source;
    for(int i=0;i<bones;++i) {
        source.Skeleton.Nodes.push_back({std::to_string(i),"",i-1,{}});
        source.Clip.Tracks.push_back(std::to_string(i));
    }
    source.Clip.Duration=1;
    for(int k=0;k<=30;++k) {
        AnimationFrame frame;
        frame.Time=k/30.f;
        for(int i=0;i<bones;++i) {
            const float angle=std::sin(k*.15f+i)*((i%3)*.25f),scale=k%2==0?1.5f:-.6f;
            frame.Poses.push_back({{.01f*i,angle,k*.02f},{0,scale*std::sin(angle),0,scale*std::cos(angle)},{1,1,.9f}});
        }
        source.Clip.Frames.push_back(std::move(frame));
    }
    AnimationResources cache;
    cache.SetProvider(&source);
    std::string error;
    const auto* skeleton=cache.Skeleton(rig,error);
    const auto* clip=cache.Clip(motion,error);
    Check(skeleton&&clip,"Benchmark fixture rejected");
    std::vector<std::vector<TransformPose>> sampled(instances),output(instances,std::vector<TransformPose>(bones));
    std::vector<float> coverage;
    const auto measure=[](const char* name,auto evaluate) {
        using Clock=std::chrono::steady_clock;
        std::vector<double> times;
        for(int frame=-4;frame<70;++frame) {
            const auto start=Clock::now();
            evaluate(frame);
            const auto elapsed=Clock::now()-start;
            if(frame>=0)times.push_back(std::chrono::duration<double,std::milli>(elapsed).count());
        }
        std::sort(times.begin(),times.end());
        std::cout<<name<<"="<<times[times.size()/2]<<" ";
    };
    measure("lookup_ms",[&](int) {
        for(int i=0;i<6*instances;++i)Check(cache.Clip(motion,error)==clip,"Cache miss");
    });
    measure("sample_ms",[&](int frame) {
        for(int i=0;i<instances;++i)
            Check(AnimationSampling::Sample(cache,*clip,*skeleton,(frame+4)/60.+i/double(instances+1),true,
                                            sampled[i],error,&coverage),"Sample failed");
    });
    measure("override_ms",[&](int) {
        for(int i=0;i<instances;++i)for(int j=0;j<bones;++j)
            output[i][j]=AnimationSampling::Blend(skeleton->Nodes[j].Transform,sampled[i][j],1);
    });
    std::cout<<"instances="<<instances<<" bones="<<bones<<" last_x="<<output.back().back().Position.X<<'\n';
}
}

int main(int argc,char** argv) {
    try {
        if(argc==2&&std::string_view(argv[1])=="--benchmark")Benchmark();
        else if(argc==1) {CheckSampling();CheckLayerEndpoints();CheckRetarget();CheckMorphSampling();}
        else return 2;
    }catch(const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        return 1;
    }
}
