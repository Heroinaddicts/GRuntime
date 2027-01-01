#pragma once
#include "RuntimeSurfaceData.h"
#include "RuntimeResourceApi.h"
#include "Math/WorldMath.h"
#include "Math/Vector4.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <utility>

namespace GRuntime {
// All inputs are borrowed only during a call. For worker jobs keep the
// snapshot and any option arrays alive and immutable until the job returns.
struct SurfaceMeshSnapshot {
    std::vector<Vector3> Positions;
    std::vector<std::uint32_t> Indices;
};
struct SurfaceBuildOptions {
    std::span<const float> Weights; // empty = 1, otherwise one per target vertex
    std::span<const std::uint32_t> SourceTriangles; // empty = all, no duplicates
    std::function<bool()> Cancelled; // synchronous poll, true requests cancellation
};
struct SurfaceFrame { Vector3 Tangent, Bitangent, Normal; };
struct SurfaceVertex { Vector3 Position, Normal; Vector4 Tangent; };

namespace SurfaceDetail {
inline bool Finite(Vector3 v) {
    return std::isfinite(v.X)&&std::isfinite(v.Y)&&std::isfinite(v.Z);
}
inline bool Valid(const SurfacePoint& p) {
    const auto v=p.Barycentric;
    return p.Weight>=0 && p.Weight<=1 && Finite(p.Offset) &&
           v.X>=0 && v.X<=1 && v.Y>=0 && v.Y<=1 && v.Z>=0 && v.Z<=1 &&
           std::abs(double(v.X)+v.Y+v.Z-1.)<=2.e-6;
}
inline bool Valid(const SurfaceFrame& frame) {
    const auto t=frame.Tangent,n=frame.Normal;
    const auto difference=n.Cross(t)-frame.Bitangent;
    return std::abs(t.Dot(t)-1)<=1.e-5f&&std::abs(n.Dot(n)-1)<=1.e-5f&&
           std::abs(n.Dot(t))<=1.e-5f&&difference.Dot(difference)<=1.e-10f;
}
inline Vector3 Local(const SurfaceFrame& frame,Vector3 v) {
    return {frame.Tangent.Dot(v),frame.Bitangent.Dot(v),frame.Normal.Dot(v)};
}
inline Vector3 Expand(const SurfaceFrame& frame,Vector3 v) {
    return frame.Tangent*v.X+frame.Bitangent*v.Y+frame.Normal*v.Z;
}
inline bool Fail(std::string& error,std::string detail) {
    error=std::move(detail);
    return false;
}
inline bool Cancel(const SurfaceBuildOptions& options,std::string& error) {
    if(!options.Cancelled||!options.Cancelled())return false;
    error="Surface binding cancelled";
    return true;
}
} // namespace SurfaceDetail

// Frame columns are T = normalized AB, N = normalized AB x AC and B = N x T.
// Normalize the edge scale before comparing area, independent of mesh units.
inline bool MakeSurfaceFrame(Vector3 a,Vector3 b,Vector3 c,SurfaceFrame& out) {
    auto u=b-a,v=c-a;
    if(!SurfaceDetail::Finite(u)||!SurfaceDetail::Finite(v))return false;
    const float scale=std::max({std::abs(u.X),std::abs(u.Y),std::abs(u.Z),std::abs(v.X),std::abs(v.Y),std::abs(v.Z)});
    if(scale==0)return false;
    // Dividing by an arbitrary extent rounds each nearly parallel edge
    // differently. Rescale both by the same exact binary power instead.
    const auto exponent=std::clamp<std::uint32_t>(std::bit_cast<std::uint32_t>(scale)>>23,1,253);
    const float factor=std::bit_cast<float>(std::uint32_t(254-exponent)<<23);
    u=u*factor;v=v*factor;
    // Binary32 products are exact in binary64. Round only after subtraction,
    // matching the compensated product differences in FollowSurface.
    const auto area=Vector3d(u).Cross(Vector3d(v));
    Vector3 n{float(area.X),float(area.Y),float(area.Z)};
    const float extent=scale*factor,ss=extent*extent;
    if(n.Dot(n)<=1.e-12f*(ss*ss))return false;
    u=u*(1.f/std::sqrt(u.Dot(u)));
    // Keep the transpose usable as the inverse after rounding to float.
    n=n-u*u.Dot(n);
    n=n*(1.f/std::sqrt(n.Dot(n)));
    out={u,n.Cross(u),n};
    return true;
}

// a,b,c are the current source triangle in common pre-skin local space.
// own includes the target's own morphs. Never pass a previous wrapped result.
// Collapse preserves the rest frame but continues to follow the moving anchor.
inline bool EvaluateSurfacePoint(const SurfacePoint& point,const SurfaceFrame& rest,Vector3 a,Vector3 b,Vector3 c,
                                 Vector3 targetBase,const SurfaceVertex& own,SurfaceVertex& out) {
    using namespace SurfaceDetail;
    const Vector3 tangent{own.Tangent.X,own.Tangent.Y,own.Tangent.Z};
    if(!Valid(point)||!Finite(a)||!Finite(b)||!Finite(c)||!Finite(targetBase)||
       !Finite(own.Position)||!Finite(own.Normal)||!Finite(tangent)||!std::isfinite(own.Tangent.W)||
       !Valid(rest))return false;
    const float w=point.Weight;
    if(w==0){out=own;return true;}
    SurfaceFrame current;
    if(!MakeSurfaceFrame(a,b,c,current)){
        if(!Finite(b-a)||!Finite(c-a))return false;
        current=rest;
    }
    const auto rotate=[&](Vector3 v){return Expand(current,Local(rest,v));};
    const auto bary=point.Barycentric;
    const auto anchor=a*bary.X+b*bary.Y+c*bary.Z;
    const auto moved=anchor+Expand(current,point.Offset)+rotate(own.Position-targetBase);
    auto result=own;
    result.Position=own.Position*(1-w)+moved*w;
    if(!Finite(result.Position))return false;
    const auto direction=[&](Vector3 v){
        const auto mixed=v*(1-w)+rotate(v)*w;
        return mixed.Dot(mixed)<=1.e-12f?v:mixed;
    };
    if(own.Normal.Dot(own.Normal)>0&&!direction(own.Normal).TryNormalize(result.Normal))return false;
    if(tangent.Dot(tangent)>0){
        auto t=direction(tangent);
        const auto n=result.Normal;
        t=t-n*n.Dot(t);
        if(t.Dot(t)<=1.e-12f)t=(std::abs(n.X)<.8f?Vector3{1,0,0}:Vector3{0,1,0}).Cross(n);
        if(!t.TryNormalize(t))return false;
        result.Tangent={t.X,t.Y,t.Z,own.Tangent.W};
    }
    out=result;
    return true;
}

// Structural validation for readers before mesh resources are available.
inline bool ValidateSurfaceBinding(const SurfaceBindingData& data,std::string& error) {
    using SurfaceDetail::Fail;
    if(!data.SourceSignature||!data.TargetSignature||data.SourceVertexCount<3||
       !data.SourceIndexCount||data.SourceIndexCount%3||data.Points.empty()||
       data.Points.size()>std::numeric_limits<std::uint32_t>::max())
        return Fail(error,"Invalid surface signatures or mesh counts");
    for(std::size_t i=0;i<data.Points.size();++i)
        if(data.Points[i].Triangle>=data.SourceIndexCount/3||!SurfaceDetail::Valid(data.Points[i]))
            return Fail(error,"Invalid surface triangle, barycentrics, offset or weight at vertex "+std::to_string(i));
    error.clear();
    return true;
}

namespace SurfaceDetail {
// Access only the two attributes relevant to the mapping. Prepared bytes are
// little-endian and need not have C++ object alignment or object lifetime.
struct Mesh {
    std::size_t Vertices,Indices;
    const MeshRenderData* Packed=nullptr;
    std::span<const Vector3> Positions;
    std::span<const std::uint32_t> Topology;
    explicit Mesh(const MeshRenderData& m):Vertices(m.VertexCount),Indices(m.IndexCount),Packed(&m){}
    Mesh(std::span<const Vector3> p,std::span<const std::uint32_t> i)
        :Vertices(p.size()),Indices(i.size()),Positions(p),Topology(i){}
    explicit Mesh(const SurfaceMeshSnapshot& s):Mesh(s.Positions,s.Indices){}
    bool Layout() const {
        if(!Vertices||Vertices>UINT32_MAX||!Indices||Indices>UINT32_MAX||Indices%3)return false;
        if(!Packed)return true;
        const auto& m=*Packed;
        return m.VertexStride>=12&&m.VertexStride%4==0&&m.PositionOffset%4==0&&m.PositionOffset<=m.VertexStride-12&&
               m.IndexOffset%4==0&&std::uint64_t(m.VertexCount)*m.VertexStride<=m.IndexOffset&&
               m.IndexOffset<=m.Bytes.size()&&std::uint64_t(m.IndexCount)*4<=m.Bytes.size()-m.IndexOffset;
    }
    static std::uint32_t Read(const std::uint8_t* p) {
        return p[0]|(std::uint32_t(p[1])<<8)|(std::uint32_t(p[2])<<16)|(std::uint32_t(p[3])<<24);
    }
    Vector3 Position(std::size_t i) const {
        if(!Packed)return Positions[i];
        const auto* p=Packed->Bytes.data()+i*Packed->VertexStride+Packed->PositionOffset;
        return {std::bit_cast<float>(Read(p)),std::bit_cast<float>(Read(p+4)),std::bit_cast<float>(Read(p+8))};
    }
    std::uint32_t Index(std::size_t i) const {
        return Packed?Read(Packed->Bytes.data()+Packed->IndexOffset+i*4):Topology[i];
    }
    void Triangle(std::uint32_t id,Vector3& a,Vector3& b,Vector3& c) const {
        const auto i=std::size_t(id)*3;
        a=Position(Index(i));b=Position(Index(i+1));c=Position(Index(i+2));
    }
};

// Deterministic geometry fingerprint. No native struct bytes, padding,
// signed zero, material/UV data, object identities or process-specific hashes.
inline bool Scan(const Mesh& mesh,std::uint64_t& out,std::string& error,
                 const SurfaceBuildOptions& options={},SurfaceMeshSnapshot* copy=nullptr) {
    if(!mesh.Layout())return Fail(error,"Invalid surface mesh triangle list, offsets or byte length");
    if(Cancel(options,error))return false;
    std::uint64_t hash=14695981039346656037ull;
    const auto add=[&](std::uint32_t word){hash=(hash^word)*1099511628211ull;};
    const auto addFloat=[&](float value){add(value==0?0u:std::bit_cast<std::uint32_t>(value));};
    add(std::uint32_t(mesh.Vertices));add(std::uint32_t(mesh.Indices));
    if(copy){copy->Positions.reserve(mesh.Vertices);copy->Indices.reserve(mesh.Indices);}
    for(std::size_t i=0;i<mesh.Vertices;++i){
        if(!(i%1024)&&Cancel(options,error))return false;
        const auto v=mesh.Position(i);
        if(!Finite(v))return Fail(error,"Non-finite surface position at vertex "+std::to_string(i));
        if(copy)copy->Positions.push_back(v);
        addFloat(v.X);addFloat(v.Y);addFloat(v.Z);
    }
    for(std::size_t i=0;i<mesh.Indices;++i){
        if(!(i%1024)&&Cancel(options,error))return false;
        const auto index=mesh.Index(i);
        if(index>=mesh.Vertices)return Fail(error,"Surface vertex out of range at index "+std::to_string(i));
        if(copy)copy->Indices.push_back(index);
        add(index);
    }
    out=hash?hash:1;
    error.clear();
    return true;
}

inline bool Validate(const SurfaceBindingData& data,const Mesh& source,const Mesh& target,std::string& error) {
    if(!ValidateSurfaceBinding(data,error))return false;
    if(data.SourceVertexCount!=source.Vertices||data.SourceIndexCount!=source.Indices||data.Points.size()!=target.Vertices)
        return Fail(error,"Surface binding vertex or index count changed");
    std::uint64_t signature;
    if(!Scan(source,signature,error))return false;
    if(data.SourceSignature!=signature)return Fail(error,"Surface source geometry signature changed");
    if(!Scan(target,signature,error))return false;
    if(data.TargetSignature!=signature)return Fail(error,"Surface target geometry signature changed");
    for(std::size_t i=0;i<data.Points.size();++i){
        const auto& point=data.Points[i];
        Vector3 a,b,c;
        source.Triangle(point.Triangle,a,b,c);
        SurfaceFrame frame;
        if(!MakeSurfaceFrame(a,b,c,frame))
            return Fail(error,"Invalid rest triangle at surface vertex "+std::to_string(i));
        const auto w=point.Barycentric;
        const auto anchor=Vector3d(a)*w.X+Vector3d(b)*w.Y+Vector3d(c)*w.Z;
        const auto delta=Vector3d(target.Position(i))-anchor;
        const Vector3d expected{delta.Dot(frame.Tangent),delta.Dot(frame.Bitangent),delta.Dot(frame.Normal)};
        const auto mismatch=(expected-Vector3d(point.Offset)).Length();
        if(mismatch>2.e-6*std::max(1.,expected.Length()))
            return Fail(error,"Surface rest offset mismatch at vertex "+std::to_string(i));
    }
    return true;
}
} // namespace SurfaceDetail

inline bool ComputeSurfaceSignature(const MeshRenderData& mesh,std::uint64_t& out,std::string& error) {
    return SurfaceDetail::Scan(SurfaceDetail::Mesh(mesh),out,error);
}
inline bool ComputeSurfaceSignature(std::span<const Vector3> positions,std::span<const std::uint32_t> indices,
                                    std::uint64_t& out,std::string& error) {
    return SurfaceDetail::Scan({positions,indices},out,error);
}
inline bool ComputeSurfaceSignature(const SurfaceMeshSnapshot& mesh,std::uint64_t& out,std::string& error) {
    return ComputeSurfaceSignature(mesh.Positions,mesh.Indices,out,error);
}
inline bool CaptureSurfaceMesh(const MeshRenderData& mesh,SurfaceMeshSnapshot& out,std::string& error) {
    SurfaceMeshSnapshot copy;
    std::uint64_t ignored;
    if(!SurfaceDetail::Scan(SurfaceDetail::Mesh(mesh),ignored,error,{},&copy))return false;
    out=std::move(copy);
    return true;
}
inline bool ValidateSurfaceBinding(const SurfaceBindingData& data,const MeshRenderData& source,
                                   const MeshRenderData& target,std::string& error) {
    return SurfaceDetail::Validate(data,SurfaceDetail::Mesh(source),SurfaceDetail::Mesh(target),error);
}
inline bool ValidateSurfaceBinding(const SurfaceBindingData& data,const SurfaceMeshSnapshot& source,
                                   const SurfaceMeshSnapshot& target,std::string& error) {
    return SurfaceDetail::Validate(data,SurfaceDetail::Mesh(source),SurfaceDetail::Mesh(target),error);
}
// Cached mesh streams can be validated directly, without copying two snapshots.
inline bool ValidateSurfaceBinding(const SurfaceBindingData& data,
                                   std::span<const Vector3> sourcePositions,std::span<const std::uint32_t> sourceIndices,
                                   std::span<const Vector3> targetPositions,std::span<const std::uint32_t> targetIndices,
                                   std::string& error) {
    return SurfaceDetail::Validate(data,{sourcePositions,sourceIndices},{targetPositions,targetIndices},error);
}

namespace SurfaceDetail {
struct Box {
    Vector3 Min,Max;
    void Include(Vector3 p) {
        Min={std::min(Min.X,p.X),std::min(Min.Y,p.Y),std::min(Min.Z,p.Z)};
        Max={std::max(Max.X,p.X),std::max(Max.Y,p.Y),std::max(Max.Z,p.Z)};
    }
    double DistanceSquared(Vector3d p) const {
        const Vector3d nearest{std::clamp(p.X,double(Min.X),double(Max.X)),
                               std::clamp(p.Y,double(Min.Y),double(Max.Y)),
                               std::clamp(p.Z,double(Min.Z),double(Max.Z))};
        return (nearest-p).Dot(nearest-p);
    }
};

// Orthogonal projection when inside, otherwise the nearest point on any
// of the three closed edges. The distances and search bounds stay in double.
inline Vector3d Closest(Vector3d a,Vector3d b,Vector3d c,Vector3d p) {
    const auto ab=b-a,ac=c-a,ap=p-a,n=ab.Cross(ac);
    const double d=n.Dot(n);
    const double y=ap.Cross(ac).Dot(n)/d,z=ab.Cross(ap).Dot(n)/d;
    if(y>=0&&z>=0&&y+z<=1)return {std::max(0.,1-y-z),y,z};
    const auto along=[&](Vector3d x,Vector3d v){
        return std::clamp((p-x).Dot(v)/v.Dot(v),0.,1.);
    };
    const double u=along(a,ab),v=along(b,c-b),w=along(a,ac);
    const auto x0=ab*u-ap,x1=b+(c-b)*v-p,x2=ac*w-ap;
    const auto d0=x0.Dot(x0),d1=x1.Dot(x1),d2=x2.Dot(x2);
    if(d0<=d1&&d0<=d2)return {1-u,u,0};
    if(d1<=d2)return {0,1-v,v};
    return {1-w,0,w};
}

// A temporary median-split tree. No engine objects, previous-frame data or
// global caches. Split only the selected primitives, ignoring collapsed faces.
struct Search {
    struct Face { Box Bounds; std::uint32_t Triangle; };
    struct Node {
        Box Bounds;
        std::uint32_t Begin,End;
        std::uint32_t Left=0,Right=0;
    };
    const Mesh& Source;
    const SurfaceBuildOptions& Options;
    std::string& Error;
    std::vector<Face> Faces;
    std::vector<Node> Tree;
    std::size_t Visits=0;

