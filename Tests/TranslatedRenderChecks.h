#pragma once
#include "RuntimeRenderApi.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace GRuntime::Test {
inline void CapturePrecisionFrame(const std::string& label,const std::vector<std::uint8_t>& pixels) {
    const auto* directory=std::getenv("GAMESPROUT_PRECISION_CAPTURE");
    if(!directory||!*directory)return;
    std::filesystem::create_directories(directory);
    const auto path=std::filesystem::path(directory)/(label+".rgba");
    std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(pixels.data()),static_cast<std::streamsize>(pixels.size()));
    file.close();
    if(!file)throw std::runtime_error("Could not save precision readback: "+path.string());
}

inline void CheckTranslatedFrame(IRuntimeViewport& viewport,const RenderView& base,const char* label) {
    const auto render=[&](const RenderView& view) {
        std::vector<std::uint8_t> pixels;
        std::string error;
        if(!viewport.Render(view))throw std::runtime_error(viewport.GetLastError());
        if(!viewport.ReadPixels(pixels,error))throw std::runtime_error(error);
        return pixels;
    };
    auto& scene=*base.Scene;
    std::vector<Vector3d> positions;
    for(std::size_t i=0;i<scene.GetChildCount();++i)
        positions.push_back(scene.GetChild(i)->GetTransform()->GetLocalPosition());
    const auto previous=viewport.GetStatistics();
    std::string error;
    if(!viewport.Resize(1920,1080,error))throw std::runtime_error(error);
    const auto original=render(base);
    CapturePrecisionFrame(std::string(label)+"-0",original);
    const auto stats=viewport.GetStatistics();
    const auto lighting=scene.GetEnvironmentLighting();
    const auto shiftRoots=[&](Vector3d offset) {
        for(std::size_t i=0;i<positions.size();++i)
            scene.GetChild(i)->GetTransform()->SetLocalPosition(positions[i]+offset);
        if(lighting.PlanarReflection.Enabled) {
            auto moved=lighting;
            moved.PlanarReflection.Height+=offset.Y;
            if(!scene.SetEnvironmentLighting(moved))throw std::runtime_error("Could not move fixture reflection plane");
        }
    };
    for(Vector3d shift:{Vector3d{-10000.0005,0,0},Vector3d{100000.0005,-100000.0005,100000.0005}}) {
        shiftRoots(shift);
        auto moved=base;
        moved.Camera.Position=moved.Camera.Position+shift;
        Mat4d inverseShift;
        inverseShift(0,3)=-shift.X;inverseShift(1,3)=-shift.Y;inverseShift(2,3)=-shift.Z;
        moved.Camera.View=base.Camera.View*inverseShift;
        const auto actual=render(moved);
        CapturePrecisionFrame(std::string(label)+"-"+std::to_string(std::lround(shift.X)),actual);
        if(actual.size()!=original.size()||viewport.GetStatistics().VisibleObjects!=stats.VisibleObjects||
           viewport.GetStatistics().DrawCalls!=stats.DrawCalls||
           viewport.GetStatistics().PlanarReflectionDrawCalls!=stats.PlanarReflectionDrawCalls)
            throw std::runtime_error("Translated frame changed extent or visibility");
        std::size_t interiors=0,different=0,edges=0,changedEdges=0;
        for(std::uint32_t y=1;y+1<stats.Height;++y)for(std::uint32_t x=1;x+1<stats.Width;++x) {
            const auto offset=(std::size_t(y)*stats.Width+x)*4;
            const auto* pixel=original.data()+offset;
            bool flat=true;
            for(int delta:{-4,4,-int(stats.Width)*4,int(stats.Width)*4})
                flat&=std::equal(pixel,pixel+4,pixel+delta);
            if(!flat) {
                ++edges;
                if(!std::equal(pixel,pixel+4,actual.data()+offset))++changedEdges;
                continue;
            }
            ++interiors;
            for(std::size_t k=0;k<4;++k)if(std::abs(int(actual[offset+k])-pixel[k])>1) {
                ++different;break;
            }
        }
        std::cout<<label<<" resolution="<<stats.Width<<'x'<<stats.Height<<" shift_x="<<shift.X
                 <<" edge_pixels="<<edges<<" changed_edges="<<changedEdges<<" interior_pixels="<<interiors
                 <<" wrong_interior_pixels="<<different<<'\n';
        if(!edges||!interiors||different)throw std::runtime_error(std::string(label)+" translated pixels differ");
    }
    shiftRoots({});
    if(!viewport.Resize(previous.Width,previous.Height,error))throw std::runtime_error(error);
    render(base);
}
}
