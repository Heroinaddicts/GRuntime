#include "CameraComponent.h"
#include "ComponentFactory.h"
#include "TransformComponent.h"
#include "RuntimeMath.h"
#include <cmath>

namespace GRuntime {
CameraComponent::CameraComponent(IGameObject* owner)
    : BuiltinComponent<ICameraComponent>(owner, "GRuntime.Camera") {}
bool CameraComponent::SetSettings(const CameraSettings& value) {
    if ((value.Projection != CameraProjection::Perspective && value.Projection != CameraProjection::Orthographic) ||
        !std::isfinite(value.VerticalFovRadians) || value.VerticalFovRadians <= 0 || value.VerticalFovRadians >= Pi ||
        !std::isfinite(value.OrthographicHeight) || value.OrthographicHeight <= 0 ||
        !std::isfinite(value.NearPlane) || value.NearPlane < 0 ||
        (value.Projection == CameraProjection::Perspective && value.NearPlane == 0) ||
        !std::isfinite(value.FarPlane) || value.FarPlane <= value.NearPlane) return false;
    if (value.Projection == _Settings.Projection && value.VerticalFovRadians == _Settings.VerticalFovRadians &&
        value.OrthographicHeight == _Settings.OrthographicHeight && value.NearPlane == _Settings.NearPlane &&
        value.FarPlane == _Settings.FarPlane && value.CullingMask == _Settings.CullingMask) return true;
    _Settings = value;
    NotifyComponentChanged(_GameObject, this);
    return true;
}
bool CameraComponent::GetViewMatrix(Mat4d& output) const {
    return BuildViewMatrix(output,false);
}
bool CameraComponent::GetPresentationViewMatrix(Mat4d& output) const {
    return BuildViewMatrix(output,true);
}
bool CameraComponent::BuildViewMatrix(Mat4d& output,bool presentation) const {
    ITransformComponent* transform = _GameObject->GetTransform();
    if (!transform) return false;
    // Unity Camera::GetImplicitWorldToCameraMatrix uses world position and
    // rotation without scale, then reflects camera-space Z exactly once.
    const Mat4d world=presentation?transform->GetPresentationWorldMatrix():transform->GetWorldMatrix();
    if (!RuntimeMath::IsFinite(world)) return false;
    Mat4d pose;
    if (!TransformComponent::GetCurrentWorldRotation(*_GameObject,pose,presentation)) return false;
    for (std::size_t row=0;row<3;++row) pose(row,3)=world(row,3);
    Mat4d view;
    if (!RuntimeMath::TryInverseAffine(pose,view)) return false;
    for (std::size_t column=0;column<4;++column) view(2,column)=-view(2,column);
    output=view;
    return true;
}
bool CameraComponent::GetProjectionMatrix(float aspect, Mat4& output) const {
    if (_Settings.Projection == CameraProjection::Perspective) {
        return TryMakePerspective(_Settings.VerticalFovRadians, aspect, _Settings.NearPlane, _Settings.FarPlane, output);
    }
    return TryMakeOrthographic(_Settings.OrthographicHeight, aspect, _Settings.NearPlane, _Settings.FarPlane, output);
}
}
