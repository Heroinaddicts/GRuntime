#include "Animation/JointSolver.h"
#include "Api/HumanoidValidation.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace GRuntime;
void Check(bool ok,const std::string& message){
    if(!ok)throw std::runtime_error(message);
}
Quaternion Rotate(Vector3 axis,float radians){
    axis.TryNormalize(axis);
    const auto v=axis*std::sin(.5f*radians);
    return {v.X,v.Y,v.Z,std::cos(.5f*radians)};
}
using Poses=std::vector<TransformPose>;
Mat4d World(const JointEvaluation& frame,const Poses& poses,std::size_t i){
    Mat4d w;
    for(std::size_t j=0;j<=i;++j)w=w*frame.Local(j,poses[j]);
    return w;
}
Vector3 Position(const Mat4d& m){return {float(m(0,3)),float(m(1,3)),float(m(2,3))};}
bool Equal(const Mat4d& a,const Mat4d& b){return std::equal(std::begin(a.Data),std::end(a.Data),std::begin(b.Data));}
struct Rig {
    SkeletonData Data;
    Poses Rest;
    Rig(){
        for(int i=0;i<4;++i){
            SkeletonNode n;
            n.Path="Arm/"+std::to_string(i);
            n.Parent=i-1;
            if(i>0)n.Transform.Position={i==1?.18f:(i==2?.63f:.46f),.03f,0};
            Data.Nodes.push_back(n);Rest.push_back(n.Transform);
        }
    }
};

void Mechanical(){
    Rig arm;
    auto sample=arm.Rest;
    sample[0].Scale={2,2,2};
    sample[1].Scale={1.5f,.5f,1};
    sample[2].Position.X+=.15f;
    sample[2].Rotation=Rotate({0,0,1},.46f);
    const auto original=sample;
    JointAdjustment parent,child;
    parent.Bone.Index=1;parent.ScaleMultiplier={2,3,.5f};
    child.Bone.Index=2;child.LengthMultiplier=1.6f;child.PositionOffset={.25f,.02f,0};
    child.RotationDelta=Rotate({1,0,0},.73f);child.CompensateParentScale=true;
    std::array edits{parent,child};
    JointEvaluation frame;std::string error;
    Check(JointSolver::Adjust(arm.Data,edits,sample,frame,error),error);
    const auto pos=original[2].Position+arm.Rest[2].Position*.6f+child.PositionOffset;
    const auto q=HumanMath::Product(original[2].Rotation,child.RotationDelta);
    const auto expected=RuntimeMath::ComposeTRSd(pos,q,{1,1,1});
    const auto actual=frame.Local(2,sample[2]);
    Check((actual.Translation()-expected.Translation()).Length()<1.e-6,"lost animated translation");
    const auto world=World(frame,sample,2);
    for(int c=0;c<3;++c){
        Check(std::abs(world(0,c)-3*expected(0,c))<1.e-6&&std::abs(world(1,c)-expected(1,c))<1.e-6&&
              std::abs(world(2,c)-2*expected(2,c))<1.e-6,"compensation removed animated or ancestor scale");
    }
    Check(std::abs(world(0,3)-(2*sample[1].Position.X+6*pos.X))<1.e-6,"compensation changed joint distance");
    Vector3d p;Quaternion r;Vector3 s;
    Check(!RuntimeMath::TryDecomposeTRS(actual,p,r,s),"fixture lost shear");
    for(auto invalid:{0.f,-1.f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}){
        auto bad=edits;bad[0].ScaleMultiplier.Y=invalid;
        Check(!JointSolver::Adjust(arm.Data,bad,sample,frame,error),"invalid multiplier accepted");
    }
    edits[0].RotationDelta={0,0,0,0};
    Check(!JointSolver::Adjust(arm.Data,edits,sample,frame,error),"zero delta accepted");
    edits[0].RotationDelta={};
    edits[0].ScaleMultiplier.X=std::numeric_limits<float>::max();
    Check(!JointSolver::Adjust(arm.Data,edits,sample,frame,error)&&
          frame.Diagnostics.back().Status==JointSolveStatus::NonFinite,"missing overflow diagnostic");
}

// Generate reachable goals by forward kinematics. The solver only receives
// the rest pose, the edits and the target position, never the generating angles.
void Reachability(){
    Rig rig;
    std::string error;
    for(int n=0;n<96;++n){
        const float angle=float(n)*.137f;
        std::array<JointAdjustment,4> edits;
        for(unsigned i=0;i<edits.size();++i){
            auto& edit=edits[i];
            edit.Bone.Index=i;
            edit.ScaleMultiplier={1+.37f*std::sin(angle+i),1+.28f*std::cos(angle-i),1.15f};
            edit.LengthMultiplier=1+.35f*std::cos(2*angle+i);
            edit.CompensateParentScale=i>0&&((n>>(i-1))&1);
            edit.RotationDelta=Rotate({1,2,-1},.4f*std::sin(angle-i));
        }
        auto desired=rig.Rest;
        desired[1].Rotation=Rotate({2,-1,1},1.2f*std::sin(angle));
        desired[2].Rotation=Rotate({-1,2,3},2.2f*std::cos(angle));
        JointEvaluation reference;
        Check(JointSolver::Adjust(rig.Data,edits,desired,reference,error),error);
        AnimatorIKGoal goal;
        goal.Position=Position(World(reference,desired,3));goal.PositionWeight=1;
        goal.Hint=Position(World(reference,desired,2));goal.HintWeight=(n%3)*.5f;
        JointEvaluation frame;
        auto poses=rig.Rest;
        Check(JointSolver::Adjust(rig.Data,edits,poses,frame,error),error);
        Check(JointSolver::Limb(rig.Data,poses,frame,1,2,3,goal,error),error);
        Check((Position(World(frame,poses,3))-goal.Position).Length()<.001f,"missed reachable sample "+std::to_string(n));
    }
}

