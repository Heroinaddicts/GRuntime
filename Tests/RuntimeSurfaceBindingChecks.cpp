#include "RuntimeSurfaceBinding.h"
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace GRuntime;
void Check(bool value,const std::string& message) {
    if(!value)throw std::runtime_error(message);
}
void Near(Vector3 actual,Vector3 expected,const std::string& message) {
    Check((actual-expected).Length()<=2.e-6f,message);
}
MeshRenderData Pack(const SurfaceMeshSnapshot& snapshot) {
    MeshRenderData m;
    m.VertexCount=std::uint32_t(snapshot.Positions.size());
    m.IndexCount=std::uint32_t(snapshot.Indices.size());
    m.VertexStride=32;m.PositionOffset=4;m.NormalOffset=16;
    m.IndexOffset=std::uint64_t(m.VertexCount)*m.VertexStride+8;
    m.Bytes.resize(m.IndexOffset+m.IndexCount*4);
    const auto store=[&](std::size_t offset,std::uint32_t word) {
        for(unsigned j=0;j<4;++j)m.Bytes[offset+j]=std::uint8_t(word>>(8*j));
    };
    for(std::size_t i=0;i<m.VertexCount;++i){
        const auto position=snapshot.Positions[i];
        const auto offset=i*m.VertexStride+m.PositionOffset;
        store(offset,std::bit_cast<std::uint32_t>(position.X));
        store(offset+4,std::bit_cast<std::uint32_t>(position.Y));
        store(offset+8,std::bit_cast<std::uint32_t>(position.Z));
    }
    for(std::size_t i=0;i<m.IndexCount;++i)store(m.IndexOffset+i*4,snapshot.Indices[i]);
    return m;
}
const SurfaceMeshSnapshot Source{
    {{0,0,0},{2,0,0},{0,2,0},{0,0,4},{2,0,4},{0,2,4}},
    {0,1,2,3,4,5,0,0,0,0,1,2}};
const SurfaceMeshSnapshot Target{
    {{.5f,.5f,.25f},{2.25f,0,.25f},{-.25f,1,.25f}},{0,1,2}};

void Geometry() {
    std::string error;
    std::shared_ptr<const SurfaceBindingData> data;
    const std::array weights{1.f,.5f,0.f};
    const std::array region{3u,2u,0u};
    const auto src=Pack(Source),dst=Pack(Target);
    Check(BuildSurfaceBinding(src,dst,{weights,region,{}},data,error),error);
    Check(ValidateSurfaceBinding(*data,error)&&ValidateSurfaceBinding(*data,src,dst,error)&&
          ValidateSurfaceBinding(*data,Source,Target,error)&&
          ValidateSurfaceBinding(*data,Source.Positions,Source.Indices,Target.Positions,Target.Indices,error),error);
    Check(data->Points.size()==3&&data->SourceVertexCount==6&&data->SourceIndexCount==12,"binding size");
    for(unsigned i=0;i<3;++i){
        Check(data->Points[i].Triangle==0,"unstable tie, degenerate face or region indexing");
        Check(data->Points[i].Weight==weights[i],"per-vertex mask");
    }
    const auto& p=data->Points[0];
    Near(p.Barycentric,{.5f,.25f,.25f},"face barycentrics");
    Near(p.Offset,{0,0,.25f},"normal distance");
    Near(data->Points[1].Barycentric,{0,1,0},"closest corner");
    Near(data->Points[1].Offset,{.25f,0,.25f},"corner offset lost");
    Near(data->Points[2].Barycentric,{.5f,0,.5f},"closest edge");
    Near(data->Points[2].Offset,{-.25f,0,.25f},"edge offset lost");

    SurfaceFrame rest;
    Check(MakeSurfaceFrame({},{2,0,0},{0,2,0},rest),"axis frame");
    SurfaceVertex own{{.7f,.6f,.25f},{0,0,1},{1,0,0,-1}},out;
    Check(EvaluateSurfacePoint(p,rest,{1,2,3},{1,2,1},{1,4,3},Target.Positions[0],own,out),"follow rotation");
    Near(out.Position,{1.25f,2.6f,2.3f},"target morph not carried by frame");
    Near(out.Normal,{1,0,0},"normal frame");
    Near({out.Tangent.X,out.Tangent.Y,out.Tangent.Z},{0,0,-1},"tangent frame");
    Check(out.Tangent.W==-1,"tangent sign changed");
    const auto once=out;
    for(unsigned i=0;i<1000;++i){
        Check(EvaluateSurfacePoint(p,rest,{1,2,3},{1,2,1},{1,4,3},Target.Positions[0],own,out),"repeat");
        Near(out.Position,once.Position,"accumulated prior output");
    }
    auto half=p;half.Weight=.5f;
    Check(EvaluateSurfacePoint(half,rest,{1,2,3},{1,2,1},{1,4,3},Target.Positions[0],own,out),"half weight");
    Near(out.Position,(own.Position+once.Position)*.5f,"partial movement");
    Check(std::abs(out.Normal.Length()-1)<1.e-6f&&std::abs(out.Normal.Dot({out.Tangent.X,out.Tangent.Y,out.Tangent.Z}))<1.e-6f,
          "mixed shading frame not orthonormal");
    Check(EvaluateSurfacePoint(half,rest,{}, {-2,0,0},{0,2,0},Target.Positions[0],own,out),"opposing directions");
    Near(out.Normal,own.Normal,"cancelled normal");
    Near({out.Tangent.X,out.Tangent.Y,out.Tangent.Z},{1,0,0},"cancelled tangent");
    Check(EvaluateSurfacePoint(p,rest,{2,2,2},{2,2,2},{2,2,2},Target.Positions[0],own,out),"collapse");
    Near(out.Position,{2.2f,2.1f,2.25f},"collapse did not follow animated anchor");
    Near(out.Normal,own.Normal,"collapse changed orientation");
    Check(EvaluateSurfacePoint(data->Points[2],rest,{2,2,2},{2,2,2},{2,2,2},Target.Positions[2],own,out),"zero mask");
    Near(out.Position,own.Position,"unmasked position affected");
    Check(!MakeSurfaceFrame({},{1,0,0},{1,1.e-8f,0},rest),"nearly collinear face");
    Check(MakeSurfaceFrame({},{1.e-12f,0,0},{0,1.e-12f,0},rest),"small valid face");
    Check(!EvaluateSurfacePoint(p,rest,{NAN,0,0},{},{},Target.Positions[0],own,out),"NaN treated as collapse");
    Check(!EvaluateSurfacePoint(p,{},{},{},{},Target.Positions[0],own,out),"invalid rest basis");
    Near(out.Position,own.Position,"failed evaluation changed result");

    const std::array high{1u};
    Check(BuildSurfaceBinding(Source,Target,{{},high,{}},data,error),error);
    Check(data->Points[0].Triangle==1&&data->Points[2].Weight==1,"restriction or default mask");
    Near(data->Points[0].Offset,{0,0,-3.75f},"signed region offset");
}

