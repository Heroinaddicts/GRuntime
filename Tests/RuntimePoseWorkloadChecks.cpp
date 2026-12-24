#include "GRuntimeExport.h"
#include "RuntimeResourceApi.h"
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
using namespace GRuntime;
using Clock = std::chrono::steady_clock;
constexpr unsigned Bones = 32;
const ResourceReference skeleton{"0123456789abcdef0123456789abcdef",1};
const ResourceReference clip{skeleton.Guid,2};

void Check(bool valid,const char* message) {
    if(!valid)throw std::runtime_error(message);
}
std::string Path(unsigned i) {return "/rig/joint"+std::to_string(i);}
int Parent(unsigned i) {return i?int((i-1)/2):-1;}

struct Assets final : IRuntimeResourceProvider {
    std::uint64_t GetRevision() const override {return 1;}
    bool LoadTexture(const ResourceReference&,TextureRenderData&,std::string&) override {return false;}
    bool LoadMaterial(const ResourceReference&,MaterialRenderData&,std::string&) override {return false;}
    bool LoadMesh(const ResourceReference&,MeshRenderData&,std::string&) override {return false;}
    bool LoadSkeleton(const ResourceReference& ref,SkeletonData& data,std::string&) override {
        if(ref!=skeleton)return false;
        data={};
        for(unsigned i=0;i<Bones;++i)data.Nodes.push_back({Path(i),"joint",Parent(i),{}});
        return true;
    }
    bool LoadAnimationClip(const ResourceReference& ref,AnimationClipData& data,std::string&) override {
        if(ref!=clip)return false;
        data={};
        data.Duration=1;
        data.SampleRate=1;
        for(unsigned i=0;i<Bones;++i)data.Tracks.push_back(Path(i));
        for(float time:{0.f,1.f}) {
            AnimationFrame frame;
            frame.Time=time;
            frame.Poses.resize(Bones);
            for(unsigned i=0;i<Bones;++i) {
                auto& pose=frame.Poses[i];
                pose.Position={time,.01f*i,0};
                const float a=i==0?0.f:time*(.03f*i);
                pose.Rotation={0,std::sin(a),0,std::cos(a)};
                pose.Scale={1,1+.02f*time,1};
            }
            data.Frames.push_back(std::move(frame));
        }
        return true;
    }
};
struct Rig {
    IAnimatorComponent* Animator;
    ISkinnedMeshRendererComponent* Skin;
    std::array<std::uint64_t,Bones> IDs;
    std::array<Mat4d,Bones> World;
    std::vector<Mat4> Palette;
};

Rig Create(IScene& scene) {
    Rig rig{};
    auto* root=scene.CreateGameObject("Rig");
    rig.Animator=root->AddComponent<IAnimatorComponent>();
    rig.Skin=root->AddComponent<ISkinnedMeshRendererComponent>();
    Check(rig.Animator&&rig.Skin,"Components unavailable");
    std::array<IGameObject*,Bones> nodes{};
    std::vector<AnimationNodeBinding> bindings;
    for(unsigned i=0;i<Bones;++i) {
        nodes[i]=scene.CreateGameObject("Joint",i?nodes[Parent(i)]:root);
        rig.IDs[i]=nodes[i]->GetInstanceID();
        bindings.push_back({Path(i),rig.IDs[i]});
    }
    rig.Animator->SetSkeleton(skeleton);
    rig.Animator->SetDefaultClip(clip);
    Check(rig.Animator->SetNodeBindings(bindings)&&rig.Animator->Play()&&
          rig.Skin->SetAnimatorObjectID(root->GetInstanceID()),"Cannot bind rig");
    return rig;
}

