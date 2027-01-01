#include "Components/MorphDriverEvaluation.h"
#include <iostream>
#include <stdexcept>

namespace {
using namespace GRuntime;
void Check(bool ok,const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
MorphDriverInput Constant(float x) {return {MorphDriverSource::Constant,0,x};}
void Math() {
    using Op=MorphDriverOp;
    MorphDriverSet set;
    set.Parameters={{3,0}};
    auto& d=set.Drivers.emplace_back();
    d.Output=5;
    d.Input={MorphDriverSource::Parameter,3};
    d.Steps={{Op::Add,Constant(.25f)},{Op::Subtract,Constant(.5f)},{Op::Multiply,Constant(4)},
             {Op::Divide,Constant(2)},{Op::Min,Constant(1)},{Op::Max,Constant(-1)}};
    std::string error;
    double x=0;
    auto read=[&](const MorphDriverInput& input,double& out) {
        out=x;return input.Source==MorphDriverSource::Parameter && input.ID==3;
    };
    auto check=[&](double input,float expected) {
        x=input;
        Check(ValidateMorphDriverSet(set,error),error);
        float value=0;
        Check(EvaluateMorphDriver(d,read,value,error),error);
        Check(value==expected,"Expected "+std::to_string(expected)+", got "+std::to_string(value));
    };
    check(-1,-1);check(2,1);check(.5,.5f);
    d.Steps={{Op::Clamp,{},-.5f,.5f},{Op::Remap,{},-1,1,2,-2}};
    check(-2,1);check(.125,-.25f);check(2,-1);
    d.Steps.erase(d.Steps.begin());
    check(-2,2);check(2,-2);
    d.Steps={{Op::Curve}};
    d.Steps.front().Curve={{-2,4},{0,1},{.5f,2}};
    check(-3,4);check(-1,2.5f);check(0,1);check(.25,1.5f);check(3,2);
    auto reject=[&](const MorphDriverSet& invalid) {
        Check(!ValidateMorphDriverSet(invalid,error)&&!error.empty(),"Accepted invalid driver set");
    };
    auto bad=set;
    bad.Drivers.front().Steps.front().Curve[1].X=-2;reject(bad);
    bad=set;bad.Drivers.front().Steps.front().Curve[0].Y=NAN;reject(bad);
    bad=set;bad.Drivers.front().Steps.front().Curve.resize(1);reject(bad);
    bad=set;bad.Drivers.push_back(d);reject(bad);
    bad=set;bad.Parameters.push_back({3,1});reject(bad);
    bad=set;bad.Parameters.front().DefaultValue=INFINITY;reject(bad);
    bad=set;bad.Parameters.clear();reject(bad);
    d.Steps={{Op::Divide,Constant(0)}};reject(set);
    d.Steps={{Op::Clamp,{},2,1}};reject(set);
    d.Steps={{Op::Remap,{},1,1}};reject(set);
    d.Steps={{static_cast<Op>(255)}};reject(set);
    d.Steps={{Op::Multiply,Constant(2)}};
    for (double invalid : {double(NAN),double(INFINITY),double((std::numeric_limits<float>::max)())}) {
        x=invalid;
        float sentinel=17;
        Check(!EvaluateMorphDriver(d,read,sentinel,error)&&!error.empty()&&sentinel==17,"Accepted overflow");
    }
    d.Input={MorphDriverSource::Channel,5};reject(set);
    d.Input={MorphDriverSource::Channel,4};
    d.Steps={{Op::Add,{MorphDriverSource::Channel,6}}};
    set.Drivers.push_back({6,Constant(1)});reject(set); // a later output, even without a cycle
    set.Drivers.back().Input={MorphDriverSource::Channel,5};reject(set);
    set.Drivers.resize(1);
    set.Drivers.front().Input={MorphDriverSource::JointDistance,0,0,"a","b"};reject(set);
    set.AnimatorObjectID=9;
    Check(ValidateMorphDriverSet(set,error),error);
    set.Drivers.front().Input.OtherBone.clear();reject(set);
    set.Drivers.front().Input.Source=static_cast<MorphDriverSource>(255);reject(set);
    set.Drivers.clear();reject(set);
    Check(ValidateMorphDriverSet({},error)&&error.empty(),"Explicit clear failed");
}
}
int main() {
    try {Math();std::cout<<"Morph driver math checks passed\n";return 0;}
    catch (const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