void NarrowTriangles() {
    // With AC differing only in X, |AB x AC| is |dx| * hypot(AB.y, AB.z).
    // Rounding both edges independently to unit extent reverses both decisions.
    SurfaceFrame boundary;
    Check(MakeSurfaceFrame({},{.91f,.74f,.59f},{.9100009f,.74f,.59f},boundary),
        "rejected narrow triangle above relative area limit");
    Check(!MakeSurfaceFrame({},{.91f,.70f,.49f},{.910001f,.70f,.49f},boundary),
        "accepted narrow triangle below relative area limit");
    const Vector3 b{.91f,.7f,.53f};
    const SurfaceVertex own{{.15f,.35f,.8f},{0,1,0},{1,0,0,1}};
    const auto pos=own.Position;
    const SurfaceMeshSnapshot target{{pos,pos+Vector3{.1f,0,0},pos+Vector3{0,.1f,0}},{0,1,2}};
    const auto turn=[](Vector3 v){return Vector3{v.Z,v.X,v.Y};};
    unsigned usable=0;
    double worst=0;
    for(unsigned i=1;i<500;++i){
        const auto c=b*.7f+Vector3{float(i)*1.e-7f,0,0};
        // Orthogonality alone misses an incorrect normal in the plane
        // perpendicular to AB. Compare with the actual, unscaled area.
        auto exact=Vector3d(b).Cross(Vector3d(c));
        const double ss=double(b.X)*b.X;
        SurfaceFrame frame;
        const bool valid=MakeSurfaceFrame({},b,c,frame);
        Check(valid==(exact.Dot(exact)>1.e-12*ss*ss),"scale-dependent thin face rejection");
        if(!valid)continue;
        ++usable;
        Check(exact.TryNormalize(exact),"invalid reference area");
        const double difference=(Vector3d(frame.Normal)-exact).Length();
        worst=std::max(worst,difference);
        Check(difference<1.e-6,"narrow normal lost direction at sample "+std::to_string(i));
        Check(std::abs(frame.Tangent.Dot(frame.Normal))<1.e-6f,"non-orthogonal frame on narrow triangle");
        for(const int power:{-110,110}){
            SurfaceFrame scaled;
            const float factor=std::ldexp(1.f,power);
            Check(MakeSurfaceFrame({},b*factor,c*factor,scaled),"narrow face rejected after rescaling");
            Near(scaled.Normal,frame.Normal,"changed normal after rescaling");
        }
        const SurfaceMeshSnapshot source{{{},b,c},{0,1,2}};
        std::shared_ptr<const SurfaceBindingData> data;
        std::string error;
        Check(BuildSurfaceBinding(source,target,{},data,error)&&ValidateSurfaceBinding(*data,source,target,error),error);
        const auto& point=data->Points.front();
        SurfaceVertex result;
        Check(EvaluateSurfacePoint(point,frame,{},b,c,pos,own,result),"unusable generated frame");
        Near(result.Position,pos,"narrow triangle rest position");
        Near(result.Normal,own.Normal,"narrow triangle rest normal");
        Check(EvaluateSurfacePoint(point,frame,{},turn(b),turn(c),pos,own,result),"failed moved thin triangle");
        Near(result.Position,turn(pos),"narrow triangle rotated position");
        Near(result.Normal,turn(own.Normal),"narrow triangle rotated normal");
    }
    Check(usable==490,"valid narrow triangles rejected");
    std::cout<<usable<<" narrow faces, maximum normal error "<<worst<<'\n';
}

