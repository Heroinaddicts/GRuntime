#include <RuntimeMaterialOverrides.h>
#include <RuntimeRenderChanges.h>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace GRuntime;
namespace {
void Check(bool ok, const char* what) {
    if (!ok) { std::cerr << what << '\n'; std::exit(1); }
}
bool Near(float a,float b) {return std::abs(a-b)<1e-7f;}
}
int main() {
    MorphChannel shape{73,"Fold",-1,1,.25f,{
        {-1,{{0,{-.004f,0,0},{},{}}}},
        { .5f,{{0,{.002f,0,0},{0,.1f,0},{}},{3,{.002f,0,0},{},{}}}},
        { 1,{{0,{.010f,0,0},{0,.3f,0},{}},{1,{0,0,.008f},{},{}},{3,{.010f,0,0},{},{}}}}
    }};
    const auto sample=[&](float w,std::uint32_t v){return SampleMorphDelta(shape,ResolveMorphSegment(shape,w),v);};
    Check(Near(sample(.75f,0).Position.X,.006f)&&Near(sample(.75f,3).Position.X,.006f),"split vertices");
    Check(Near(sample(.75f,0).Normal.Y,.2f)&&Near(sample(.75f,1).Position.Z,.004f),"sparse interpolation");
    Check(Near(sample(.25f,0).Position.X,.001f)&&Near(sample(-.5f,0).Position.X,-.002f),"implicit rest shape");
    Check(sample(0,0).Position.Length()==0 && sample(.75f,2).Position.Length()==0,"rest and untouched vertices");
    Check(Near(sample(-4,0).Position.X,-.004f)&&Near(sample(4,0).Position.X,.010f),"declared range");
    shape.MaxWeight=0; shape.DefaultWeight=0; shape.Targets.resize(1);
    Check(Near(sample(-.25f,0).Position.X,-.001f)&&sample(.5f,0).Position.X==0,"negative only");
    shape.MaxWeight=1.5f;
    Check(!IsValidMorphEvaluation(shape),"clamped channel must cover its range");
    shape.Mode=MorphEvaluationMode::LinearExtrapolation;
    Check(IsValidMorphEvaluation(shape)&&Near(sample(2,0).Position.X,.006f),"reverse a negative-only target");
    shape.Targets={{1,{{0,{.010f,0,0},{0,.2f,0},{0,0,.1f}}}}};
    Check(Near(sample(-.5f,0).Position.X,-.005f)&&Near(sample(-.5f,0).Normal.Y,-.1f)&&
          Near(sample(3,0).Tangent.Z,.15f),"reverse and extend a single positive target");
    shape.Targets.insert(shape.Targets.begin(),{.5f,{{0,{.002f,0,0},{},{}},{2,{.2f,0,0},{},{}}}});
    Check(Near(sample(-1,0).Position.X,-.004f)&&Near(sample(1.5f,0).Position.X,.018f)&&
          Near(sample(1.5f,2).Position.X,-.2f),"outer segments include rest and signed sparse coefficients");
    shape.Targets={{-.75f,{{0,{.001f,0,0},{},{}}}},{-.25f,{{0,{.009f,0,0},{},{}}}},
                   {1,{{0,{.004f,0,0},{},{}}}}};
    Check(Near(sample(-1,0).Position.X,-.003f)&&Near(sample(.5f,0).Position.X,.002f)&&
          Near(sample(1.5f,0).Position.X,.006f),"implicit zero between negative and positive endpoints");
    Check(sample(NAN,0).Position.Length()==0&&sample(INFINITY,0).Position.Length()==0,"invalid input");
    shape.Mode=static_cast<MorphEvaluationMode>(17);
    Check(!IsValidMorphEvaluation(shape),"unknown evaluation mode");
    shape.Mode=MorphEvaluationMode::LinearExtrapolation;
    shape.Targets={{std::numeric_limits<float>::min(),{}}};
    shape.MaxWeight=10;
    Check(!IsValidMorphEvaluation(shape),"unrepresentable outer coefficient");
    shape.Targets={{1,{{0,{0,0,0},{0,std::numeric_limits<float>::max(),0},{}}}}};
    Check(!IsValidMorphEvaluation(shape),"unrepresentable extrapolated normal");
    // Clamped channels keep the original float operations, including the
    // rounded subtraction before interpolation. This sample differs by 1 ULP
    // when the whole calculation is accidentally promoted to double.
    MorphChannel ordinary{83,"Crease",0,.93f,0,{{.3f,{}},{.93f,{}}}};
    const float t=(.49f-.3f)/(.93f-.3f);
    const auto middle=ResolveMorphSegment(ordinary,.49f);
    Check(middle.FirstFactor==1.f-t && middle.SecondFactor==t,"default interpolation changed");
    ordinary.Mode=MorphEvaluationMode::LinearExtrapolation;
    Check(ResolveMorphSegment(ordinary,.49f).FirstFactor==middle.FirstFactor,"interior mode changed");
    MaterialRenderData a,b;
    a.ShadingModel=b.ShadingModel=MaterialShadingModel::Lit;
    const MaterialOverride writes[]={{0,"BaseColor",Color{1,0,0,1}},{1,"Roughness",.25f}};
    std::string error;
    Check(ApplyMaterialValues(a,0,writes,error)&&ApplyMaterialValues(b,1,writes,error),"slot filtering");
    Check(a.BaseColor.G==0 && b.BaseColor.G==1 && a.Roughness==.5f && b.Roughness==.25f,"independent slots");
    const MaterialOverride invalid[]={{0,"DoubleSided",.5f}};
    Check(!ApplyMaterialValues(a,0,invalid,error)&&!error.empty(),"pipeline state exposed");
    Check(!IsValidMaterialValue(Vector3{0,NAN,0}),"NaN accepted");
    std::cout << "Morph data, seams, sparse deltas and typed material slots passed\n";
}
