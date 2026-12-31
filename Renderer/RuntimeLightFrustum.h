#pragma once
#include "Api/Math/WorldMath.h"
#include <cmath>

namespace GRuntime {
// A point or spot cannot contribute outside its range sphere. These planes
// use the actual clip transform, including an oblique reflection near plane.
// Keep the two terms of the guard separate before cancellation, just as in
// ClusterCompute.hlsl. No normalisation or divide by a near-zero W is needed.
class LightFrustum {
    struct Plane {
        double X,Y,Z,W,Support,GuardX,GuardY,GuardZ,GuardW;
    };
    Plane _Planes[6];
public:
    explicit LightFrustum(const Mat4& clip) {
        for(unsigned i=0;i<6;++i) {
            const auto axis=i/2;
            double p[4],guard[4];
            for(unsigned j=0;j<4;++j) {
                const double a=i==4?0:clip(3,j),b=clip(axis,j);
                p[j]=i%2?a-b:a+b;
                guard[j]=std::abs(a)+std::abs(b);
            }
            _Planes[i]={p[0],p[1],p[2],p[3],std::sqrt(p[0]*p[0]+p[1]*p[1]+p[2]*p[2]),
                        guard[0],guard[1],guard[2],guard[3]};
        }
    }
    bool Intersects(Vector3 center,float range) const {
        const double x=center.X,y=center.Y,z=center.Z;
        for(const auto& p:_Planes) {
            const double radius=range*p.Support;
            const double side=p.X*x+p.Y*y+p.Z*z+p.W+radius;
            if(side>=0)continue;
            const double guard=(p.GuardX*std::abs(x)+p.GuardY*std::abs(y)+p.GuardZ*std::abs(z)+p.GuardW+radius+1)*1e-5;
            if(side < -guard)return false;
        }
        return true;
    }
};
}