    bool Split(std::uint32_t begin,std::uint32_t end) {
        if(Cancel(Options,Error))return false;
        auto box=Faces[begin].Bounds;
        for(auto i=begin+1;i<end;++i){
            if(!(i%1024)&&Cancel(Options,Error))return false;
            box.Include(Faces[i].Bounds.Min);box.Include(Faces[i].Bounds.Max);
        }
        const auto index=Tree.size();
        Tree.push_back({box,begin,end});
        if(end-begin<=8)return true;
        const auto extent=Vector3d(box.Max)-Vector3d(box.Min);
        const auto axis=extent.X>=extent.Y&&extent.X>=extent.Z?&Vector3::X:
                        extent.Y>=extent.Z?&Vector3::Y:&Vector3::Z;
        const auto center=[&](const Face& face){return double(face.Bounds.Min.*axis)+face.Bounds.Max.*axis;};
        const auto mid=begin+(end-begin)/2;
        std::nth_element(Faces.begin()+begin,Faces.begin()+mid,Faces.begin()+end,
            [&](const Face& a,const Face& b){
                const auto x=center(a),y=center(b);
                return x!=y ? x<y : a.Triangle<b.Triangle;
            });
        Tree[index].Left=std::uint32_t(Tree.size());
        if(!Split(begin,mid))return false;
        Tree[index].Right=std::uint32_t(Tree.size());
        return Split(mid,end);
    }