void CheckNodeLifetime(IGRuntime& runtime) {
    auto* scene=runtime.CreateScene("Sparse rig bindings");
    std::vector<std::uint64_t> ids;
    for(unsigned i=0;i<257;++i)ids.push_back(scene->CreateGameObject("Node")->GetInstanceID());
    for(unsigned i=0;i<ids.size();++i)if(i%67!=0)
        Check(scene->DestroyGameObject(runtime.QueryGameObject(ids[i])),"Cannot erase node");
    for(unsigned i=0;i<ids.size();++i) {
        auto* extra=scene->CreateGameObject("Replacement");
        Check(extra&&runtime.QueryGameObject(extra->GetInstanceID())==extra,"New ID is missing");
        auto* old=runtime.QueryGameObject(ids[i]);
        Check(i%67==0 ? old&&old->GetInstanceID()==ids[i] : !old,"Old ID resolved the wrong node");
    }
    Check(!runtime.QueryGameObject(0)&&!runtime.QueryGameObject(std::numeric_limits<std::uint64_t>::max()),
          "Unknown ID resolved");
    std::string error;
    Check(runtime.ParkAuthoringScenes({scene->GetInstanceID()},error),"Cannot park scene");
    Check(!runtime.QueryGameObject(ids[0]),"Parked object remained visible");
    Check(runtime.RestoreAuthoringScenes(error)&&runtime.QueryGameObject(ids[0]),"Cannot restore sparse scene");
    Check(runtime.DestroyScene(scene),"Cannot retire sparse scene");
    for(auto id:ids)Check(!runtime.QueryGameObject(id),"Retired ID resolved");
}

void CheckOverrides(std::vector<Rig>& rigs,const std::vector<SkinBinding>& bones,bool benchmark) {
    for(auto& rig:rigs)Check(rig.Skin->SetSkinPose(rig.Palette),"First override failed");
    const int frames=benchmark?80:2;
    double changed=0,unchanged=0;
    for(int n=0;n<frames;++n) {
        for(auto& rig:rigs)rig.Palette.back()(0,3)+=.125f;
        const auto start=Clock::now();
        for(auto& rig:rigs)Check(rig.Skin->SetSkinPose(rig.Palette),"Changed override failed");
        const auto middle=Clock::now();
        for(auto& rig:rigs)Check(rig.Skin->SetSkinPose(rig.Palette),"Repeated override failed");
        const auto end=Clock::now();
        changed+=std::chrono::duration<double,std::milli>(middle-start).count();
        unchanged+=std::chrono::duration<double,std::milli>(end-middle).count();
    }
    if(benchmark)std::cout<<"override rigs="<<rigs.size()<<" bones="<<Bones<<" frames="<<frames
        <<" changed_ms="<<changed/frames<<" unchanged_ms="<<unchanged/frames<<'\n';
    std::vector<Mat4> read;
    std::string error;
    // Cover all lanes, including the final vector, before testing restoration.
    auto& first=rigs.front();
    for(unsigned lane=0;lane<16;++lane) {
        auto invalid=first.Palette;
        for(float value:{std::numeric_limits<float>::quiet_NaN(),std::numeric_limits<float>::infinity(),
                         -std::numeric_limits<float>::infinity()}) {
            invalid.back().Data[lane]=value;
            Check(!first.Skin->SetSkinPose(invalid),"Non-finite coefficient was accepted");
        }
    }
    auto finite=first.Palette;
    finite.front().Data[0]=std::numeric_limits<float>::max();
    finite.back().Data[15]=std::numeric_limits<float>::lowest();
    Check(first.Skin->SetSkinPose(finite)&&first.Skin->SetSkinPose(first.Palette),"Finite extremes rejected");
    for(auto& rig:rigs) {
        auto invalid=rig.Palette;
        invalid.back().Data[15]=std::numeric_limits<float>::infinity();
        Check(!rig.Skin->SetSkinPose(invalid),"Invalid last matrix was accepted");
        Check(rig.Skin->GetSkinMatrices(bones,read,error)&&read.size()==Bones&&
              read.back()(0,3)==rig.Palette.back()(0,3)&&read.back().Data[15]==rig.Palette.back().Data[15],
              "Rejected override changed the palette");
        Check(rig.Skin->SetSkinPose({})&&rig.Skin->GetSkinMatrices(bones,read,error)&&read.size()==Bones&&
              read.back()(0,3)==float(rig.World.back()(0,3)),"Previous bound pose was not restored");
    }
}

