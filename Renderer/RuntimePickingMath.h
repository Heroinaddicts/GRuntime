#pragma once
#include "RuntimeMath.h"
#include <algorithm>
#include <limits>

namespace GRuntime::PickingMath {
// 射线变换与三角形相交用double，避免大/小比例父变换造成float中间溢出。
using Vector = Vector3d;

inline Vector Transform(const Mat4d& matrix,Vector value,double w) {
    return matrix.TransformVector(value)+(matrix.Translation()-WorldPoint{})*w;
}
inline WorldBounds TransformBounds(const Mat4d& model,Vector3 minimum,Vector3 maximum) {
    const auto center=(Vector3d(minimum)+maximum)*.5;
    const auto extent=(Vector3d(maximum)-minimum)*.5;
    const auto radius=[&](unsigned row) {
        return std::abs(model(row,0))*extent.X+std::abs(model(row,1))*extent.Y+std::abs(model(row,2))*extent.Z;
    };
    return {model.TransformPoint({center.X,center.Y,center.Z}),{radius(0),radius(1),radius(2)}};
}
inline bool IntersectBounds(Vector origin,Vector direction,Vector minimum,Vector maximum,double nearest) {
    double enter=0,exit=nearest;
    const auto intersectAxis=[&](double start,double delta,double low,double high) {
        // Leave room for the triangle edge tolerance and rounding when the ray
        // is transformed to local space, including flat bounds and edge hits.
        const double padding=1e-9*std::max({1.0,std::abs(low),std::abs(high),std::abs(start)});
        low-=padding;
        high+=padding;
        if(delta==0)return start>=low&&start<=high;
        double first=(low-start)/delta,last=(high-start)/delta;
        if(first>last)std::swap(first,last);
        enter=std::max(enter,first);
        exit=std::min(exit,last);
        return enter<=exit;
    };
    return intersectAxis(origin.X,direction.X,minimum.X,maximum.X)&&
        intersectAxis(origin.Y,direction.Y,minimum.Y,maximum.Y)&&
        intersectAxis(origin.Z,direction.Z,minimum.Z,maximum.Z);
}
inline bool Intersect(Vector origin,Vector direction,Vector a,Vector b,Vector c,double& distance,Vector* barycentric=nullptr) {
    const Vector first=b-a,second=c-a,p=direction.Cross(second);
    const double determinant=first.Dot(p);
    const double scale=std::sqrt(first.Dot(first)*second.Dot(second)*direction.Dot(direction));
    if(!std::isfinite(determinant)||!std::isfinite(scale)||scale==0||std::fabs(determinant)<=1e-12*scale) return false;
    const double inverse=1.0/determinant;
    const Vector from=origin-a;
    const double u=from.Dot(p)*inverse;
    if(u < -1e-10 || u > 1.0+1e-10) return false;
    const Vector q=from.Cross(first);
    const double v=direction.Dot(q)*inverse;
    if(v < -1e-10 || u+v > 1.0+1e-10) return false;
    const double t=second.Dot(q)*inverse;
    if(!std::isfinite(t)||t<0) return false;
    if(barycentric)*barycentric={1-u-v,u,v};
    distance=t;return true;
}
}