    bool Prepare() {
        const auto count=Source.Indices/3;
        const auto region=Options.SourceTriangles;
        if(region.size()>count)return Fail(Error,"Too many triangles in surface region");
        std::vector<bool> seen;
        if(!region.empty())seen.resize(count);
        const auto size=region.empty()?count:region.size();
        Faces.reserve(size);
        for(std::size_t i=0;i<size;++i){
            if(!(i%512)&&Cancel(Options,Error))return false;
            const auto triangle=region.empty()?std::uint32_t(i):region[i];
            if(!region.empty()){
                if(triangle>=count||seen[triangle])return Fail(Error,"Invalid or duplicate source triangle "+std::to_string(triangle));
                seen[triangle]=true;
            }
            Vector3 a,b,c;
            Source.Triangle(triangle,a,b,c);
            SurfaceFrame frame;
            if(!MakeSurfaceFrame(a,b,c,frame)){
                if(!Finite(b-a)||!Finite(c-a))return Fail(Error,"Surface triangle edge overflow");
                continue;
            }
            Box bounds{a,a};bounds.Include(b);bounds.Include(c);
            Faces.push_back({bounds,triangle});
        }
        if(Faces.empty())return Fail(Error,"No non-degenerate triangle in surface region");
        return Split(0,std::uint32_t(Faces.size()));
    }

