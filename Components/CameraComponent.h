#pragma once
#include "BuiltinComponent.h"

namespace GRuntime {
class CameraComponent final : public BuiltinComponent<ICameraComponent> {
public:
    explicit CameraComponent(IGameObject* owner);
    const CameraSettings& GetSettings() const override { return _Settings; }
    bool SetSettings(const CameraSettings& value) override;
    bool GetViewMatrix(Mat4d& output) const override;
    bool GetPresentationViewMatrix(Mat4d& output) const override;
    bool GetProjectionMatrix(float aspect, Mat4& output) const override;

private:
    bool BuildViewMatrix(Mat4d& output, bool presentation) const;
    CameraSettings _Settings;
};
}
