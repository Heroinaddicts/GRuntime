#include "JointSolver.h"
#include "Api/HumanoidValidation.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace GRuntime::JointSolver {
namespace {
using V = Vector3d;
using HumanMath::Product;
using HumanMath::Inverse;
constexpr double PositionTolerance = 1.e-5;
constexpr double OrientationTolerance = 1.e-4;
Vector3 NarrowUnit(V v) { return {float(v.X), float(v.Y), float(v.Z)}; }
V Column(const Mat4d& m, int c) { return {m(0,c),m(1,c),m(2,c)}; }
V Point(const Mat4d& m) { return Column(m,3); }

Quaternion Blend(Quaternion a, Quaternion b, double t) {
    double dot = double(a.X)*b.X + double(a.Y)*b.Y + double(a.Z)*b.Z + double(a.W)*b.W;
    if (dot < 0) { b = {-b.X,-b.Y,-b.Z,-b.W}; dot = -dot; }
    double left = 1-t, right = t;
    if (dot < .9995) {
        const auto angle=std::acos(dot), denominator=std::sin(angle);
        left=std::sin(left*angle)/denominator;
        right=std::sin(right*angle)/denominator;
    }
    Quaternion q{float(left*a.X+right*b.X),float(left*a.Y+right*b.Y),
                 float(left*a.Z+right*b.Z),float(left*a.W+right*b.W)};
    q.TryNormalize(q);
    return q;
}

Quaternion Turn(V radians) {
    const auto angle=radians.Length();
    if (!angle) return {};
    const auto axis=radians*(std::sin(.5*angle)/angle);
    return {float(axis.X),float(axis.Y),float(axis.Z),float(std::cos(.5*angle))};
}
double Angle(Quaternion delta) {
    return 2*std::atan2(std::hypot(double(delta.X),delta.Y,delta.Z),std::abs(delta.W));
}
Quaternion Between(V a,V b) {
    // Near antiparallel, rounding 1+dot to zero introduces millimetres of
    // error on a one-metre link. Retain the cross product's full angle.
    const auto cross=a.Cross(b);
    V axis;
    if(cross.TryNormalize(axis))return Turn(axis*std::atan2(cross.Length(),a.Dot(b)));
    return HumanMath::Between(NarrowUnit(a),NarrowUnit(b));
}

// Only the chain from the skeleton root to the effector is needed. Skeleton
// array order need not be topological and twist bones may lie between roles.
struct Chain {
    const SkeletonData& Skeleton;
    std::vector<TransformPose>& Poses;
    JointEvaluation& Evaluation;
    std::string& Error;
    JointSolveDiagnostic& Report;
    std::vector<int> Order;
    std::vector<Mat4d> World;
    bool Similarity = true;

