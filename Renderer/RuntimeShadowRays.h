#pragma once
#include "RuntimeRenderSpace.h"
#include "Api/Math/TransformMath.h"

namespace GRuntime::RuntimeShadowMath {

// Additional narrow phase after light-space XY overlap. For a shadow tap to
// occlude, receiver depth minus caster depth must lie in [0,1] (non-negative
// depth bias, both samples inside the tile). The inverse light matrix maps
// this interval to a segment pointing AWAY from the light. Its swept box
// includes the caster, normal offset, tap footprint and rounding allowance.
class ReceiverRays {
public:
    void Prepare(const Mat4& view,const Mat4& light,double slopeX,double slopeY,double nearDepth,
        double inner,double outer,double normalBias,double tapPadding) {
        Enabled=false;
        Mat4d inverse;
        if(!RuntimeMath::TryInverseAffine(Mat4d(light),inverse)||!RuntimeMath::IsFinite(view)||
           !(slopeX>0&&slopeX<100&&slopeY>0&&slopeY<100&&outer>inner&&inner>=0&&
             nearDepth>0&&normalBias>=0&&tapPadding>0))return;
        const Mat4d ray=Mat4d(view)*inverse;
        Direction={ray(0,2),ray(1,2),ray(2,2)};
        const double length2=Direction.Dot(Direction);
        if(!(length2>0&&std::isfinite(length2)))return;
        for(unsigned i=0;i<3;++i) {
            Axis[i]={view(i,0),view(i,1),view(i,2)};
            AbsAxis[i]=Abs(Axis[i]);
            const double span=std::abs(ray(i,0))+std::abs(ray(i,1));
            // Include cancellation in the light/view translations and
            // quantization of each projected axis, including depth.
            Margin[i]=span*tapPadding+Axis[i].Length()*normalBias+
                Guard*(span+std::abs(ray(i,2))+std::abs(view(i,3))+std::abs(ray(i,3))+outer+1);
            if(!std::isfinite(Margin[i]))return;
        }
        Offset={view(0,3),view(1,3),view(2,3)};
        InverseLength2=1/length2;
        X=slopeX;Y=slopeY;Near=nearDepth;Inner2=inner*inner;Far=outer;
        Enabled=true;
    }
    bool MayReach(const Bounds& box) const {
        if(!Enabled||!RuntimeMath::IsFinite(box.Center)||!RuntimeMath::IsFinite(box.Extents)||
           box.Extents.X<0||box.Extents.Y<0||box.Extents.Z<0)return true;
        const Vector3d center=box.Center,extent=box.Extents;
        const Vector3d p=Offset+Vector3d{Axis[0].Dot(center),Axis[1].Dot(center),Axis[2].Dot(center)};
        const Vector3d padded=extent+(Abs(center)+extent)*Guard;
        const Vector3d r{AbsAxis[0].Dot(padded)+Margin[0],AbsAxis[1].Dot(padded)+Margin[1],AbsAxis[2].Dot(padded)+Margin[2]};
        // Clip only where the entire projected box is beyond a side plane.
        // Different box points may satisfy each inequality, which is safe.
        double lo=0,hi=1;
        const auto clip=[&](double distance,double slope) {
            // distance + t * slope <= 0
            if(slope>0)hi=std::min(hi,-distance/slope);
            else if(slope<0)lo=std::max(lo,-distance/slope);
            else if(distance>0)return false;
            return hi>=lo;
        };
        const auto d=Direction;
        if(!clip(p.Z-r.Z+Near,d.Z)||!clip(-p.Z-r.Z-Far,-d.Z)||
           !clip( p.X-r.X+X*(p.Z-r.Z), d.X+X*d.Z)||!clip(-p.X-r.X+X*(p.Z-r.Z),-d.X+X*d.Z)||
           !clip( p.Y-r.Y+Y*(p.Z-r.Z), d.Y+Y*d.Z)||!clip(-p.Y-r.Y+Y*(p.Z-r.Z),-d.Y+Y*d.Z))return false;
        // The maximum of a convex squared norm is reached at an endpoint.
        // The preceding cascade's blend band is part of this shell.
        const auto outsideInner=[&](double t) {
            const auto farthest=Abs(p+d*t)+r;
            return farthest.Dot(farthest)>=Inner2;
        };
        if(Inner2>0&&!outsideInner(lo)&&!outsideInner(hi))return false;
        // The centre line cannot get closer to the eye than this. Bound
        // the swept box by its circumscribed sphere for outer rejection.
        const auto closest=p+d*std::clamp(-p.Dot(d)*InverseLength2,lo,hi);
        const auto limit=Far+std::sqrt(r.Dot(r));
        return closest.Dot(closest)<=limit*limit;
    }
private:
    static Vector3d Abs(Vector3d v){return {std::abs(v.X),std::abs(v.Y),std::abs(v.Z)};}
    static constexpr double Guard=128.*std::numeric_limits<float>::epsilon();
    Vector3d Axis[3],AbsAxis[3],Offset,Direction;
    double Margin[3]{},X=0,Y=0,Near=0,Inner2=0,Far=0,InverseLength2=0;
    bool Enabled=false;
};
}