void Invalid() {
    std::string error;
    auto src=Pack(Source),dst=Pack(Target);
    SurfaceMeshSnapshot snapshot;
    Check(CaptureSurfaceMesh(src,snapshot,error),error);
    std::uint64_t signature=0,other=0;
    Check(ComputeSurfaceSignature(src,signature,error)&&ComputeSurfaceSignature(snapshot,other,error)&&
          signature==other&&signature!=0,"snapshot signature mismatch");
    src.Bytes[0]^=127;snapshot.Positions[0].X=-0.f;
    Check(ComputeSurfaceSignature(src,other,error)&&signature==other&&
          ComputeSurfaceSignature(snapshot.Positions,snapshot.Indices,other,error)&&signature==other,
          "padding or signed zero changed signature");
    std::shared_ptr<const SurfaceBindingData> data;
    Check(BuildSurfaceBinding(src,dst,{},data,error),error);
    const auto saved=data;
    const std::array empty{2u},outOfRange{4u};
    const std::array duplicate{1u,1u};
    const std::array shortWeights{1.f,1.f};
    const auto reject=[&](SurfaceBuildOptions opts) {
        Check(!BuildSurfaceBinding(src,dst,opts,data,error)&&!error.empty()&&data==saved,"failed build replaced binding");
    };
    reject({{},empty,{}});reject({{},outOfRange,{}});reject({{},duplicate,{}});reject({shortWeights,{},{}});
    for(float value:{-1.f,1.001f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}){
        const std::array weights{1.f,value,0.f};reject({weights,{},{}});
    }
    auto broken=*saved;
    broken.Points[1].Triangle=4;
    Check(!ValidateSurfaceBinding(broken,error),"invalid triangle");
    broken=*saved;broken.Points[0].Barycentric.Y=.4f;
    Check(!ValidateSurfaceBinding(broken,error),"invalid barycentric sum");
    broken=*saved;broken.Points[0].Offset.Z+=1;
    Check(!ValidateSurfaceBinding(broken,src,dst,error),"mismatched rest offset");
    broken=*saved;broken.Points[0].Triangle=2;
    Check(!ValidateSurfaceBinding(broken,src,dst,error),"degenerate rest triangle");
    broken=*saved;broken.Points.back().Weight=NAN;
    Check(!ValidateSurfaceBinding(broken,error),"NaN weight");
    broken=*saved;broken.Points[0].Barycentric={1.1f,-.1f,0};
    Check(!ValidateSurfaceBinding(broken,error),"negative barycentric coordinate");
    broken=*saved;broken.Points.pop_back();
    Check(!ValidateSurfaceBinding(broken,src,dst,error),"missing point");
    broken=*saved;broken.SourceSignature=0;
    Check(!ValidateSurfaceBinding(broken,error),"missing source signature");
    auto changed=Target;
    std::swap(changed.Indices[0],changed.Indices[2]);
    Check(!ValidateSurfaceBinding(*saved,Source,changed,error),"target topology change");
    snapshot.Positions[4].X+=.01f;
    Check(!ValidateSurfaceBinding(*saved,snapshot,Target,error),"source rest change");
    snapshot=Source;
    std::swap(snapshot.Indices[0],snapshot.Indices[1]);
    Check(!ValidateSurfaceBinding(*saved,snapshot,Target,error),"source winding change");
    snapshot=Source;snapshot.Positions[0].Z=NAN;
    Check(!ComputeSurfaceSignature(snapshot,other,error)&&other==signature,"non-finite position mutated signature");
    src.Bytes.pop_back();
    Check(!CaptureSurfaceMesh(src,snapshot,error)&&std::isnan(snapshot.Positions[0].Z),"bad capture overwrote snapshot");
    src=Pack(Source);src.IndexOffset=UINT64_MAX-3;
    Check(!ComputeSurfaceSignature(src,other,error),"index offset overflow");
    src=Pack(Source);src.PositionOffset=UINT32_MAX-3;
    Check(!ComputeSurfaceSignature(src,other,error),"position offset overflow");
    src=Pack(Source);src.Bytes[src.IndexOffset]=42;
    Check(!ComputeSurfaceSignature(src,other,error),"index out of range");
}