    bool Fail(JointSolveStatus reason, const char* detail) {
        Report.Status=reason;
        Error=Report.Path+": "+detail;
        return false;
    }
    bool Build(int tip) {
        if (tip<0 || tip>=int(Poses.size()) || Poses.size()!=Skeleton.Nodes.size())
            return Fail(JointSolveStatus::Degenerate,"missing IK target");
        Report.Path=Skeleton.Nodes[tip].Path;
        for (int i=tip;i!=-1;i=Skeleton.Nodes[i].Parent) {
            if (i<0 || i>=int(Poses.size()) || Order.size()>=Poses.size())
                return Fail(JointSolveStatus::Degenerate,"invalid IK chain");
            Order.push_back(i);
            const auto s=Poses[i].Scale;
            Quaternion unit;
            if (!HumanMath::Finite(s) || !HumanMath::Finite(Poses[i].Position) || !Poses[i].Rotation.TryNormalize(unit))
                return Fail(JointSolveStatus::NonFinite,"non-finite IK input");
            if (s.X<=0 || s.Y<=0 || s.Z<=0)
                return Fail(JointSolveStatus::Singular,"IK requires positive non-singular scale");
            Similarity &= s.X==s.Y && s.Y==s.Z;
            if (!Evaluation.ParentScale.empty()) {
                const auto v=Evaluation.ParentScale[i];
                Similarity &= v.X==v.Y && v.Y==v.Z;
            }
        }
        std::reverse(Order.begin(),Order.end());
        World.resize(Order.size());
        return Forward(0);
    }
    bool Forward(std::size_t from) {
        for (auto i=from;i<Order.size();++i) {
            const auto j=Order[i];
            const auto local=Evaluation.Local(j,Poses[j]);
            World[i]=i ? World[i-1]*local : local;
            if (!RuntimeMath::IsFinite(World[i]))
                return Fail(JointSolveStatus::NonFinite,"IK forward transform overflow");
        }
        return true;
    }
    // B is the linear map immediately before this local rotation. The
    // rotation centre itself is translated using the uncorrected parent.
    Mat4d Prefix(std::size_t i) const {
        auto b=i ? World[i-1] : Mat4d{};
        b(0,3)=b(1,3)=b(2,3)=0;
        if (!Evaluation.ParentScale.empty()) {
            const auto d=Evaluation.ParentScale[Order[i]];
            for (int r=0;r<3;++r) {
                b(r,0)/=d.X; b(r,1)/=d.Y; b(r,2)/=d.Z;
            }
        }
        return b;
    }
    bool Invert(const Mat4d& m,Mat4d& out) {
        return RuntimeMath::TryInverseAffine(m,out) || Fail(JointSolveStatus::Singular,"singular IK transform");
    }
    bool Align(std::size_t at,std::size_t child,V desired) {
        Mat4d inverse;
        if (!Invert(Prefix(at),inverse)) return false;
        V a,b;
        if (!inverse.TransformVector(Point(World[child])-Point(World[at])).TryNormalize(a) ||
            !inverse.TransformVector(desired-Point(World[at])).TryNormalize(b))
            return Fail(JointSolveStatus::Degenerate,"zero-length IK segment");
        auto& q=Poses[Order[at]].Rotation;
        q=Product(Between(a,b),q);
        return Forward(at);
    }
    bool Orient(Quaternion target) {
        // With positive scales, QR(B^-1 Q) gives the local rotation whose
        // transformed orthogonal frame is Q, even in the presence of shear.
        const auto tip=Order.size()-1;
        Mat4d inverse;
        if (!Invert(Prefix(tip),inverse)) return false;
        Quaternion local,actual;
        if (!Orientation(inverse*RuntimeMath::ComposeTRSd({},target,{1,1,1}),local))
            return Fail(JointSolveStatus::Singular,"singular IK rotation basis");
        Poses[Order.back()].Rotation=local;
        if (!Forward(tip)) return false;
        if (!Orientation(World.back(),actual)) return Fail(JointSolveStatus::Singular,"singular IK orientation");
        Report.RotationResidual=Angle(Product(Inverse(actual),target));
        if (Report.RotationResidual>OrientationTolerance) Report.Status=JointSolveStatus::Unreachable;
        return true;
    }
};

bool Refine(Chain& chain, std::size_t upper, std::size_t lower, V goal) {
    auto& a=chain.Poses[chain.Order[upper]].Rotation;
    auto& b=chain.Poses[chain.Order[lower]].Rotation;
    constexpr V axes[]{{1,0,0},{0,1,0},{0,0,1}};
    double damping=.01;
    for (unsigned iteration=0;iteration<32;++iteration) {
        const V tip=Point(chain.World.back()), error=goal-tip;
        const double distance=error.Length();
        if (distance<PositionTolerance) break;
        ++chain.Report.Iterations;
        // d(tip)/d(theta) = B (axis x (B^-1 (tip - joint))).
        // Solve J^T (J J^T + lambda^2 I)^-1 e for six local increments.
        std::array<V,6> jacobian;
        unsigned k=0;
        for (auto joint:{upper,lower}) {
            const auto basis=chain.Prefix(joint);
            Mat4d inverse;
            if (!chain.Invert(basis,inverse)) return false;
            const V offset=inverse.TransformVector(tip-Point(chain.World[joint]));
            for (auto axis:axes) jacobian[k++]=basis.TransformVector(axis.Cross(offset));
        }
        V columns[3]{};
        for (auto j:jacobian) {
            columns[0]=columns[0]+j*j.X;
            columns[1]=columns[1]+j*j.Y;
            columns[2]=columns[2]+j*j.Z;
        }
        Mat4d gram;
        const auto norm=std::max({columns[0].X,columns[1].Y,columns[2].Z});
        if (!std::isfinite(norm)) return chain.Fail(JointSolveStatus::NonFinite,"IK Jacobian overflow");
        if (norm==0) break;
        for (int i=0;i<3;++i) {
            gram(0,i)=columns[i].X; gram(1,i)=columns[i].Y; gram(2,i)=columns[i].Z;
            gram(i,i)+=norm*damping*damping;
        }
        Mat4d inv;
        if (!chain.Invert(gram,inv)) return false;
        const auto rhs=inv.TransformVector(error);
        V da{jacobian[0].Dot(rhs),jacobian[1].Dot(rhs),jacobian[2].Dot(rhs)};
        V db{jacobian[3].Dot(rhs),jacobian[4].Dot(rhs),jacobian[5].Dot(rhs)};
        const auto angleA=da.Length(),angleB=db.Length();
        if (!std::isfinite(angleA)||!std::isfinite(angleB))
            return chain.Fail(JointSolveStatus::NonFinite,"non-finite IK update");
        const auto amount=std::max(angleA,angleB);
        if (amount<1.e-8) break;
        const auto oldA=a,oldB=b;
        double step=std::min(1.,.45/amount);
        bool improved=false;
        for (unsigned trial=0;trial<6;++trial,step*=.5) {
            a=Product(Turn(da*step),oldA); b=Product(Turn(db*step),oldB);
            if (!chain.Forward(upper)) return false;
            if ((goal-Point(chain.World.back())).Length()<distance) { improved=true; break; }
        }
        if (improved) damping=std::max(.001,damping*.5);
        else {
            a=oldA; b=oldB;
            if (!chain.Forward(upper)) return false;
            if (damping>=1.) break;
            damping*=4;
        }
    }
    return true;
}
} // namespace

