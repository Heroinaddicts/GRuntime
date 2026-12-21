#pragma once
#include "Mat4.h"
#include "Vector3.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace GRuntime {

// CPU distances are in metres. Vectors describe displacements, points describe
// positions. Subtract world-space positions before converting them for the GPU.
struct Vector3d {
    double X = 0, Y = 0, Z = 0;
    constexpr Vector3d() = default;
    constexpr Vector3d(double x, double y, double z) : X(x), Y(y), Z(z) {}
    constexpr Vector3d(Vector3 value) : Vector3d(value.X, value.Y, value.Z) {}
    constexpr bool operator==(const Vector3d&) const = default;
    constexpr Vector3d operator+(Vector3d v) const { return {X+v.X, Y+v.Y, Z+v.Z}; }
    constexpr Vector3d operator-(Vector3d v) const { return {X-v.X, Y-v.Y, Z-v.Z}; }
    constexpr Vector3d operator-() const { return {-X,-Y,-Z}; }
    constexpr Vector3d operator*(double s) const { return {X*s,Y*s,Z*s}; }
    constexpr Vector3d operator/(double s) const { return {X/s,Y/s,Z/s}; }
    constexpr double Dot(Vector3d v) const { return X*v.X + Y*v.Y + Z*v.Z; }
    constexpr Vector3d Cross(Vector3d v) const { return {Y*v.Z-Z*v.Y,Z*v.X-X*v.Z,X*v.Y-Y*v.X}; }
    double Length() const { return std::hypot(X,Y,Z); }
    bool TryNormalize(Vector3d& output) const {
        if (!std::isfinite(X) || !std::isfinite(Y) || !std::isfinite(Z)) return false;
        const double largest = std::max({std::fabs(X),std::fabs(Y),std::fabs(Z)});
        if (largest == 0) return false;
        const Vector3d scaled = *this / largest;
        output = scaled / std::sqrt(scaled.Dot(scaled));
        return true;
    }
};
constexpr Vector3d operator*(double s, Vector3d v) { return v*s; }

struct WorldPoint {
    double X = 0, Y = 0, Z = 0;
    constexpr bool operator==(const WorldPoint&) const = default;
    constexpr WorldPoint operator+(Vector3d v) const { return {X+v.X,Y+v.Y,Z+v.Z}; }
    constexpr WorldPoint operator-(Vector3d v) const { return {X-v.X,Y-v.Y,Z-v.Z}; }
    constexpr Vector3d operator-(WorldPoint p) const { return {X-p.X,Y-p.Y,Z-p.Z}; }
};

struct WorldBounds {
    WorldPoint Center;
    Vector3d Extents;
    constexpr WorldPoint Min() const { return Center-Extents; }
    constexpr WorldPoint Max() const { return Center+Extents; }
};

struct WorldRay {
    WorldPoint Origin;
    Vector3d Direction{0,0,-1}; // Unit direction; distance is in metres.
    constexpr WorldPoint GetPoint(double distance) const { return Origin + Direction*distance; }
};

struct Vector4d {
    double X=0, Y=0, Z=0, W=0;
    constexpr Vector4d() = default;
    constexpr Vector4d(double x,double y,double z,double w) : X(x),Y(y),Z(z),W(w) {}
    constexpr Vector4d(Vector4 v) : Vector4d(v.X,v.Y,v.Z,v.W) {}
};

struct Mat4d {
    // Column-major, column vectors, same indexing and multiplication order as Mat4.
    double Data[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    constexpr Mat4d() = default;
    constexpr Mat4d(const Mat4& value) {
        for (std::size_t i=0;i<16;++i) Data[i]=value.Data[i];
    }
    constexpr double& operator()(std::size_t row, std::size_t column) { return Data[column*4+row]; }
    constexpr double operator()(std::size_t row, std::size_t column) const { return Data[column*4+row]; }
    constexpr Mat4d operator*(const Mat4d& rhs) const {
        Mat4d result;
        for (std::size_t c=0;c<4;++c) {
            for (std::size_t r=0;r<4;++r) {
                result(r,c)=(*this)(r,0)*rhs(0,c)+(*this)(r,1)*rhs(1,c)
                           +(*this)(r,2)*rhs(2,c)+(*this)(r,3)*rhs(3,c);
            }
        }
        return result;
    }
    constexpr WorldPoint Translation() const { return {Data[12],Data[13],Data[14]}; }
    constexpr Vector4d operator*(Vector4d v) const {
        return {Data[0]*v.X+Data[4]*v.Y+Data[8]*v.Z+Data[12]*v.W,
                Data[1]*v.X+Data[5]*v.Y+Data[9]*v.Z+Data[13]*v.W,
                Data[2]*v.X+Data[6]*v.Y+Data[10]*v.Z+Data[14]*v.W,
                Data[3]*v.X+Data[7]*v.Y+Data[11]*v.Z+Data[15]*v.W};
    }
    constexpr Vector3d TransformVector(Vector3d v) const {
        return {Data[0]*v.X+Data[4]*v.Y+Data[8]*v.Z,
                Data[1]*v.X+Data[5]*v.Y+Data[9]*v.Z,
                Data[2]*v.X+Data[6]*v.Y+Data[10]*v.Z};
    }
    // Applies an affine transformation to a point (homogeneous w=1).
    constexpr WorldPoint TransformPoint(WorldPoint p) const {
        return Translation()+TransformVector({p.X,p.Y,p.Z});
    }
};
constexpr Mat4d operator*(const Mat4& lhs, const Mat4d& rhs) { return Mat4d(lhs)*rhs; }

namespace RuntimeMath {
inline bool IsFinite(Vector3d v) { return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z); }
inline bool IsFinite(WorldPoint p) { return std::isfinite(p.X) && std::isfinite(p.Y) && std::isfinite(p.Z); }
inline bool IsFinite(const Mat4d& m) {
    for (double v:m.Data) if (!std::isfinite(v)) return false;
    return true;
}
// Checked float conversion for already-local data. On failure preserve output.
inline bool TryNarrow(double value, float& output) {
    if (!std::isfinite(value) || std::fabs(value)>std::numeric_limits<float>::max()) return false;
    output=static_cast<float>(value);
    return true;
}
inline bool TryNarrow(Vector3d value, Vector3& output) {
    Vector3 result;
    if (!TryNarrow(value.X,result.X) || !TryNarrow(value.Y,result.Y) || !TryNarrow(value.Z,result.Z)) return false;
    output=result;
    return true;
}
inline bool TryNarrow(const Mat4d& value, Mat4& output) {
    Mat4 result;
    for (std::size_t i=0;i<16;++i) if (!TryNarrow(value.Data[i],result.Data[i])) return false;
    output=result;
    return true;
}
}
}