void Run(IGRuntime& runtime,bool benchmark) {
    auto* scene=runtime.CreateScene("Pose workload");
    std::vector<Rig> rigs;
    for(unsigned i=0;i<(benchmark?192u:3u);++i)rigs.push_back(Create(*scene));
    std::vector<SkinBinding> bones;
    for(unsigned i=0;i<Bones;++i)bones.push_back({Path(i),{}});
    std::string error;
    for(bool direct:{false,true}) {
        if(direct)for(auto& rig:rigs)Check(rig.Animator->PlayClip(clip),"Direct clip failed");
        std::uint64_t digest=0;
        const int frames=benchmark?40:3;
        double evaluate=0,read=0,skin=0,submit=0;
        for(int n=-2;n<frames;++n) {
            const auto time=[n](unsigned i){return float((n+3+i*17)%97)/97.f;};
            const auto start=Clock::now();
            unsigned i=0;
            for(auto& rig:rigs) {
                const float phase=time(i++);
                Check(direct?rig.Animator->SeekClip(phase):rig.Animator->Seek(phase),"Seek failed");
            }
            const auto evaluated=Clock::now();
            for(auto& rig:rigs)for(unsigned j=0;j<Bones;++j) {
                auto* node=runtime.QueryGameObject(rig.IDs[j]);
                Check(node!=nullptr,"Missing bone");
                rig.World[j]=node->GetTransform()->GetWorldMatrix();
            }
            const auto sampled=Clock::now();
            for(auto& rig:rigs)
                Check(rig.Skin->GetSkinMatrices(bones,rig.Palette,error)&&rig.Palette.size()==Bones,"Invalid palette");
            const auto skinned=Clock::now();
            for(auto& rig:rigs)Check(rig.Skin->SetSkinPose(rig.Palette),"Cannot override palette");
            const auto submitted=Clock::now();
            if(n>=0) {
                const auto ms=[](auto elapsed){return std::chrono::duration<double,std::milli>(elapsed).count();};
                evaluate+=ms(evaluated-start);
                read+=ms(sampled-evaluated);
                skin+=ms(skinned-sampled);
                submit+=ms(submitted-skinned);
            }
            i=0;
            for(auto& rig:rigs) {
                Check(std::abs(rig.World[0](0,3)-time(i++))<1e-6,"Independent playback time lost");
                for(unsigned j=0;j<Bones;++j)for(unsigned k=0;k<16;++k) {
                    const auto value=rig.World[j].Data[k];
                    Check(float(value)==rig.Palette[j].Data[k],"Bound palette differs from bone");
                    digest=digest*31+std::bit_cast<std::uint64_t>(value);
                }
                Check(rig.Skin->SetSkinPose({}),"Cannot restore Animator palette");
            }
        }
        if(benchmark)std::cout<<"direct="<<direct<<" rigs="<<rigs.size()<<" bones="<<Bones
            <<" frames="<<frames<<" seek_ms="<<evaluate/frames<<" read_ms="<<read/frames
            <<" skin_ms="<<skin/frames<<" submit_ms="<<submit/frames<<" digest="<<digest<<'\n';
    }
    CheckOverrides(rigs,bones,benchmark);
}
}

int main(int argc,char** argv) {
    const bool benchmark=argc==3&&std::string_view(argv[2])=="--benchmark";
    if(argc!=2&&!benchmark)return 2;
    try {
        Assets assets;
        std::unique_ptr<GRuntime::IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime),"Runtime unavailable");
        runtime->SetResourceProvider(&assets);
        CheckNodeLifetime(*runtime);
        Run(*runtime,benchmark);
    }catch(const std::exception& error) {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}
