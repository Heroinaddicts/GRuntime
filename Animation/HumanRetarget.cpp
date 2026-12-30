#include "HumanRetarget.h"
#include "AnimationResources.h"
#include "AnimationSampling.h"
#include "AnimationMotion.h"
namespace GRuntime::HumanRetarget {
bool Sample(AnimationResources& resources,const AnimationClipData& clip,const SkeletonData& source,const HumanoidAvatarData& sourceAvatar,
    const SkeletonData& target,const HumanoidAvatarData& targetAvatar,double time,bool loop,bool strip,
    std::vector<TransformPose>& output,std::vector<float>& coverage,std::string& error){
    std::vector<TransformPose> sampled,sourceWorld;
    if(!AnimationSampling::Sample(resources,clip,source,time,loop,sampled,error,&coverage))return false;
    for(std::size_t i=0;i<source.Nodes.size();++i)if(!coverage[i])sampled[i]=sourceAvatar.ReferencePose[i];
    if(strip&&!AnimationMotion::Strip(clip,source,time,loop,sampled,error))return false;
    if(!HumanMath::World(source,sampled,sourceWorld,error))return false;
    const auto* from=resources.Layout(source,sourceAvatar,error);if(!from)return false;
    const auto* to=resources.Layout(target,targetAvatar,error);if(!to)return false;
    // A retargeted pose covers every target node, including reference-pose fallbacks.
    output=targetAvatar.ReferencePose;coverage.assign(output.size(),1);
    std::vector<TransformPose> world(output.size());std::vector<bool> done(output.size(),false);
    std::vector<int> chain;
    for(std::size_t start=0;start<output.size();++start){int cursor=int(start);
        while(cursor>=0&&!done[cursor]){chain.push_back(cursor);cursor=target.Nodes[cursor].Parent;}
        while(!chain.empty()){const int index=chain.back();chain.pop_back();const int parent=target.Nodes[index].Parent;
            auto desired=output[index];const auto human=static_cast<unsigned>(to->Roles[index]);
            if(human<from->Nodes.size()&&from->Nodes[human]>=0){
                const int sourceIndex=from->Nodes[human];
                const auto delta=HumanMath::Product(sourceWorld[sourceIndex].Rotation,HumanMath::Inverse(from->ReferenceWorld[sourceIndex].Rotation));
                const auto frame=HumanMath::Product(to->Axes[human],HumanMath::Inverse(from->Axes[human]));
                const auto targetWorld=HumanMath::Product(HumanMath::Product(HumanMath::Product(frame,delta),HumanMath::Inverse(frame)),to->ReferenceWorld[index].Rotation);
                desired.Rotation=parent>=0?HumanMath::Product(HumanMath::Inverse(world[parent].Rotation),targetWorld):targetWorld;
                if(human==unsigned(HumanBone::Hips)){
                    const auto displacement=HumanMath::Rotate(frame,sourceWorld[sourceIndex].Position-from->ReferenceWorld[sourceIndex].Position)*(targetAvatar.HumanScale/sourceAvatar.HumanScale);
                    const auto position=to->ReferenceWorld[index].Position+displacement;
                    desired.Position=parent>=0?HumanMath::Multiply(HumanMath::Rotate(HumanMath::Inverse(world[parent].Rotation),position-world[parent].Position),{1/world[parent].Scale.X,1/world[parent].Scale.Y,1/world[parent].Scale.Z}):position;
                }
            }
            output[index]=desired;world[index]=desired;
            if(parent>=0){world[index].Position=world[parent].Position+HumanMath::Rotate(world[parent].Rotation,HumanMath::Multiply(world[parent].Scale,desired.Position));world[index].Rotation=HumanMath::Product(world[parent].Rotation,desired.Rotation);world[index].Scale=HumanMath::Multiply(world[parent].Scale,desired.Scale);}
            done[index]=true;
        }
    }return true;
}
}