    bool Nearest(std::uint32_t index,Vector3d p,double& best,SurfacePoint& point) {
        if(!(++Visits%256)&&Cancel(Options,Error))return false;
        const auto& node=Tree[index];
        if(node.Left){
            auto left=node.Left,right=node.Right;
            auto dl=Tree[left].Bounds.DistanceSquared(p),dr=Tree[right].Bounds.DistanceSquared(p);
            if(dr<dl){std::swap(left,right);std::swap(dl,dr);}
            if(dl<=best&&!Nearest(left,p,best,point))return false;
            return dr>best||Nearest(right,p,best,point);
        }
        for(auto i=node.Begin;i<node.End;++i){
            const auto& face=Faces[i];
            if(face.Bounds.DistanceSquared(p)>best)continue;
            Vector3 a,b,c;
            Source.Triangle(face.Triangle,a,b,c);
            const auto w=Closest(a,b,c,p);
            const auto delta=Vector3d(a)*w.X+Vector3d(b)*w.Y+Vector3d(c)*w.Z-p;
            const auto d=delta.Dot(delta);
            if(d<best||(d==best&&face.Triangle<point.Triangle)){
                best=d;
                point.Triangle=face.Triangle;
                point.Barycentric={float(w.X),float(w.Y),float(w.Z)};
            }
        }
        return true;
    }
};

inline bool Build(const Mesh& source,const Mesh& target,const SurfaceBuildOptions& options,
                  std::shared_ptr<const SurfaceBindingData>& out,std::string& error) {
    if(Cancel(options,error))return false;
    if(!options.Weights.empty()&&options.Weights.size()!=target.Vertices)
        return Fail(error,"Surface weight count must match target vertex count");
    for(std::size_t i=0;i<options.Weights.size();++i){
        if(!(i%1024)&&Cancel(options,error))return false;
        const float w=options.Weights[i];
        if(!(w>=0&&w<=1))return Fail(error,"Invalid surface weight at vertex "+std::to_string(i));
    }
    SurfaceBindingData data;
    if(!Scan(source,data.SourceSignature,error,options)||!Scan(target,data.TargetSignature,error,options))return false;
    data.SourceVertexCount=std::uint32_t(source.Vertices);
    data.SourceIndexCount=std::uint32_t(source.Indices);
    Search search{source,options,error,{},{}};
    if(!search.Prepare())return false;
    data.Points.reserve(target.Vertices);
    for(std::size_t i=0;i<target.Vertices;++i){
        if(!(i%128)&&Cancel(options,error))return false;
        auto& point=data.Points.emplace_back();
        point.Weight=options.Weights.empty()?1.f:options.Weights[i];
        const Vector3d p=target.Position(i);
        double best=std::numeric_limits<double>::infinity();
        if(!search.Nearest(0,p,best,point))return false;
        // Compute offsets against the stored float barycentrics. Never discard
        // the in-plane displacement of a point closest to a boundary edge.
        Vector3 a,b,c;
        source.Triangle(point.Triangle,a,b,c);
        SurfaceFrame frame;
        if(!std::isfinite(best)||!MakeSurfaceFrame(a,b,c,frame))
            return Fail(error,"Invalid closest surface triangle at vertex "+std::to_string(i));
        const auto w=point.Barycentric;
        const auto delta=p-(Vector3d(a)*w.X+Vector3d(b)*w.Y+Vector3d(c)*w.Z);
        if(!RuntimeMath::TryNarrow({delta.Dot(frame.Tangent),delta.Dot(frame.Bitangent),delta.Dot(frame.Normal)},point.Offset))
            return Fail(error,"Surface offset overflow at vertex "+std::to_string(i));
    }
    if(Cancel(options,error))return false;
    out=std::make_shared<const SurfaceBindingData>(std::move(data));
    error.clear();
    return true;
}
} // namespace SurfaceDetail

// Neither mesh nor an earlier output is changed on error or cancellation.
inline bool BuildSurfaceBinding(const MeshRenderData& source,const MeshRenderData& target,
                                const SurfaceBuildOptions& options,std::shared_ptr<const SurfaceBindingData>& out,
                                std::string& error) {
    return SurfaceDetail::Build(SurfaceDetail::Mesh(source),SurfaceDetail::Mesh(target),options,out,error);
}
inline bool BuildSurfaceBinding(const SurfaceMeshSnapshot& source,const SurfaceMeshSnapshot& target,
                                const SurfaceBuildOptions& options,std::shared_ptr<const SurfaceBindingData>& out,
                                std::string& error) {
    return SurfaceDetail::Build(SurfaceDetail::Mesh(source),SurfaceDetail::Mesh(target),options,out,error);
}
// Optional proof for a worker which decodes both meshes from an immutable
// resource snapshot. The publisher must supply the exact mesh bytes for
// the captured provider generation, references and resource revisions.
// No provider, mesh, node or span survives the call. Never serialize this.
class SurfaceValidation final {
public:
    static std::shared_ptr<const SurfaceValidation> Prepare(std::uint64_t provider,
            const ResourceReference& sourceRef,std::uint64_t sourceRevision,const MeshRenderData& source,
            const ResourceReference& targetRef,std::uint64_t targetRevision,const MeshRenderData& target,
            const std::shared_ptr<const SurfaceBindingData>& data,std::string& error) {
        error.clear();
        if (!provider || !data || sourceRef.Guid.empty() || targetRef.Guid.empty()) {
            error="Missing surface validation input";
            return {};
        }
        if (!ValidateSurfaceBinding(*data,source,target,error)) return {};
        return std::shared_ptr<const SurfaceValidation>(new SurfaceValidation(
            provider,sourceRef,sourceRevision,targetRef,targetRevision,data));
    }
    bool Matches(std::uint64_t provider,const ResourceReference& source,std::uint64_t sourceRevision,
                 const ResourceReference& target,std::uint64_t targetRevision,
                 const std::shared_ptr<const SurfaceBindingData>& data) const {
        return _Provider==provider && _Source==source && _SourceRevision==sourceRevision &&
               _Target==target && _TargetRevision==targetRevision && _Data==data;
    }
private:
    SurfaceValidation(std::uint64_t provider,const ResourceReference& source,std::uint64_t sourceRevision,
                      const ResourceReference& target,std::uint64_t targetRevision,
                      const std::shared_ptr<const SurfaceBindingData>& data)
        :_Provider(provider),_SourceRevision(sourceRevision),_TargetRevision(targetRevision),
         _Source(source),_Target(target),_Data(data){}
    std::uint64_t _Provider,_SourceRevision,_TargetRevision;
    ResourceReference _Source,_Target;
    std::shared_ptr<const SurfaceBindingData> _Data;
};
} // namespace GRuntime
