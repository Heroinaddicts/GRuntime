#include "AnimatorComponent.h"
#include "GameObject.h"
#include "Api/HumanoidValidation.h"
#include "Animation/JointSolver.h"
#include <cmath>
namespace GRuntime {
namespace {
bool Weight(float value){return std::isfinite(value)&&value>=0&&value<=1;}
}
bool AnimatorComponent::SetIKGoal(AvatarIKGoal goal,const AnimatorIKGoal& value){
    Quaternion rotation;
    if(goal>=AvatarIKGoal::Count||!HumanMath::Finite(value.Position)||!HumanMath::Finite(value.Hint)||
       !value.Rotation.TryNormalize(rotation)||!Weight(value.PositionWeight)||!Weight(value.RotationWeight)||!Weight(value.HintWeight)){
        _Error="Invalid IK goal";return false;
    }
    if(value.PositionWeight>0||value.RotationWeight>0||value.HintWeight>0){
        if(_Avatar.Guid.empty()){_Error="IK goals require a Humanoid Avatar";return false;}
        if(!Ensure())return false;
    }
    auto& current=_IKGoals[unsigned(goal)];
    const auto previous=current;
    current=value;current.Rotation=rotation;
    if(!_DispatchIK&&!_Pose.empty()&&(!Ensure()||!ApplyPose())){current=previous;return false;}
    return true;
}
AnimatorIKGoal AnimatorComponent::GetIKGoal(AvatarIKGoal goal)const{return goal<AvatarIKGoal::Count?_IKGoals[unsigned(goal)]:AnimatorIKGoal{};}
bool AnimatorComponent::SetLookAt(const AnimatorLookAt& value){
    if(!HumanMath::Finite(value.Position)||!Weight(value.Weight)||!Weight(value.BodyWeight)||
       !Weight(value.HeadWeight)||!Weight(value.EyesWeight)||!Weight(value.ClampWeight)){
        _Error="Invalid LookAt goal";return false;
    }
    if(value.Weight>0){
        if(_Avatar.Guid.empty()){_Error="LookAt requires a Humanoid Avatar";return false;}
        if(!Ensure())return false;
    }
    const auto previous=_LookAt;
    _LookAt=value;
    if(!_DispatchIK&&!_Pose.empty()&&(!Ensure()||!ApplyPose())){_LookAt=previous;return false;}
    return true;
}
void AnimatorComponent::ClearIKGoals(){for(auto& goal:_IKGoals)goal={};_LookAt={};if(!_DispatchIK&&!_Pose.empty()&&Ensure())ApplyPose();}
bool AnimatorComponent::ApplyHumanIK(std::vector<TransformPose>& output,bool callbacks,JointEvaluation& frame){
    _IKAborted=false;
    if(!_AvatarData||!_ControllerData||!_SkeletonData||output.empty())return true;
    const HumanBone chains[4][3]={{HumanBone::LeftUpperLeg,HumanBone::LeftLowerLeg,HumanBone::LeftFoot},{HumanBone::RightUpperLeg,HumanBone::RightLowerLeg,HumanBone::RightFoot},{HumanBone::LeftUpperArm,HumanBone::LeftLowerArm,HumanBone::LeftHand},{HumanBone::RightUpperArm,HumanBone::RightLowerArm,HumanBone::RightHand}};
    for(std::uint32_t layer=0;layer<_Layers.size();++layer){if(!_ControllerData->Layers[layer].IKPass)continue;
        if(callbacks&&!Owner().DispatchAnimatorIK(*this,layer)){_IKAborted=true;return true;}
        if(_Generation!=Owner().GetAnimationResources().GetCachedGeneration()){_IKAborted=true;return true;}
        bool active=_LookAt.Weight>0;
        for(const auto& goal:_IKGoals)active|=goal.PositionWeight>0||goal.RotationWeight>0;
        if(!active)continue;
        if(frame.Sample.empty())frame.Sample=output;
        // IK callbacks can replace the binding or the active animation. Borrow
        // immutable rig data only after dispatch, for this layer's solve.
        const auto* layout=Owner().GetAnimationResources().Layout(*_SkeletonData,*_AvatarData,_Error);
        if(!layout)return false;
        const auto& indices=layout->Nodes;
        if(_LookAt.Weight>0){
            const auto& reference=layout->ReferenceWorld;
            const auto axis=layout->Axes[unsigned(HumanBone::Hips)];
            const std::pair<HumanBone,float> roles[]={{HumanBone::Spine,_LookAt.BodyWeight},{HumanBone::Head,_LookAt.HeadWeight},{HumanBone::LeftEye,_LookAt.EyesWeight},{HumanBone::RightEye,_LookAt.EyesWeight}};
            for(const auto& role:roles){
                const int node=indices[unsigned(role.first)];
                if(node<0||role.second==0)continue;
                if(!JointSolver::Look(*_SkeletonData,output,frame,node,reference[node].Rotation,axis,
                                      _LookAt,role.second,_Error))return false;
            }
        }
        for(unsigned goal=0;goal<4;++goal){
            const auto& value=_IKGoals[goal];
            if(value.PositionWeight==0&&value.RotationWeight==0)continue;
            const auto& bones=chains[goal];
            if(!JointSolver::Limb(*_SkeletonData,output,frame,indices[unsigned(bones[0])],
                                  indices[unsigned(bones[1])],indices[unsigned(bones[2])],value,_Error))return false;
        }
    }
    return true;
}
}
