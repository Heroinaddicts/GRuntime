#pragma once
#include "Api/RuntimeResourceApi.h"
#include "Api/RuntimeVegetationEffectsApi.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace GRuntime::VegetationCoverage {
// Mirror the fixed 8x8 Bayer ranks in Preview.hlsl. The two halves of a
// transition use the same integer threshold, including at exact endpoints.
inline unsigned Rank(unsigned x,unsigned y) {
    const unsigned a=x^y;
    return ((a&1)<<5)|((y&1)<<4)|((a&2)<<2)|((y&2)<<1)|((a&4)>>1)|((y&4)>>2);
}
inline bool Keep(unsigned rank,unsigned fade) {
    return fade<64?rank>=fade:rank<fade-64;
}
inline float Smooth(float t) {
    t=std::clamp(t,0.f,1.f);
    return t*t*(3-2*t);
}
inline float WindPhase(WorldPoint root) {
    return float(std::remainder(root.X*.37+root.Z*.23,2*std::numbers::pi));
}
inline Vector4 Wind(const VegetationEffectsSettings& s,float elapsed) {
    if(s.WindStrength==0)return {};
    const double time=s.UseFixedTime?s.FixedTimeSeconds:double(elapsed);
    // Reduce time before multiplying to keep long-running or fixed-time
    // captures stable, including large or negative elapsed values.
    const auto cycles=s.WindSpeed==0?0.:std::remainder(time,1./s.WindSpeed)*s.WindSpeed;
    const float factor=s.WindStrength/std::hypot(s.WindDirection.X,s.WindDirection.Y);
    return {s.WindDirection.X*factor,s.WindDirection.Y*factor,float(cycles*2*std::numbers::pi),1};
}
// A coherent shear about the plant root keeps all authored parts and LODs
// joined. Match the vertex shader, including the second harmonic.
inline Mat4d WindModel(Mat4d model,WorldPoint root,Vector4 wind) {
    if(wind.W==0)return model;
    const float phase=WindPhase(root);
    const float sway=.8f*std::sin(wind.Z+phase)+.2f*std::sin(2*wind.Z-phase);
    for(unsigned column=0;column<4;++column) {
        const double height=model(1,column)-(column==3?root.Y:0.);
        model(0,column)+=height*(sway*wind.X);
        model(2,column)+=height*(sway*wind.Y);
    }
    return model;
}
// The side normals of a baked fan can deviate slightly from exact sectors.
// Count distinct authored directions once, then align the uniform sectors
// to their circular mean. Opposite directions are different atlas images.
inline float CardMode(const MeshRenderData& mesh) {
    constexpr auto tau=2*std::numbers::pi_v<float>;
    Vector2 axes[32];
    unsigned count=0;
    for(unsigned i=0;i<mesh.VertexCount;++i) {
        Vector3 n;
        std::memcpy(&n,mesh.Bytes.data()+std::size_t(i)*mesh.VertexStride+mesh.NormalOffset,sizeof(n));
        if(n.Y>.5f)continue;
        const float len=std::hypot(n.X,n.Z);
        if(len<1e-6f)continue;
        const Vector2 axis{n.X/len,n.Z/len};
        unsigned j=0;
        for(;j<count;++j)if(axes[j].X*axis.X+axes[j].Y*axis.Y>.9999f)break;
        if(j<count)continue;
        if(count==32)return 2;
        axes[count++]=axis;
    }
    if(count<3)return 2; // Separate side meshes use crossed double-sided axes.
    float x=0,y=0;
    for(unsigned i=0;i<count;++i) {
        const float a=std::atan2(axes[i].X,axes[i].Y)*count;
        x+=std::cos(a);y+=std::sin(a);
    }
    return float(count)+.5f+.5f*std::atan2(y,x)/tau;
}
inline bool Card(unsigned rank,float mode,Vector3 normal,bool top,Vector3 toEye,float tilt,
                 Vector3 localNormal,Vector3 localToEye) {
    const float len=std::sqrt(toEye.X*toEye.X+toEye.Y*toEye.Y+toEye.Z*toEye.Z);
    const float elevation=std::min(len>1.e-6f?std::abs(toEye.Y)/len:1.f,tilt);
    const float upper=Smooth((elevation-.4f)/.4f);
    if(mode<2) {
        if(top)return upper>=.1f;
        const float alignment=std::abs(toEye.X*normal.X+toEye.Z*normal.Z)/std::max(1.e-6f,std::hypot(toEye.X,toEye.Z));
        return Smooth((alignment-.78532f)/(.975f-.78532f))*(1-Smooth((elevation-.4f)/.6f))>=.1f;
    }
    const float r=(float((rank*37+11)&63)+.5f)/64;
    if(top||r<upper)return top&&r<upper;
    const float count=std::floor(mode),scale=(count==2?4:count)/(2*std::numbers::pi_v<float>);
    const float phase=count==2?0:(mode-count-.5f)*2;
    const float angle=localToEye.X*localToEye.X+localToEye.Z*localToEye.Z>1.e-12f?
        std::atan2(localToEye.X,localToEye.Z):0;
    const float view=angle*scale-phase;
    const float face=std::floor(std::atan2(localNormal.X,localNormal.Z)*scale-phase+.5f);
    const float fraction=view-std::floor(view);
    const float split=upper+(1-upper)*Smooth(count==2?(fraction-.4f)*5:fraction);
    const float selected=std::floor(view)+(r<split?1.f:0.f);
    return std::remainder(face-selected,count)==0;
}
}