void Human(){
    Rig rig;std::string error;
    std::array<JointAdjustment,4> edits;
    for(unsigned i=0;i<edits.size();++i)edits[i].Bone.Index=i;
    edits[0].ScaleMultiplier={1.2f,.7f,1.3f};
    edits[0].RotationDelta=Rotate({0,1,0},.32f);
    edits[1].ScaleMultiplier={1.6f,.8f,1.2f};
    edits[2].LengthMultiplier=1.17f;
    edits[2].ScaleMultiplier={.82f,1.3f,.95f};
    edits[2].CompensateParentScale=true;
    edits[3].LengthMultiplier=.87f;
    auto target=rig.Rest;
    target[1].Rotation=Rotate({0,0,1},.7f);
    target[2].Rotation=Rotate({0,1,1},-1.2f);
    JointEvaluation goalFrame;
    Check(JointSolver::Adjust(rig.Data,edits,target,goalFrame,error),error);
    AnimatorIKGoal goal;
    goal.Position=Position(World(goalFrame,target,3));goal.PositionWeight=1;
    goal.Hint=Position(World(goalFrame,target,2));goal.HintWeight=.7f;
    goal.Rotation=Rotate({1,2,-3},1.18f);goal.RotationWeight=1;
    Mat4d first;
    for(int iteration=0;iteration<10000;++iteration){
        auto poses=rig.Rest;
        JointEvaluation frame;
        Check(JointSolver::Adjust(rig.Data,edits,poses,frame,error),error);
        Check(JointSolver::Limb(rig.Data,poses,frame,1,2,3,goal,error),error);
        const auto w=World(frame,poses,3);
        const auto& report=frame.Diagnostics.at(0);
        const double residual=(w.Translation()-WorldPoint{goal.Position.X,goal.Position.Y,goal.Position.Z}).Length();
        Check(report.Iterations>0&&report.Iterations<=96,"affine chain bypassed bounded refinement");
        Check(report.Status==JointSolveStatus::Solved&&residual<.001&&std::abs(report.PositionResidual-residual)<1.e-10,
              "position residual "+std::to_string(residual));
        Quaternion rotation;
        Check(JointSolver::Orientation(w,rotation)&&report.RotationResidual<.0001&&
              (HumanMath::Rotate(rotation,{0,1,0})-HumanMath::Rotate(goal.Rotation,{0,1,0})).Length()<.0001f,
              "orientation residual");
        if(iteration==0){
            first=w;
            std::cout<<"Affine residual "<<residual<<" m, "<<report.RotationResidual<<" rad, "<<report.Iterations<<" iterations\n";
        }else Check(Equal(w,first),"joint matrix drift");
    }
    auto poses=rig.Rest;
    JointEvaluation frame;
    Check(JointSolver::Adjust(rig.Data,edits,poses,frame,error),error);
    AnimatorLookAt look;
    look.Position={-.8f,1.4f,1.2f};look.Weight=1;look.ClampWeight=0;
    Check(JointSolver::Look(rig.Data,poses,frame,2,{},{},look,1,error),error);
    const auto w=World(frame,poses,2);
    Vector3 expected=look.Position-Position(w);expected.TryNormalize(expected);
    Quaternion facing;
    Check(JointSolver::Orientation(w,facing)&&(HumanMath::Rotate(facing,{0,0,1})-expected).Length()<.0001f,
          "affine LookAt");
    goal.Position={50,12,20};
    Check(JointSolver::Limb(rig.Data,poses,frame,1,2,3,goal,error),error);
    Check(frame.Diagnostics.back().Status==JointSolveStatus::Unreachable&&frame.Diagnostics.back().PositionResidual>40&&
          RuntimeMath::IsFinite(World(frame,poses,3)),"unreachable diagnostic");
    poses=rig.Rest;frame={};
    goal.Position={.03f,.57f,.23f};
    Check(JointSolver::Limb(rig.Data,poses,frame,1,2,3,goal,error),error);
    Check(frame.Diagnostics.back().Iterations==0&&(Position(World(frame,poses,3))-goal.Position).Length()<.001f,
          "similarity chain did not use exact two-bone solve");
    poses[1].Scale.X=0;
    Check(!JointSolver::Limb(rig.Data,poses,frame,1,2,3,goal,error)&&
          frame.Diagnostics.back().Status==JointSolveStatus::Singular,"singular chain");
    poses=rig.Rest;poses[2].Position={};
    Check(!JointSolver::Limb(rig.Data,poses,frame,1,2,3,goal,error)&&
          frame.Diagnostics.back().Status==JointSolveStatus::Degenerate,"zero-length chain");
    poses=rig.Rest;poses[1].Rotation.X=std::numeric_limits<float>::infinity();
    Check(!JointSolver::Limb(rig.Data,poses,frame,1,2,3,goal,error)&&
          frame.Diagnostics.back().Status==JointSolveStatus::NonFinite,"non-finite chain");
}
} // namespace
int main(){
    try{Mechanical();Reachability();Human();std::cout<<"Joint matrices identical for 10000 evaluations\n";return 0;}
    catch(const std::exception& ex){std::cerr<<ex.what()<<'\n';return 1;}
}
