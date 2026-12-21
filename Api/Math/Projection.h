#pragma once
#include <cmath>
#include "CoordinateSystem.h"
#include "WorldMath.h"

namespace GRuntime {
// 相机投影采用右手系、前方 -Z、NDC X/Y 为 [-1,1]。Reverse-Z 近面为 1，远面为 0。
// 失败不修改输出。宽高比使用实际渲染目标像素宽 / 高。
inline bool TryMakePerspective(float verticalFovRadians, float aspect, float nearPlane, float farPlane, Mat4& output) {
    if (!std::isfinite(verticalFovRadians) || verticalFovRadians <= 0 || verticalFovRadians >= Pi ||
        !std::isfinite(aspect) || aspect <= 0 || !std::isfinite(nearPlane) || nearPlane <= 0 ||
        !std::isfinite(farPlane) || farPlane <= nearPlane) return false;
    const double y = 1.0 / std::tan(static_cast<double>(verticalFovRadians) * 0.5);
    // Construct the small depth coefficient directly. Subtracting an already
    // rounded forward projection from 1 loses the very precision we need.
    const double z = static_cast<double>(nearPlane) / (static_cast<double>(farPlane) - nearPlane);
    Mat4 result;
    for (float& value : result.Data) value = 0.0f;
    result(0,0) = static_cast<float>(y / aspect);
    result(1,1) = static_cast<float>(y);
    result(2,2) = static_cast<float>(z);
    result(2,3) = static_cast<float>(z * farPlane);
    result(3,2) = -1.0f;
    if (result(0,0) <= 0.0f || result(1,1) <= 0.0f || result(2,2) <= 0.0f) return false;
    for (float value : result.Data) if (!std::isfinite(value)) return false;
    output = result;
    return true;
}

inline bool TryMakeOrthographic(float height, float aspect, float nearPlane, float farPlane, Mat4& output) {
    if (!std::isfinite(height) || height <= 0 || !std::isfinite(aspect) || aspect <= 0 ||
        !std::isfinite(nearPlane) || nearPlane < 0 || !std::isfinite(farPlane) || farPlane <= nearPlane) return false;
    Mat4 result;
    result(0,0) = static_cast<float>(2.0 / (static_cast<double>(height) * aspect));
    result(1,1) = static_cast<float>(2.0 / height);
    const double span = static_cast<double>(farPlane) - nearPlane;
    result(2,2) = static_cast<float>(1.0 / span);
    result(2,3) = static_cast<float>(farPlane / span);
    if (result(0,0) <= 0.0f || result(1,1) <= 0.0f || result(2,2) == 0.0f) return false;
    for (float value : result.Data) if (!std::isfinite(value)) return false;
    output = result;
    return true;
}

// Reconstruct positive axial distance (-view.z) from a canonical camera
// projection, before multiplying by View. Oblique planes also need pixel XY.
inline bool TryReconstructViewDepth(const Mat4& projection, double ndcDepth, double& viewDepth) {
    if (!(ndcDepth >= 0 && ndcDepth <= 1) || projection(2,0) != 0 || projection(2,1) != 0 ||
        projection(3,0) != 0 || projection(3,1) != 0) return false;
    const double denominator = projection(2,2) - ndcDepth * projection(3,2);
    if (!(denominator > 0) || !std::isfinite(denominator)) return false;
    const double result = (projection(2,3) - ndcDepth * projection(3,3)) / denominator;
    if (!std::isfinite(result) || result < 0) return false;
    viewDepth = result;
    return true;
}

// Unity 世界中的相机位置和观察目标 -> 右手相机视图空间（前方 -Z）。
// 这是 View 矩阵，不是对象的世界姿态；不要直接取逆后当成 Transform 旋转。
// 两者不能重合，up 不能平行于观察方向。
inline bool TryMakeLookAt(WorldPoint eye, WorldPoint target, Vector3d worldUp, Mat4d& output) {
    Vector3d forward, up, right;
    if (!(target-eye).TryNormalize(forward) || !worldUp.TryNormalize(up) ||
        !up.Cross(forward).TryNormalize(right)) return false;
    up=forward.Cross(right);
    const Vector3d offset=eye-WorldPoint{};
    Mat4d result;
    result(0,0)=right.X; result(0,1)=right.Y; result(0,2)=right.Z; result(0,3)=-right.Dot(offset);
    result(1,0)=up.X; result(1,1)=up.Y; result(1,2)=up.Z; result(1,3)=-up.Dot(offset);
    result(2,0)=-forward.X; result(2,1)=-forward.Y; result(2,2)=-forward.Z; result(2,3)=forward.Dot(offset);
    if (!RuntimeMath::IsFinite(result)) return false;
    output=result;
    return true;
}
inline bool TryMakeLookAt(Vector3 eye, Vector3 target, Vector3 worldUp, Mat4& output) {
    Mat4d view;
    return TryMakeLookAt({eye.X,eye.Y,eye.Z},{target.X,target.Y,target.Z},worldUp,view) &&
           RuntimeMath::TryNarrow(view,output);
}

enum class ClipDepthRange { ZeroToOne, MinusOneToOne };
// 后端适配按实际契约调用一次。Y 翻转若改变图元绕序，剔除设置也要对应调整。
inline Mat4 AdaptProjection(const Mat4& canonicalProjection, ClipDepthRange depth, bool flipY) {
    Mat4 result = canonicalProjection;
    for (std::size_t column = 0; column < 4; ++column) {
        if (depth == ClipDepthRange::MinusOneToOne) result(2,column) = 2.0f * canonicalProjection(2,column) - canonicalProjection(3,column);
        if (flipY) result(1,column) = -canonicalProjection(1,column);
    }
    return result;
}
}
