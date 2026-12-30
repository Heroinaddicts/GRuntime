#include "RuntimeSubmissionTiming.h"
#include "RuntimeRenderApi.h"
#include <typeinfo>

namespace {
using namespace GRuntime;

// Keep both concrete types private to this library. The caller only sees the SDK.
class PlainViewport : public IRuntimeViewport {
    std::string Error;
    RenderStatistics Stats{};
public:
    bool Render(const RenderView&) override {return true;}
    const std::string& GetLastError() const override {return Error;}
    const RenderStatistics& GetStatistics() const override {return Stats;}
    bool GetRenderedCamera(RenderedCamera&) const override {return false;}
    bool Raycast(IScene*,const WorldRay&,SceneRaycastHit&,std::uint32_t) override {return false;}
    bool GetWorldBounds(IScene*,std::uint64_t,WorldBounds&) override {return false;}
    bool AppendSelectionOutline(IScene*,std::uint64_t,DebugDrawList&,const Color&,bool) override {return false;}
    bool AppendColliderWireframes(IScene*,const ColliderDebugOptions&,DebugDrawList&) override {return false;}
    bool ReadPixels(std::vector<std::uint8_t>&,std::string&) override {return false;}
    bool Resize(std::uint32_t,std::uint32_t,std::string&) override {return false;}
};

class TimedViewport final : public PlainViewport, public IRuntimeSubmissionTiming {
public:
    bool RenderScheduled(const RenderView& view,std::chrono::steady_clock::time_point earliest) override {
        return !view.DrawScene && earliest==std::chrono::steady_clock::time_point{};
    }
};
}

#if defined(_WIN32)
#define FIXTURE_API __declspec(dllexport)
#else
#define FIXTURE_API __attribute__((visibility("default")))
#endif

extern "C" FIXTURE_API GRuntime::IRuntimeViewport* SubmissionTestViewport(bool timed,const std::type_info** info) {
    static PlainViewport plain;
    static TimedViewport scheduled;
    *info=&typeid(GRuntime::IRuntimeSubmissionTiming);
    if(timed)return &scheduled;
    return &plain;
}
