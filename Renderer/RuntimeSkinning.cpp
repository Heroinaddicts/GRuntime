#include "RuntimeRenderer.h"
#include "GRuntime.h"
#include "RuntimeMath.h"
#include "Components/SkinnedMeshRendererComponent.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif
#if defined(_M_X64) && defined(_MSC_VER) && !defined(__clang__) && !defined(_M_ARM64EC)
#include <immintrin.h>
#include <isa_availability.h>
#endif

namespace GRuntime {
std::optional<std::span<const Mat4>> Renderer::SkinMatrices(IGameObject& object,const MeshGPU& mesh,
    std::vector<Mat4>& matrices,SkinnedMeshRendererComponent** overrideSkin,
    SkinnedMeshRendererComponent* snapshotSkin) {
    matrices.clear();
    if(overrideSkin)*overrideSkin=nullptr;
    auto* skin=snapshotSkin?snapshotSkin:object.GetComponent<ISkinnedMeshRendererComponent>();
    if(!skin) return std::span<const Mat4>{};
    if(!mesh.HasCompleteSkinBindings()) {
        Diagnostic("Skinned mesh has no complete prepared bone bindings: "+object.GetName());return std::nullopt;
    }
    auto* builtin=snapshotSkin?snapshotSkin:dynamic_cast<SkinnedMeshRendererComponent*>(skin);
    if(builtin&&!builtin->_SkinPose.empty()&&_Runtime.IsInScene(builtin->_OwnerState)) {
        if(builtin->_SkinPose.size()!=mesh.Data.Bones.size()) {
            Diagnostic("Cannot bind skinned mesh '"+object.GetName()+"': Runtime skin pose does not match the mesh bone count");
            return std::nullopt;
        }
        // Borrow the component and its validated override only for this call site.
        if(overrideSkin)*overrideSkin=builtin;
        return std::span<const Mat4>(builtin->_SkinPose);
    }
    std::string error;
    const bool sampled=builtin?builtin->GetPresentationSkinMatrices(mesh.Data.Bones,matrices,error):
        skin->GetSkinMatrices(mesh.Data.Bones,matrices,error);
    if(!sampled || matrices.size()!=mesh.Data.Bones.size()) {
        Diagnostic("Cannot bind skinned mesh '"+object.GetName()+"': "+error);matrices.clear();return std::nullopt;
    }
    // The built-in component checks finiteness when supplying a pose or
    // constructing its Animator palette. Keep validation for other sources.
    if(!builtin)for(const auto& matrix:matrices) if(!RuntimeMath::IsFinite(matrix)) {
        Diagnostic("Skinned mesh has a nonfinite pose matrix: "+object.GetName());matrices.clear();return std::nullopt;
    }
    return std::span<const Mat4>(matrices);
}

namespace {
#if defined(_M_X64) && defined(_MSC_VER) && !defined(__clang__) && !defined(_M_ARM64EC)
// Keep AVX instructions out of the baseline function. Four lanes cover XYZ
// together, with the same double operations as the scalar bounds. The fourth
// row is never used when converting the extrema to a local box.
__declspec(noinline) void AccumulateWide(const auto& mesh,const Mat4* palette,
        double* minimum,double* maximum,double* magnitude) noexcept {
    constexpr auto infinity=std::numeric_limits<double>::infinity();
    auto low=_mm256_set1_pd(infinity),high=_mm256_set1_pd(-infinity),size=_mm256_setzero_pd();
    const auto sign=_mm256_set1_pd(-0.0);
    for(const auto& source:mesh.JointBounds) {
        const auto* matrix=palette[source.Joint].Data;
        const auto x=_mm256_cvtps_pd(_mm_loadu_ps(matrix)),y=_mm256_cvtps_pd(_mm_loadu_ps(matrix+4));
        const auto z=_mm256_cvtps_pd(_mm_loadu_ps(matrix+8)),t=_mm256_cvtps_pd(_mm_loadu_ps(matrix+12));
        const auto ax=_mm256_andnot_pd(sign,x),ay=_mm256_andnot_pd(sign,y),az=_mm256_andnot_pd(sign,z);
        auto center=_mm256_add_pd(t,_mm256_mul_pd(x,_mm256_broadcast_sd(source.Center)));
        center=_mm256_add_pd(center,_mm256_mul_pd(y,_mm256_broadcast_sd(source.Center+1)));
        center=_mm256_add_pd(center,_mm256_mul_pd(z,_mm256_broadcast_sd(source.Center+2)));
        auto radius=_mm256_mul_pd(ax,_mm256_broadcast_sd(source.Extent));
        radius=_mm256_add_pd(radius,_mm256_mul_pd(ay,_mm256_broadcast_sd(source.Extent+1)));
        radius=_mm256_add_pd(radius,_mm256_mul_pd(az,_mm256_broadcast_sd(source.Extent+2)));
        auto scale=_mm256_add_pd(_mm256_andnot_pd(sign,t),_mm256_mul_pd(ax,_mm256_broadcast_sd(source.Magnitude)));
        scale=_mm256_add_pd(scale,_mm256_mul_pd(ay,_mm256_broadcast_sd(source.Magnitude+1)));
        scale=_mm256_add_pd(scale,_mm256_mul_pd(az,_mm256_broadcast_sd(source.Magnitude+2)));
        low=_mm256_min_pd(_mm256_sub_pd(center,radius),low);
        high=_mm256_max_pd(_mm256_add_pd(center,radius),high);
        size=_mm256_max_pd(scale,size);
    }
    _mm256_storeu_pd(minimum,low);
    _mm256_storeu_pd(maximum,high);
    _mm256_storeu_pd(magnitude,size);
    _mm256_zeroupper();
}
#endif

void AccumulateBounds(const auto& mesh,const Mat4* palette,double* minimum,double* maximum,double* magnitude) noexcept {
#if defined(_M_X64) && defined(_MSC_VER) && !defined(__clang__) && !defined(_M_ARM64EC)
    // The CRT level includes OS support for saving the extended registers.
    if(__isa_available>=__ISA_AVAILABLE_AVX2)return AccumulateWide(mesh,palette,minimum,maximum,magnitude);
#endif
    constexpr auto infinity=std::numeric_limits<double>::infinity();
    std::fill_n(minimum,3,infinity);
    std::fill_n(maximum,3,-infinity);
    std::fill_n(magnitude,3,0.0);
#if defined(__SSE2__) || defined(_M_X64)
    auto minimumXY=_mm_set1_pd(infinity),maximumXY=_mm_set1_pd(-infinity),magnitudeXY=_mm_setzero_pd();
    const auto sign=_mm_set1_pd(-0.0);
#endif
    // Each weighted source point is inside its influencing joint's box.
    // Nonnegative weights make the posed point, divided by its total weight,
    // a convex combination inside the union AABB of the transformed boxes.
    // Geometry validation prepared the source boxes once. SkinMatrices has
    // already validated the palette, and only the first three rows affect the
    // positions written by linear skinning.
    const auto* jointBounds=mesh.JointBounds.data();
    for(std::size_t joint=0;joint<mesh.JointBounds.size();++joint) {
        const auto& source=jointBounds[joint];
        const auto& matrix=palette[source.Joint].Data;
        const auto accumulateAxis=[&](std::size_t axis) {
            const double x=matrix[axis],y=matrix[axis+4],z=matrix[axis+8],translation=matrix[axis+12];
            const double ax=std::fabs(x),ay=std::fabs(y),az=std::fabs(z);
            const double center=translation+x*source.Center[0]+y*source.Center[1]+z*source.Center[2];
            const double radius=ax*source.Extent[0]+ay*source.Extent[1]+az*source.Extent[2];
            const double arithmeticMagnitude=std::fabs(translation)+ax*source.Magnitude[0]+ay*source.Magnitude[1]+az*source.Magnitude[2];
            if(const auto low=center-radius;low<minimum[axis])minimum[axis]=low;
            if(const auto high=center+radius;high>maximum[axis])maximum[axis]=high;
            if(arithmeticMagnitude>magnitude[axis])magnitude[axis]=arithmeticMagnitude;
        };
#if defined(__SSE2__) || defined(_M_X64)
        // Compute X and Y together with the scalar operation order and precision.
        const auto x=_mm_cvtps_pd(_mm_loadu_ps(matrix)),y=_mm_cvtps_pd(_mm_loadu_ps(matrix+4));
        const auto z=_mm_cvtps_pd(_mm_loadu_ps(matrix+8)),translation=_mm_cvtps_pd(_mm_loadu_ps(matrix+12));
        const auto ax=_mm_andnot_pd(sign,x),ay=_mm_andnot_pd(sign,y),az=_mm_andnot_pd(sign,z);
        const auto dot=[](__m128d vx,__m128d vy,__m128d vz,const double* weights,__m128d base) {
            auto value=_mm_add_pd(base,_mm_mul_pd(vx,_mm_set1_pd(weights[0])));
            value=_mm_add_pd(value,_mm_mul_pd(vy,_mm_set1_pd(weights[1])));
            return _mm_add_pd(value,_mm_mul_pd(vz,_mm_set1_pd(weights[2])));
        };
        const auto center=dot(x,y,z,source.Center,translation);
        const auto radius=_mm_add_pd(_mm_add_pd(_mm_mul_pd(ax,_mm_set1_pd(source.Extent[0])),
            _mm_mul_pd(ay,_mm_set1_pd(source.Extent[1]))),_mm_mul_pd(az,_mm_set1_pd(source.Extent[2])));
        const auto size=dot(ax,ay,az,source.Magnitude,_mm_andnot_pd(sign,translation));
        // MINPD/MAXPD select the second operand on ties, as do the scalar updates.
        minimumXY=_mm_min_pd(_mm_sub_pd(center,radius),minimumXY);
        maximumXY=_mm_max_pd(_mm_add_pd(center,radius),maximumXY);
        magnitudeXY=_mm_max_pd(size,magnitudeXY);
        accumulateAxis(2);
#else
        for(std::size_t axis=0;axis<3;++axis)accumulateAxis(axis);
#endif
    }
#if defined(__SSE2__) || defined(_M_X64)
    _mm_storeu_pd(minimum,minimumXY);
    _mm_storeu_pd(maximum,maximumXY);
    _mm_storeu_pd(magnitude,magnitudeXY);
#endif
}
}

static bool ConservativePoseBounds(const auto& mesh,std::span<const Mat4> matrices,Bounds& bounds) noexcept {
    if(matrices.empty()) {
        bounds={mesh.CullMinimum*.5f+mesh.CullMaximum*.5f,mesh.CullMaximum*.5f-mesh.CullMinimum*.5f};
        return true;
    }
    double minimum[4],maximum[4],magnitude[4];
    AccumulateBounds(mesh,matrices.data(),minimum,maximum,magnitude);

    constexpr auto floatLimit=std::numeric_limits<float>::max();
    constexpr double roundingGuard=32.0*std::numeric_limits<float>::epsilon();
    float center[3],extent[3];
    for(std::size_t axis=0;axis<3;++axis) {
        // Validation allows a small normalization error. Include the actual
        // interval of per-vertex weight sums and guard float arithmetic.
        const double scaledMagnitude=magnitude[axis]*mesh.MaximumSkinWeightSum;
        const double padding=roundingGuard*scaledMagnitude;
        const double low=minimum[axis]*(minimum[axis]<0?mesh.MaximumSkinWeightSum:mesh.MinimumSkinWeightSum)-padding;
        const double high=maximum[axis]*(maximum[axis]>0?mesh.MaximumSkinWeightSum:mesh.MinimumSkinWeightSum)+padding;
        if(scaledMagnitude>floatLimit*.5||!(low<=high))return false;
        center[axis]=static_cast<float>((low+high)*.5);
        extent[axis]=std::nextafter(static_cast<float>(std::max(center[axis]-low,high-center[axis])),
            std::numeric_limits<float>::infinity());
    }
    bounds={{center[0],center[1],center[2]},{extent[0],extent[1],extent[2]}};
    return true;
}

bool Renderer::TryConservativeSkinPoseBounds(const MeshGPU& mesh,std::span<const Mat4> matrices,Bounds& bounds) noexcept {
    return ConservativePoseBounds(mesh,matrices,bounds);
}

bool Renderer::SkinPoseBounds(const MeshGPU& mesh,std::span<const Mat4> matrices,Bounds& bounds,const MorphShape* shape) {
    if(shape?ConservativePoseBounds(*shape,matrices,bounds):TryConservativeSkinPoseBounds(mesh,matrices,bounds))return true;
    // Very large finite inputs can overflow a conservative box even when the
    // real vertices are valid. Retain the exact path and its diagnostics then.
    std::vector<Vector3> positions;
    if(!PosedPositions(mesh,matrices,positions,shape))return false;
    Vector3 low=positions.front(),high=low;
    for(const auto& point:positions) {
        low={std::min(low.X,point.X),std::min(low.Y,point.Y),std::min(low.Z,point.Z)};
        high={std::max(high.X,point.X),std::max(high.Y,point.Y),std::max(high.Z,point.Z)};
    }
    bounds={low*.5f+high*.5f,high*.5f-low*.5f};
    return true;
}

bool Renderer::PosedPositions(IGameObject& object,const MeshGPU& mesh,std::vector<Vector3>& positions) {
    positions.clear();
    std::vector<Mat4> matrices;
    DrawObject draw;
    draw.ObjectID=object.GetInstanceID();
    if(auto* renderer=object.GetComponent<IMeshRendererComponent>())CaptureAppearance(draw,*renderer);
    if(draw.FollowsSurface()) {
        draw.Mesh=object.GetComponent<IMeshComponent>()->GetMesh();
        const auto preview=_MeshPreviews.find(draw.ObjectID);
        if(preview!=_MeshPreviews.end()&& &preview->second->Geometry==&mesh)draw.MeshPreview=preview->second->Source.Mesh.get();
    }
    if((mesh.Morph||draw.FollowsSurface())&&!ResolveGeometry(draw,mesh))return false;
    // Resolving a hidden driver can call the resource provider. Borrow the
    // current palette only after all such calls have completed.
    const auto palette=SkinMatrices(object,mesh,matrices);
    return palette&&PosedPositions(mesh,*palette,positions,draw.Shape.get());
}

bool Renderer::PosedPositions(const MeshGPU& mesh,std::span<const Mat4> matrices,std::vector<Vector3>& positions,const MorphShape* shape) {
    positions.clear();
    if(matrices.empty()&&!shape) {positions=mesh.Positions;return true;}
    // One entry per queried morph mesh, shared by raycasts, exact bounds and
    // outlines. A resource/LOD owns its own entry. Compare presentation data
    // by value because palettes may be updated in place between two queries.
    auto* query=shape&&shape->Surface?&SurfaceQuery(*shape->Surface):
        mesh.Morph?&mesh.Morph->LastQuery:nullptr;
    if(query&&*query) {
        const auto& cache=**query;
        if((shape?cache.Factors==shape->Factors:cache.Factors.empty())&&
           cache.Palette.size()==matrices.size()&&(matrices.empty()||
               std::memcmp(matrices.data(),cache.Palette.data(),matrices.size_bytes())==0)) {
            positions=cache.Positions;
            return true;
        }
    }
    positions.reserve(mesh.Positions.size());
    for(std::size_t index=0;index<mesh.Positions.size();++index) {
        const auto source=MorphPosition(mesh,shape,static_cast<std::uint32_t>(index));
        if(matrices.empty()) {positions.push_back(source);continue;}
        const auto& vertex=mesh.Skin[index];
        Vector3 position;
        // Identical linear skinning to the vertex shader; only called for bounds/editor queries.
        for(std::size_t influence=0;influence<4;++influence) {
            const auto value=matrices[vertex.Bones[influence]]*Vector4{source.X,source.Y,source.Z,1};
            position=position+Vector3{value.X,value.Y,value.Z}*vertex.Weights[influence];
        }
        if(!RuntimeMath::IsFinite(position)) {positions.clear();Diagnostic("Skinned vertex is outside finite range");return false;}
        positions.push_back(position);
    }
    if(query) {
        auto cache=std::make_unique<MorphSource::ExactQuery>();
        if(shape)cache->Factors=shape->Factors;
        if(!matrices.empty())cache->Palette.assign(matrices.begin(),matrices.end());
        cache->Positions=positions;
        *query=std::move(cache);
    }
    return true;
}
}
