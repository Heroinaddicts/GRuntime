#pragma once
#include "Api/Math/WorldMath.h"
#include "Api/Math/Vector3.h"
#include <cmath>
#include <limits>

namespace GRuntime::RenderFrustum {
// Canonical Runtime clip space: -w <= x,y <= w and 0 <= z <= w.
// A box is rejected only when its complete affine image is outside one plane.
// All calculations use double and a float-scale guard band; uncertain/invalid
// inputs are retained. No viewport or scene state is stored between frames.
struct Box {
    double Center[4]{};
    double Axis[3][4]{};
    double Magnitude[4]{};
    bool Valid=false;
    Box()=default;
    Box(Vector3 minimum,Vector3 maximum,const Mat4d& model,double horizontalPadding=0) {
        for(double value:model.Data)if(!std::isfinite(value))return;
        const double low[]={minimum.X,minimum.Y,minimum.Z},high[]={maximum.X,maximum.Y,maximum.Z};
        double center[3],extent[3];
        for(std::size_t axis=0;axis<3;++axis) {
            if(!std::isfinite(low[axis])||!std::isfinite(high[axis])||low[axis]>high[axis])return;
            center[axis]=(low[axis]+high[axis])*.5;
            extent[axis]=(high[axis]-low[axis])*.5;
        }
        for(std::size_t row=0;row<4;++row) {
            Center[row]=model(row,3);
            Magnitude[row]=std::fabs(Center[row]);
            for(std::size_t column=0;column<3;++column) {
                const double coefficient=model(row,column);
                Center[row]+=coefficient*center[column];
                Axis[column][row]=coefficient*extent[column];
                Magnitude[row]+=std::fabs(coefficient)*(std::fabs(center[column])+extent[column]);
            }
        }
        Valid=true;
        if(horizontalPadding>0)ExpandHorizontal(horizontalPadding);
    }
    // Wind can shear in either world X/Z direction. Enclose the affine
    // image in world axes before adding that motion, including for tilted,
    // mirrored and non-uniformly scaled parents.
    void ExpandHorizontal(double padding) {
        if(!Valid||padding<=0)return;
        if(!std::isfinite(padding)||Axis[0][3]!=0||Axis[1][3]!=0||Axis[2][3]!=0) {
            Valid=false;
            return;
        }
        for(unsigned i=0;i<3;++i) {
            const double extra=i==1?0:padding;
            const double extent=std::abs(Axis[0][i])+std::abs(Axis[1][i])+std::abs(Axis[2][i]);
            Axis[0][i]=Axis[1][i]=Axis[2][i]=0;
            Axis[i][i]=extent+extra;
            Magnitude[i]+=extra;
        }
    }
};
class Frustum {
public:
    explicit Frustum(const Mat4& viewProjection,double left=-1,double right=1,double bottom=-1,double top=1) {
        if(!std::isfinite(left)||!std::isfinite(right)||!std::isfinite(bottom)||!std::isfinite(top)||
           left>right||bottom>top)_Valid=false;
        for(float value:viewProjection.Data)if(!std::isfinite(value))_Valid=false;
        // Restrict just XY for a subregion of the projected image. The near
        // and far planes still include the complete light-space depth range.
        const double offsets[]{-left,right,-bottom,top,0.,1.};
        for(std::size_t plane=0;plane<6;++plane)for(std::size_t column=0;column<4;++column) {
            if(plane==4)_Planes[plane][column]=viewProjection(2,column);
            else {
                const std::size_t row=plane==5?2:plane/2;
                const double sign=plane==5||plane%2?-1.0:1.0;
                _Planes[plane][column]=offsets[plane]*viewProjection(3,column)+sign*viewProjection(row,column);
            }
            _AbsolutePlanes[plane][column]=std::fabs(_Planes[plane][column]);
        }
    }
    bool Intersects(Vector3 minimum,Vector3 maximum,const Mat4d& model) const {
        return Intersects(Box(minimum,maximum,model));
    }
    bool Intersects(const Box& box) const {
        if(!_Valid||!box.Valid)return true;
        // Project the cached center and half axes. Support remains exact for
        // nonorthogonal, scaled or mirrored transforms.
        for(std::size_t index=0;index<6;++index) {
            const auto& plane=_Planes[index];
            const double distance=Dot(plane,box.Center);
            // The radius is a sum of absolute values. A centre on the
            // inside needs no projection of the three supporting axes.
            if(distance>=0)continue;
            const double radius=std::fabs(Dot(plane,box.Axis[0]))+std::fabs(Dot(plane,box.Axis[1]))+
                std::fabs(Dot(plane,box.Axis[2]));
            if(distance+radius>=0)continue;
            const double magnitude=Dot(_AbsolutePlanes[index],box.Magnitude);
            const double guard=32.0*std::numeric_limits<float>::epsilon()*(magnitude+radius+1.0);
            if(distance+radius < -guard)return false;
        }
        return true;
    }
private:
    static double Dot(const double* left,const double* right) {
        return left[0]*right[0]+left[1]*right[1]+left[2]*right[2]+left[3]*right[3];
    }
    double _Planes[6][4]{};
    double _AbsolutePlanes[6][4]{};
    bool _Valid=true;
};
}
