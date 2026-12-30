#include "RuntimeSubmissionTiming.h"
#include "RuntimeRenderApi.h"
#include <iostream>
#include <typeinfo>

extern "C" GRuntime::IRuntimeViewport* SubmissionTestViewport(bool timed,const std::type_info** info);

int main() {
    using namespace GRuntime;
    const std::type_info* info=nullptr;
    auto* plain=SubmissionTestViewport(false,&info);
    if(!plain || dynamic_cast<IRuntimeSubmissionTiming*>(plain)) {
        std::cerr<<"Unexpected timing extension on a plain viewport\n";
        return 1;
    }
    auto* viewport=SubmissionTestViewport(true,&info);
    // Compare RTTI values, not addresses. Modules can have distinct type_info objects.
    if(!info || *info!=typeid(IRuntimeSubmissionTiming)) {
        std::cerr<<"Submission timing type identity differs across modules\n";
        return 1;
    }
    auto* timing=dynamic_cast<IRuntimeSubmissionTiming*>(viewport);
    IRuntimeRenderer* renderer=viewport;
    if(!timing || dynamic_cast<IRuntimeSubmissionTiming*>(renderer)!=timing ||
       dynamic_cast<IRuntimeViewport*>(timing)!=viewport) {
        std::cerr<<"Cross-library viewport and renderer casts disagree\n";
        return 1;
    }
    RenderView view;
    view.DrawScene=false;
    if(!timing->RenderScheduled(view,{})) {
        std::cerr<<"Cross-library scheduled dispatch failed\n";
        return 1;
    }
    return 0;
}
