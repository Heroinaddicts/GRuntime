#pragma once
#include "RuntimeRenderSpace.h"

namespace GRuntime {
// Shaders receive a float clip transform only after subtracting the camera
// position in CPU double. Custom materials also have an explicit absolute ABI.
struct MeshProjection {
    Mat4 WorldToClip,RelativeWorldToClip;
    Mat4d AbsoluteWorldToClip,CameraRelativeToClip;
    WorldPoint Eye;

    MeshProjection()=default;
    MeshProjection(const Mat4& projection,const FrameCamera& frame,const RenderCamera& absolute)
        :WorldToClip(projection*frame.View),AbsoluteWorldToClip(Mat4d(projection)*absolute.View),Eye(absolute.Position) {
        auto relativeView=absolute.View;
        for(std::size_t row=0;row<4;++row)
            relativeView(row,3)=absolute.View(row,0)*Eye.X+absolute.View(row,1)*Eye.Y+
                                absolute.View(row,2)*Eye.Z+absolute.View(row,3);
        CameraRelativeToClip=Mat4d(projection)*relativeView;
        RelativeWorldToClip=RenderSpace::GpuMatrix(CameraRelativeToClip);
    }
    Mat4 ObjectToClip(const Mat4d& absoluteModel) const {
        return RenderSpace::GpuMatrix(CameraRelativeToClip*RenderSpace{Eye}.RelativeModel(absoluteModel));
    }
};
}
