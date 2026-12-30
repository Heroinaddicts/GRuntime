#pragma once
#include "RuntimeRenderSpace.h"
#include "RuntimeShadowRays.h"
#include "RuntimeShadowDepth.h"
#include "Api/RuntimeRenderApi.h"
#include "Api/Math/TransformMath.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

namespace GRuntime::RuntimeShadowMath {

struct Cascade {
    // Canonical Runtime clip coordinates: X/Y [-1,1], Z [0,1]. The light
    // camera faces -TowardsLight; zero depth is nearest the light source.
    // A top-first texture is sampled at (clip.x*.5+.5, .5-clip.y*.5).
    Mat4 ViewProjection;
    float NearDepth=0,FarDepth=0; // Eye distances for perspective cascades, view depths otherwise.
    Vector3 Center;
    float Radius=0;
    float WorldUnitsPerTexel=0;
    float DepthRange=0;
};

struct CascadeSet {
    std::uint32_t Count=0;
    std::array<Cascade,4> Entries{};
};

struct ReceiverFootprint {
    std::array<double,2> Minimum{},Maximum{};
    ReceiverRays Rays;
};

inline bool UsesRadialCascades(const FrameCamera& camera,std::uint32_t count) {
    return count>1 && camera.Projection.Projection==CameraProjection::Perspective;
}

// The next, larger sphere also supplies samples in this part of the inner shell.
inline float CascadeBlendStart(float nearDistance,float farDistance) {
    return farDistance-(farDistance-nearDistance)*.1f;
}

namespace Detail {
struct Point {double X=0,Y=0,Z=0;};
inline Point operator+(Point a,Point b){return {a.X+b.X,a.Y+b.Y,a.Z+b.Z};}
inline Point operator-(Point a,Point b){return {a.X-b.X,a.Y-b.Y,a.Z-b.Z};}
inline Point operator*(Point a,double b){return {a.X*b,a.Y*b,a.Z*b};}
inline double Dot(Vector3 axis,Point point){return axis.X*point.X+axis.Y*point.Y+axis.Z*point.Z;}
inline bool Finite(Point p){return std::isfinite(p.X)&&std::isfinite(p.Y)&&std::isfinite(p.Z);}
inline bool Float(double value,float& result){
    if(!std::isfinite(value)||std::fabs(value)>std::numeric_limits<float>::max())return false;
    result=static_cast<float>(value);return true;
}
inline Point World(const Mat4& inverseView,double x,double y,double z){
    return {inverseView(0,0)*x+inverseView(0,1)*y+inverseView(0,2)*z+inverseView(0,3),
        inverseView(1,0)*x+inverseView(1,1)*y+inverseView(1,2)*z+inverseView(1,3),
        inverseView(2,0)*x+inverseView(2,1)*y+inverseView(2,2)*z+inverseView(2,3)};
}
inline double Extent(Vector3 axis,Vector3 extents){
    return std::fabs(double(axis.X))*extents.X+std::fabs(double(axis.Y))*extents.Y+std::fabs(double(axis.Z))*extents.Z;
}
inline double RowLength(const Mat4& matrix,std::size_t row){
    return std::hypot(double(matrix(row,0)),double(matrix(row,1)),double(matrix(row,2)));
}
// Upper bound of dot(axis,p) for a unit view-space ball inside the
// perspective cone. Each outward plane n has dot(n,p) <= 0, so subtracting
// any nonnegative multiple of n from axis keeps an upper bound. Project
// once per plane. Convergence is unnecessary for conservative rejection.
inline double ConeSupport(Point axis,double slopeX,double slopeY){
    for(const Point n:{Point{1,0,slopeX},Point{-1,0,slopeX},Point{0,1,slopeY},Point{0,-1,slopeY}}){
        const double dot=axis.X*n.X+axis.Y*n.Y+axis.Z*n.Z;
        if(dot>0)axis=axis-n*(dot/(1+n.Z*n.Z));
    }
    return std::hypot(axis.X,axis.Y,axis.Z);
}
inline Point SliceCorner(const Mat4& inverseView,float aspect,bool perspective,double tangent,double orthoHeight,
    double nearDepth,double farDepth,std::size_t index){
    const double depth=index<4?nearDepth:farDepth;
    const double halfHeight=perspective?depth*tangent:orthoHeight*.5;
    return World(inverseView,(index&1?1.0:-1.0)*halfHeight*aspect,(index&2?1.0:-1.0)*halfHeight,-depth);
}
}

// Bounds of the pixels that may sample a cascade in this view. This only
// narrows caster submission. The projection and the atlas sampling stay fixed.
inline bool BuildReceiverFootprints(const FrameCamera& camera,float aspect,const CascadeSet& cascades,
    std::uint32_t tile,const Vector4* bias,float filterRadius,std::array<ReceiverFootprint,4>& output) {
    const bool perspective=camera.Projection.Projection==CameraProjection::Perspective;
    const double tangent=perspective?std::tan(double(camera.Projection.VerticalFovRadians)*.5):0;
    const double orthoHeight=camera.Projection.OrthographicHeight;
    Mat4 inverseView;
    if(!RuntimeMath::TryInverseAffine(camera.View,inverseView))return false;
    const bool radial=UsesRadialCascades(camera,cascades.Count);
    // DirectionalShadow selects a radial shell by length(ShadowCameraView * world).
    // Transform each light row into that same space even for scaled or sheared views.
    // If an ill-conditioned view amplifies float error, keep all casters.
    double condition=1;
    if(radial){
        const auto norm=[](const Mat4& m){
            return std::max({Detail::RowLength(m,0),Detail::RowLength(m,1),Detail::RowLength(m,2)});
        };
        condition=3*norm(camera.View)*norm(inverseView);
        if(!std::isfinite(condition)||condition*64*std::numeric_limits<float>::epsilon()>=.01)return false;
    }
    const double cornerRayLength=std::sqrt(1+tangent*tangent*(1+double(aspect)*aspect));
    const double samplePadding=2*(double(filterRadius)+1)/tile;
    for(std::uint32_t index=0;index<cascades.Count;++index) {
        const auto& cascade=cascades.Entries[index];
        const auto& matrix=cascade.ViewProjection;
        // Cascade zero also covers depths before its fitted near split.
        // The current camera clips those fragments before shading.
        double nearDepth=camera.Projection.NearPlane;
        if(index) {
            const auto& previous=cascades.Entries[index-1];
            // An off-axis receiver at radius r can be as close as r / |corner ray|
            // in view Z. Include the previous shell's blend band in this tile.
            nearDepth=radial?std::max(nearDepth,CascadeBlendStart(previous.NearDepth,previous.FarDepth)/cornerRayLength)
                            :previous.FarDepth;
        }
        const double farDepth=cascade.FarDepth;
        if(!(std::isfinite(nearDepth)&&std::isfinite(farDepth)&&farDepth>=nearDepth))return false;
        auto& bounds=output[index];
        if(radial) {
            const double inner=index?CascadeBlendStart(cascades.Entries[index-1].NearDepth,cascades.Entries[index-1].FarDepth):0;
            bounds.Rays.Prepare(camera.View,matrix,tangent*aspect,tangent,nearDepth,inner,farDepth,
                std::abs(double(bias[index].Y)),samplePadding);
        } else bounds.Rays={};
        for(std::size_t row=0;row<2;++row) {
            bounds.Minimum[row]= std::numeric_limits<double>::infinity();
            bounds.Maximum[row]=-std::numeric_limits<double>::infinity();
            double roundoff=0;
            const double padding=samplePadding+std::abs(double(bias[index].Y))*Detail::RowLength(matrix,row);
            for(std::size_t corner=0;corner<8;++corner) {
                const auto point=Detail::SliceCorner(inverseView,aspect,perspective,tangent,orthoHeight,
                    nearDepth,farDepth,corner);
                const double x=matrix(row,0)*point.X,y=matrix(row,1)*point.Y,z=matrix(row,2)*point.Z;
                const double clip=x+y+z+matrix(row,3);
                const double guard=64*std::numeric_limits<float>::epsilon()*
                    (std::abs(x)+std::abs(y)+std::abs(z)+std::abs(double(matrix(row,3)))+1);
                if(!std::isfinite(clip)||!std::isfinite(padding+guard))return false;
                roundoff=std::max(roundoff,guard);
                bounds.Minimum[row]=std::min(bounds.Minimum[row],clip-padding-guard);
                bounds.Maximum[row]=std::max(bounds.Maximum[row],clip+padding+guard);
            }
            if(radial){
                // A receiver must also be within the outer sphere. Keep the
                // full previous-shell blend band, normal offset and PCF taps.
                const auto coefficient=[&](unsigned column){
                    return double(matrix(row,0))*inverseView(0,column)+double(matrix(row,1))*inverseView(1,column)+
                        double(matrix(row,2))*inverseView(2,column);
                };
                const Detail::Point axis{coefficient(0),coefficient(1),coefficient(2)};
                const double center=coefficient(3)+matrix(row,3);
                const double margin=padding+roundoff*condition;
                const double low=center-farDepth*Detail::ConeSupport(axis*(-1),tangent*aspect,tangent)-margin;
                const double high=center+farDepth*Detail::ConeSupport(axis,tangent*aspect,tangent)+margin;
                if(!std::isfinite(low)||!std::isfinite(high))return false;
                bounds.Minimum[row]=std::max(bounds.Minimum[row],low);
                bounds.Maximum[row]=std::min(bounds.Maximum[row],high);
                if(bounds.Minimum[row]>bounds.Maximum[row])return false;
            }
        }
    }
    return true;
}

inline int WrapShadowTexel(int pixel,int tile) {
    const int wrapped=pixel%tile;
    return wrapped<0?wrapped+tile:wrapped;
}

// The same world position must still address the same physical texel and
// store the same depth. Reject anything beyond a small integer translation.
inline bool TryShadowScroll(const Mat4& previous,const Mat4& current,std::uint32_t tile,int& x,int& y) {
    if(tile<8||tile>32768)return false;
    if(previous(3,0)!=0||previous(3,1)!=0||previous(3,2)!=0||previous(3,3)!=1)return false;
    for(std::size_t column=0;column<4;++column) {
        if(previous(2,column)!=current(2,column)||previous(3,column)!=current(3,column)||
            (column<3&&(previous(0,column)!=current(0,column)||previous(1,column)!=current(1,column))))return false;
    }
    const double limit=tile/4.0;
    const double deltaX=(double(current(0,3))-previous(0,3))*tile*.5;
    const double deltaY=(double(previous(1,3))-current(1,3))*tile*.5;
    if(!(std::fabs(deltaX)<=limit&&std::fabs(deltaY)<=limit))return false;
    const auto roundedX=std::round(deltaX),roundedY=std::round(deltaY);
    // Snapped world projections are stored as floats; keep well below a pixel.
    if(std::fabs(deltaX-roundedX)>.001||std::fabs(deltaY-roundedY)>.001)return false;
    x=static_cast<int>(roundedX);y=static_cast<int>(roundedY);
    return true;
}

// Retaining a map is safe while each of the current camera's receiver slices
// fits inside its old light tile and depth range, including the shader's offset.
inline std::uint32_t CoveredCascades(const FrameCamera& camera,float aspect,const Mat4* projection,const float* splits,
    std::uint32_t count,std::uint32_t tile,float normalBias,float filterRadius) {
    Mat4 inverseView;
    if(!RuntimeMath::TryInverseAffine(camera.View,inverseView))return 0;
    const bool perspective=camera.Projection.Projection==CameraProjection::Perspective;
    const bool radial=UsesRadialCascades(camera,count);
    const auto eye=Detail::World(inverseView,0,0,0);
    const double tangent=perspective?std::tan(double(camera.Projection.VerticalFovRadians)*.5):0;
    const double xyLimit=1-2*(double(normalBias)+filterRadius)/tile;
    double nearDepth=camera.Projection.NearPlane;
    std::uint32_t covered=0;
    for(std::uint32_t cascade=0;cascade<count;++cascade) {
        const auto& matrix=projection[cascade];
        const double worldTexel=2/(Detail::RowLength(matrix,0)*tile);
        const double zMargin=normalBias*worldTexel*Detail::RowLength(matrix,2);
        const double farDepth=splits[cascade];
        bool inside=true;
        if(radial) {
            // A cached map can serve any look direction while the full receiver
            // sphere remains within its old XY tile and its fitted Z interval.
            for(std::size_t row=0;row<3;++row) {
                const double center=matrix(row,0)*eye.X+matrix(row,1)*eye.Y+matrix(row,2)*eye.Z+matrix(row,3);
                const double extent=farDepth*Detail::RowLength(matrix,row);
                if(row<2)inside &= std::abs(center)+extent<=xyLimit;
                else inside &= center-extent>=zMargin && center+extent<=1-zMargin;
            }
        } else for(std::size_t index=0;index<8;++index) {
            const auto p=Detail::SliceCorner(inverseView,aspect,perspective,tangent,
                camera.Projection.OrthographicHeight,nearDepth,farDepth,index);
            const auto clip=[&](std::size_t row){
                return matrix(row,0)*p.X+matrix(row,1)*p.Y+matrix(row,2)*p.Z+matrix(row,3);
            };
            const double z=clip(2);
            if(!(std::fabs(clip(0))<=xyLimit&&std::fabs(clip(1))<=xyLimit&&z>=zMargin&&z<=1-zMargin)) {
                inside=false;
                break;
            }
        }
        if(inside)covered|=std::uint32_t{1}<<cascade;
        nearDepth=farDepth;
    }
    return covered;
}

// Multi-cascade perspective shadows use concentric receiver spheres around
// the eye. A yaw/pitch changes neither the partition nor the light texel grid.
// Single-cascade and orthographic shadows fit the camera depth slice.
// Automatic perspective splits blend logarithmic and uniform distances equally;
// orthographic splits are uniform. Manual splits are fractions of the effective
// range. Camera projection is limited by shadowDistance, never extended.
//
// casterWorldBounds must include candidate casters outside the camera frustum:
// a directional shadow may enter the view from an invisible caster. Bounds
// whose light-space XY projection intersects a slice extend its depth fit.
// Their XY position cannot affect the stable receiver fit. Supply all relevant
// active casting layers, then cull actual draws against each resulting matrix.
// A masked slice still reports its near/far split; its projection is left unset.
// Empty caster input is valid. Invalid input leaves output unchanged.
inline bool Build(const FrameCamera& camera,float aspect,Vector3 towardsLight,float shadowDistance,
    std::uint32_t cascadeCount,std::uint32_t tileResolution,const Bounds* casterWorldBounds,
    std::size_t casterCount,CascadeSet& output,double receiverFitScale=1,const Mat4* retainedXY=nullptr,
    std::uint32_t fitMask=0xF,const std::array<float,3>& cascadeSplits={},float filterRadius=1.0f,
    float normalBias=0,Vector3d gridOrigin={},CasterDepthCache* retainedCasters=nullptr) {
    if(!RuntimeMath::IsFinite(gridOrigin)||!IsValidShadowCascadeSplits(cascadeCount,cascadeSplits)||tileResolution<8||tileResolution>32768||
       !std::isfinite(aspect)||aspect<=0||!std::isfinite(shadowDistance)||
       !std::isfinite(receiverFitScale)||receiverFitScale<1||!(filterRadius>=0&&filterRadius<=2.5f)||
       !(normalBias>=0&&std::isfinite(normalBias))||
       (casterCount&&!casterWorldBounds))return false;
    const auto& projection=camera.Projection;
    const bool perspective=projection.Projection==CameraProjection::Perspective;
    if(!perspective&&projection.Projection!=CameraProjection::Orthographic)return false;
    if(!std::isfinite(projection.NearPlane)||!std::isfinite(projection.FarPlane)||
       projection.NearPlane<0||(perspective&&projection.NearPlane==0)||
       projection.FarPlane<=projection.NearPlane)return false;
    const double nearDepth=projection.NearPlane;
    const double farDepth=std::min(double(projection.FarPlane),double(shadowDistance));
    if(farDepth<=nearDepth)return false;
    double tangent=0,orthoHeight=projection.OrthographicHeight;
    if(perspective) {
        if(!std::isfinite(projection.VerticalFovRadians)||projection.VerticalFovRadians<=0||
           projection.VerticalFovRadians>=Pi)return false;
        tangent=std::tan(double(projection.VerticalFovRadians)*.5);
    }else if(!std::isfinite(orthoHeight)||orthoHeight<=0)return false;
    Mat4 inverseView;
    if(!RuntimeMath::TryInverseAffine(camera.View,inverseView))return false;
    Vector3 light,right,up;
    if(!towardsLight.TryNormalize(light))return false;
    const Vector3 referenceUp=std::fabs(light.Y)>.99f?Vector3{0,0,1}:Vector3{0,1,0};
    if(!referenceUp.Cross(-light).TryNormalize(right))return false;
    up=(-light).Cross(right);
    const auto valid=[](const Bounds& bound) {
        return RuntimeMath::IsFinite(bound.Center)&&RuntimeMath::IsFinite(bound.Extents)&&
            bound.Extents.X>=0&&bound.Extents.Y>=0&&bound.Extents.Z>=0;
    };
    for(std::size_t index=0;index<casterCount;++index)if(!valid(casterWorldBounds[index]))return false;
    if(retainedCasters&&!retainedCasters->Validated) {
        // Validation follows the same ownership as the cached projection.
        // An earlier range can move the remaining copies to new offsets
        // without changing any of their bounds. Check new data only.
        auto& cache=*retainedCasters;
        std::size_t first=0;
        for(std::size_t i=0;i<cache.Used;++i) {
            auto& range=cache.Ranges[i];
            if(range.First!=first||range.Count>cache.World.size()-first)return false;
            const auto end=first+range.Count;
            if(!range.Validated) {
                for(auto j=first;j<end;++j)if(!valid(cache.World[j]))return false;
                range.Validated=true;
            }
            first=end;
        }
        for(;first<cache.World.size();++first)if(!valid(cache.World[first]))return false;
        retainedCasters->Validated=true;
    }
    if(retainedCasters&&retainedCasters->Used) {
        auto& cache=*retainedCasters;
        const bool same=cache.Direction.X==light.X&&cache.Direction.Y==light.Y&&cache.Direction.Z==light.Z;
        cache.Direction=light;
        // Precompute extrema in the same double-precision basis as extend().
        // They are independent of camera position, atlas size and split count.
        constexpr double infinity=std::numeric_limits<double>::infinity();
        for(std::size_t i=0;i<cache.Used;++i) {
            auto& range=cache.Ranges[i];
            if(range.Count<8||(same&&range.Projected))continue;
            range.MinX=range.MinY=range.MinZ=infinity;
            range.MaxX=range.MaxY=range.MaxZ=-infinity;
            range.ExtentX=range.ExtentY=0;
            for(auto j=range.First;j<range.First+range.Count;++j) {
                const auto& bound=cache.World[j];
                const Detail::Point point{bound.Center.X,bound.Center.Y,bound.Center.Z};
                const double x=Detail::Dot(right,point),y=Detail::Dot(up,point);
                const double z=Detail::Dot(light,point),extent=Detail::Extent(light,bound.Extents);
                range.MinX=std::min(range.MinX,x);range.MaxX=std::max(range.MaxX,x);
                range.MinY=std::min(range.MinY,y);range.MaxY=std::max(range.MaxY,y);
                range.ExtentX=std::max(range.ExtentX,Detail::Extent(right,bound.Extents));
                range.ExtentY=std::max(range.ExtentY,Detail::Extent(up,bound.Extents));
                range.MinZ=std::min(range.MinZ,z-extent);range.MaxZ=std::max(range.MaxZ,z+extent);
            }
            range.Projected=true;
        }
    }
    CascadeSet result;result.Count=cascadeCount;
    const bool radial=UsesRadialCascades(camera,cascadeCount);
    const bool manualSplits=cascadeSplits[0]!=0;
    double sliceNear=nearDepth;
    for(std::uint32_t cascade=0;cascade<cascadeCount;++cascade) {
        const bool finalCascade=cascade+1==cascadeCount;
        const double fraction=manualSplits&&!finalCascade?cascadeSplits[cascade]:double(cascade+1)/cascadeCount;
        const double uniform=nearDepth+(farDepth-nearDepth)*fraction;
        const double sliceFar=finalCascade?farDepth:
            (perspective&&!manualSplits?.5*(uniform+nearDepth*std::pow(farDepth/nearDepth,fraction)):uniform);
        auto& entry=result.Entries[cascade];
        if(!Detail::Float(sliceNear,entry.NearDepth)||!Detail::Float(sliceFar,entry.FarDepth)||entry.FarDepth<=entry.NearDepth)return false;
        if(!(fitMask&(std::uint32_t{1}<<cascade))) {
            sliceNear=sliceFar;
            continue;
        }
        std::array<Detail::Point,8> corners{};
        Detail::Point center;
        double receiverExtent=sliceFar;
        if(radial)center=Detail::World(inverseView,0,0,0);
        else {
            for(std::size_t index=0;index<corners.size();++index) {
                corners[index]=Detail::SliceCorner(inverseView,aspect,perspective,tangent,orthoHeight,sliceNear,sliceFar,index);
                if(!Detail::Finite(corners[index]))return false;
                center=center+corners[index]*(1.0/8.0);
            }
            double radiusSquared=0;
            for(const auto corner:corners){const auto d=corner-center;radiusSquared=std::max(radiusSquared,d.X*d.X+d.Y*d.Y+d.Z*d.Z);}
            receiverExtent=std::sqrt(radiusSquared);
        }
        // Quantization removes rotation/translation rounding noise from the fit.
        // Leave room for center snapping and the PCF footprint. Retain the
        // minimum two-texel padding for hard and low quality.
        // Allow the eye to move within the larger cached volume between fits,
        // particularly when a third-person camera orbits a stationary player.
        const double receiverRadius=std::max(1.0/16.0,std::ceil(receiverExtent*receiverFitScale*16.0)/16.0);
        const auto* previous=retainedXY?&retainedXY[cascade]:nullptr;
        const double border=1+std::max(1.0,double(filterRadius))+(radial?normalBias:0);
        if(2*border>=tileResolution)return false;
        const double radius=previous?1/Detail::RowLength(*previous,0):receiverRadius*tileResolution/(tileResolution-2*border);
        const double texel=radius*2/tileResolution;
        if(!std::isfinite(radius)||!std::isfinite(texel)||texel<=0)return false;
        // The texel grid belongs to the light. Changing the camera's render
        // origin must not change its phase or move a stationary shadow edge.
        const auto snap=[&](Vector3 axis) {
            const double phase=std::remainder(gridOrigin.Dot(axis),texel);
            return phase+std::round((Detail::Dot(axis,center)-phase)/texel)*texel;
        };
        const double centerX=previous?-(*previous)(0,3)*radius:snap(right);
        const double centerY=previous?-(*previous)(1,3)*radius:snap(up);
        double minimumZ,maximumZ;
        if(radial) {
            // Reuse must remain valid in light depth as well as in atlas XY.
            const double eyeDepth=Detail::Dot(light,center);
            minimumZ=eyeDepth-receiverRadius;
            maximumZ=eyeDepth+receiverRadius;
        }else{
            minimumZ=std::numeric_limits<double>::infinity();maximumZ=-minimumZ;
            for(const auto corner:corners){const double z=Detail::Dot(light,corner);minimumZ=std::min(minimumZ,z);maximumZ=std::max(maximumZ,z);}
        }
        const auto extend=[&](const Bounds& bound,double& low,double& high) {
            const Detail::Point point{bound.Center.X,bound.Center.Y,bound.Center.Z};
            if(std::fabs(Detail::Dot(right,point)-centerX)>radius+Detail::Extent(right,bound.Extents)||
               std::fabs(Detail::Dot(up,point)-centerY)>radius+Detail::Extent(up,bound.Extents))return;
            const double z=Detail::Dot(light,point),extent=Detail::Extent(light,bound.Extents);
            low=std::min(low,z-extent);high=std::max(high,z+extent);
        };
        for(std::size_t index=0;index<casterCount;++index)extend(casterWorldBounds[index],minimumZ,maximumZ);
        if(retainedCasters) {
            auto& saved=retainedCasters->Slices[cascade];
            if(saved.Radius!=radius||saved.CenterX!=centerX||saved.CenterY!=centerY||
               saved.Direction.X!=light.X||saved.Direction.Y!=light.Y||saved.Direction.Z!=light.Z) {
                constexpr double infinity=std::numeric_limits<double>::infinity();
                saved={light,centerX,centerY,radius,infinity,-infinity};
                if(!retainedCasters->Used)
                    for(const auto& bound:retainedCasters->World)extend(bound,saved.Minimum,saved.Maximum);
                for(std::size_t i=0;i<retainedCasters->Used;++i) {
                    const auto& r=retainedCasters->Ranges[i];
                    if(r.Projected) {
                        // A whole group can be rejected only when even the
                        // largest extent cannot reach the receiver square.
                        if(r.MinX-centerX>radius+r.ExtentX||centerX-r.MaxX>radius+r.ExtentX||
                           r.MinY-centerY>radius+r.ExtentY||centerY-r.MaxY>radius+r.ExtentY)continue;
                        // If all centres are inside, every bound contributes.
                        if(r.MaxX-centerX<=radius&&centerX-r.MinX<=radius&&
                           r.MaxY-centerY<=radius&&centerY-r.MinY<=radius) {
                            saved.Minimum=std::min(saved.Minimum,r.MinZ);
                            saved.Maximum=std::max(saved.Maximum,r.MaxZ);
                            continue;
                        }
                    }
                    for(auto j=r.First;j<r.First+r.Count;++j)
                        extend(retainedCasters->World[j],saved.Minimum,saved.Maximum);
                }
            }
            minimumZ=std::min(minimumZ,saved.Minimum);
            maximumZ=std::max(maximumZ,saved.Maximum);
        }
        // A moving receiver can use the XY guard band while advancing toward
        // or away from the sun. Keep corresponding slack in the cached depth.
        const double padding=std::max(1.0,texel*std::max(2.0,radial?double(normalBias):0.0))+(receiverFitScale-1)*radius;
        const double depthRange=maximumZ-minimumZ+padding*2;
        const double lightEyeZ=maximumZ+padding;
        const auto snappedCenter=Detail::Point{right.X,right.Y,right.Z}*centerX+
            Detail::Point{up.X,up.Y,up.Z}*centerY+Detail::Point{light.X,light.Y,light.Z}*Detail::Dot(light,center);
        if(!Detail::Float(radius,entry.Radius)||!Detail::Float(texel,entry.WorldUnitsPerTexel)||
           !Detail::Float(depthRange,entry.DepthRange)||entry.DepthRange<=0||
           !Detail::Float(snappedCenter.X,entry.Center.X)||!Detail::Float(snappedCenter.Y,entry.Center.Y)||
           !Detail::Float(snappedCenter.Z,entry.Center.Z))return false;
        // Compose orthographic * view directly in double. This avoids a large
        // translated light-eye intermediate before fitting world coordinates.
        Mat4 matrix;
        const double rows[3][4]={{right.X/radius,right.Y/radius,right.Z/radius,-centerX/radius},
            {up.X/radius,up.Y/radius,up.Z/radius,-centerY/radius},
            {-light.X/depthRange,-light.Y/depthRange,-light.Z/depthRange,lightEyeZ/depthRange}};
        for(std::size_t row=0;row<3;++row)for(std::size_t column=0;column<4;++column)
            if(!Detail::Float(rows[row][column],matrix(row,column)))return false;
        if(previous)for(std::size_t row=0;row<2;++row)for(std::size_t column=0;column<4;++column)
            matrix(row,column)=(*previous)(row,column);
        if(!RuntimeMath::IsFinite(matrix))return false;
        entry.ViewProjection=matrix;
        sliceNear=sliceFar;
    }
    output=result;return true;
}
}