bool Orientation(const Mat4d& matrix,Quaternion& result) {
    V x,y,z;
    if (!Column(matrix,0).TryNormalize(x)) return false;
    const auto second=Column(matrix,1);
    if (!(second-x*x.Dot(second)).TryNormalize(y) || !x.Cross(y).TryNormalize(z) ||
        !(z.Dot(Column(matrix,2))>0)) return false;
    result=HumanMath::Basis(NarrowUnit(x),NarrowUnit(y),NarrowUnit(z));
    return result.TryNormalize(result);
}

bool Adjust(const SkeletonData& skeleton,std::span<const JointAdjustment> edits,
            std::vector<TransformPose>& poses,JointEvaluation& frame,std::string& error) {
    if (edits.empty()) return true;
    if (poses.size()!=skeleton.Nodes.size()) {error="Joint sample size mismatch";return false;}
    // The Animator has validated the instance and canonicalized the order.
    for (const auto& edit:edits) {
        const auto i=edit.Bone.Index;
        if (i>=poses.size()) { error="StaleHandle: joint index out of range";return false; }
        const auto& bone=skeleton.Nodes[i];
        auto& pose=poses[i];
        Quaternion delta,unit;
        const auto s=edit.ScaleMultiplier;
        if (!HumanMath::Finite(edit.PositionOffset)||!HumanMath::Finite(s)||s.X<=0||s.Y<=0||s.Z<=0||
            !std::isfinite(edit.LengthMultiplier)||edit.LengthMultiplier<=0||!edit.RotationDelta.TryNormalize(delta)||
            !pose.Rotation.TryNormalize(unit)) {
            error=bone.Path+": invalid joint offset, rotation or multiplier";return false;
        }
        const auto position=V(pose.Position)+V(bone.Transform.Position)*(double(edit.LengthMultiplier)-1.)+V(edit.PositionOffset);
        const auto scale=HumanMath::Multiply(pose.Scale,s);
        if (!RuntimeMath::TryNarrow(position,pose.Position) || !HumanMath::Finite(scale)) {
            frame.Diagnostics.push_back({bone.Path,JointSolveStatus::NonFinite});
            error=bone.Path+": adjusted transform overflow";return false;
        }
        if (scale.X==0 || scale.Y==0 || scale.Z==0) {
            frame.Diagnostics.push_back({bone.Path,JointSolveStatus::Singular});
            error=bone.Path+": singular adjusted transform";return false;
        }
        pose.Scale=scale;
        // Translation/scale-only edits must not introduce an extra round of
        // float-normalization in a sampled orientation.
        if(delta.X!=0 || delta.Y!=0 || delta.Z!=0)pose.Rotation=Product(unit,delta);
        if (!edit.CompensateParentScale) continue;
        if (bone.Parent<0) { error=bone.Path+": compensation requires a parent bone";return false; }
        const auto p=std::uint32_t(bone.Parent);
        auto parent=std::lower_bound(edits.begin(),edits.end(),p,[](const auto& a,auto index){return a.Bone.Index<index;});
        if (parent!=edits.end() && parent->Bone.Index==p) {
            if (frame.ParentScale.empty()) frame.ParentScale.resize(poses.size(),{1,1,1});
            frame.ParentScale[i]=parent->ScaleMultiplier;
        }
    }
    return true;
}