// Independent Voronoi-region reference for a brute-force search.
Vector3d Reference(Vector3d p,Vector3d a,Vector3d b,Vector3d c) {
    const auto ab=b-a,ac=c-a;
    const double d1=ab.Dot(p-a),d2=ac.Dot(p-a);
    if(d1<=0&&d2<=0)return a;
    const double d3=ab.Dot(p-b),d4=ac.Dot(p-b);
    if(d3>=0&&d4<=d3)return b;
    const double vc=d1*d4-d3*d2;
    if(vc<=0&&d1>=0&&d3<=0)return a+ab*(d1/(d1-d3));
    const double d5=ab.Dot(p-c),d6=ac.Dot(p-c);
    if(d6>=0&&d5<=d6)return c;
    const double vb=d5*d2-d1*d6;
    if(vb<=0&&d2>=0&&d6<=0)return a+ac*(d2/(d2-d6));
    const double va=d3*d6-d5*d4;
    if(va<=0&&d4>=d3&&d5>=d6)return b+(c-b)*((d4-d3)/((d4-d3)+(d5-d6)));
    return a+(ab*vb+ac*vc)/(va+vb+vc);
}
void SearchAndCancellation() {
    SurfaceMeshSnapshot source,target;
    std::uint32_t seed=13;
    auto next=[&](){
        seed=seed*1664525u+1013904223u;
        return float(seed>>8)*(1.f/16777216.f)*12-6;
    };
    for(auto* mesh:{&source,&target}){
        const auto count=mesh==&source?771u:384u;
        for(unsigned i=0;i<count;++i){
            mesh->Positions.push_back({next(),next(),next()});
            mesh->Indices.push_back(i);
        }
    }
    std::shared_ptr<const SurfaceBindingData> data;
    std::string error;
    unsigned polls=0;
    SurfaceBuildOptions options;
    options.Cancelled=[&]{++polls;return false;};
    Check(BuildSurfaceBinding(source,target,options,data,error)&&ValidateSurfaceBinding(*data,source,target,error),error);
    double worst=0;
    for(std::size_t i=0;i<target.Positions.size();++i){
        const Vector3d p=target.Positions[i];
        double best=std::numeric_limits<double>::max();
        std::size_t nearest=0;
        for(std::size_t j=0;j<source.Positions.size();j+=3){
            const auto& v=source.Positions;
            const auto delta=Reference(p,v[j],v[j+1],v[j+2])-p;
            const auto distance=delta.Dot(delta);
            if(distance<best){best=distance;nearest=j/3;}
        }
        const auto& entry=data->Points[i];
        Check(entry.Triangle==nearest,"hierarchy disagreed with exhaustive search at vertex "+std::to_string(i));
        const auto& v=source.Positions;
        const auto a=v[3*nearest],b=v[3*nearest+1],c=v[3*nearest+2];
        SurfaceFrame frame;
        SurfaceVertex result;
        Check(MakeSurfaceFrame(a,b,c,frame)&&EvaluateSurfacePoint(entry,frame,a,b,c,target.Positions[i],
              {target.Positions[i],{0,0,1},{}},result),"unchanged surface");
        worst=std::max(worst,(Vector3d(result.Position)-p).Length());
    }
    Check(worst<5.e-6,"rest reconstruction drift");
    std::cout<<"384 nearest points matched exhaustive search over 257 faces, rest error "<<worst<<" m\n";
    const auto saved=data;
    Check(polls>10,"build did not poll for cancellation");
    for(const unsigned stop:{1u,polls/2,polls}){
        unsigned calls=0;
        options.Cancelled=[&]{return ++calls>=stop;};
        Check(!BuildSurfaceBinding(source,target,options,data,error)&&error.find("cancel")!=std::string::npos&&
              data==saved,"cancelled job published or changed output");
    }
}
} // namespace
int main(){
    try{Geometry();NarrowTriangles();Invalid();SearchAndCancellation();return 0;}
    catch(const std::exception& ex){std::cerr<<ex.what()<<'\n';return 1;}
}
