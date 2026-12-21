#pragma once
#include "Api/Math/WorldMath.h"
#include "Api/RuntimeRenderApi.h"
#include <cmath>
#include <stdexcept>

namespace GRuntime {
struct RenderSpace {
    WorldPoint Origin;

    static RenderSpace Near(WorldPoint camera) {
        // A stable tile avoids rebuilding CPU visibility caches on every camera move.
        // The tile is exactly representable in the GPU high word.
        const auto tile=[](double x){return double(static_cast<float>(std::round(x/64.0)*64.0));};
        return {{tile(camera.X),tile(camera.Y),tile(camera.Z)}};
    }
    Vector3 Point(WorldPoint point) const {
        Vector3 relative;
        if(!RuntimeMath::TryNarrow(point-Origin,relative))
            throw std::range_error("Render point exceeds the GPU coordinate range");
        return relative;
    }
    Mat4d RelativeModel(Mat4d world) const {
        world(0,3)-=Origin.X;world(1,3)-=Origin.Y;world(2,3)-=Origin.Z;
        return world;
    }
    static Mat4 GpuMatrix(const Mat4d& matrix) {
        Mat4 result;
        if(!RuntimeMath::TryNarrow(matrix,result))
            throw std::range_error("Render matrix exceeds the GPU coordinate range");
        return result;
    }
    Mat4 View(const Mat4d& absoluteView) const {
        Mat4d translated=absoluteView;
        for(std::size_t row=0;row<4;++row)
            translated(row,3)=absoluteView(row,0)*Origin.X+absoluteView(row,1)*Origin.Y+
                absoluteView(row,2)*Origin.Z+absoluteView(row,3);
        return GpuMatrix(translated);
    }
    Vector4 GpuOrigin() const {
        return {float(Origin.X),float(Origin.Y),float(Origin.Z),0};
    }
};
struct FrameCamera {
    Mat4 View;
    CameraSettings Projection;
    Vector3 Position;
};
struct FrameView : RenderView {
    FrameCamera Camera;
    FrameView()=default;
    FrameView(const RenderView& source,const RenderSpace& space):RenderView(source) {
        if(source.DrawScene)
            Camera={space.View(source.Camera.View),source.Camera.Projection,space.Point(source.Camera.Position)};
    }
};
}