bool Limb(const SkeletonData& skeleton,std::vector<TransformPose>& poses,JointEvaluation& frame,
          int upper,int lower,int end,const AnimatorIKGoal& goal,std::string& error) {
    auto& report=frame.Diagnostics.emplace_back();
    Chain chain{skeleton,poses,frame,error,report,{},{}};
    if (!chain.Build(end)) return false;
    const auto& order=chain.Order;
    const auto first=std::find(order.begin(),order.end(),upper);
    const auto second=std::find(first,order.end(),lower);
    if (second==order.end()||first==second||lower==end)
        return chain.Fail(JointSolveStatus::Degenerate,"invalid IK role ancestry");
    const auto i=std::size_t(first-order.begin()),j=std::size_t(second-order.begin());
    const auto root=Point(chain.World[i]),mid=Point(chain.World[j]),tip=Point(chain.World.back());
    const auto a=(mid-root).Length(),b=(tip-mid).Length();
    if (!std::isfinite(a)||!std::isfinite(b))return chain.Fail(JointSolveStatus::NonFinite,"IK segment overflow");
    if (std::min(a,b)<1.e-6) return chain.Fail(JointSolveStatus::Degenerate,"zero-length IK segment");
    if (goal.PositionWeight>0) {
        const auto target=tip+(V(goal.Position)-tip)*goal.PositionWeight;
        V direction;
        if (!(target-root).TryNormalize(direction) && !(tip-root).TryNormalize(direction)) direction={0,1,0};
        const auto project=[&](V v){return v-direction*v.Dot(direction);};
        V bend,hint;
        if (!project(mid-root).TryNormalize(bend))
            direction.Cross(std::abs(direction.X)<.8 ? V{1,0,0} : V{0,1,0}).TryNormalize(bend);
        if (goal.HintWeight>0 && project(V(goal.Hint)-root).TryNormalize(hint)) {
            if (!(bend*(1-goal.HintWeight)+hint*goal.HintWeight).TryNormalize(bend)) bend=hint;
        }
        // Exact two-link solution for similarity transforms. With affine
        // ancestors this is a bend-aware starting point, never a reach limit.
        const double distance=std::clamp((target-root).Length(),std::abs(a-b),a+b);
        const double along=distance ? ((a-b)*(a+b)+distance*distance)/(2*distance) : 0.;
        const double height=std::sqrt(std::max(0.,a*a-along*along));
        const auto originalA=poses[upper].Rotation,originalB=poses[lower].Rotation;
        auto bestA=originalA,bestB=originalB;
        double best=(target-tip).Length();
        for (unsigned attempt=0;attempt<(chain.Similarity?1u:3u);++attempt) {
            if (attempt) {
                poses[upper].Rotation=originalA; poses[lower].Rotation=originalB;
                if (!chain.Forward(i)) return false;
            }
            if (attempt!=1) {
                // A straight seed has no first-order radial derivative. Try
                // a second, non-collinear plane if the first solve stalls.
                const auto offset=attempt==0 ? direction*along+bend*height :
                    (direction+direction.Cross(bend))*(a*std::sqrt(.5));
                if (!chain.Align(i,j,root+offset)) return false;
                auto aim=root+direction*distance;
                if ((aim-Point(chain.World[j])).Length()<1.e-10) aim=aim+bend*b;
                if (!chain.Align(j,order.size()-1,aim)) return false;
            }
            if (!chain.Similarity && !Refine(chain,i,j,target)) return false;
            const auto residual=(target-Point(chain.World.back())).Length();
            if (!std::isfinite(residual)) return chain.Fail(JointSolveStatus::NonFinite,"IK residual overflow");
            if (residual<best || (attempt==0 && residual<PositionTolerance)) {
                best=residual; bestA=poses[upper].Rotation; bestB=poses[lower].Rotation;
            }
            if (best<PositionTolerance) break;
        }
        poses[upper].Rotation=bestA; poses[lower].Rotation=bestB;
        if (!chain.Forward(i)) return false;
        report.PositionResidual=best;
        if (best>PositionTolerance) report.Status=JointSolveStatus::Unreachable;
    }
    if (goal.RotationWeight>0) {
        Quaternion current;
        if (!Orientation(chain.World.back(),current)) return chain.Fail(JointSolveStatus::Singular,"invalid IK basis");
        return chain.Orient(Blend(current,goal.Rotation,goal.RotationWeight));
    }
    return true;
}

bool Look(const SkeletonData& skeleton,std::vector<TransformPose>& poses,JointEvaluation& frame,
          int node,Quaternion reference,Quaternion axis,const AnimatorLookAt& look,float weight,std::string& error) {
    auto& report=frame.Diagnostics.emplace_back();
    Chain chain{skeleton,poses,frame,error,report,{},{}};
    if (!chain.Build(node)) return false;
    Quaternion current;
    if (!Orientation(chain.World.back(),current)) return chain.Fail(JointSolveStatus::Singular,"invalid LookAt basis");
    V direction;
    if (!(V(look.Position)-Point(chain.World.back())).TryNormalize(direction))
        return chain.Fail(JointSolveStatus::Degenerate,"LookAt target coincides with joint");
    const auto forward=HumanMath::Rotate(Product(Product(current,Inverse(reference)),axis),{0,0,1});
    const auto delta=Between(V(forward),direction);
    const auto angle=Angle(delta),limit=(1.-look.ClampWeight)*std::acos(-1.);
    const auto blend=look.Weight*weight*(angle>limit?limit/angle:1.);
    return chain.Orient(Product(Blend({},delta,blend),current));
}
} // namespace GRuntime::JointSolver
