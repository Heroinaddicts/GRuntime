#pragma once
#include "RuntimeTypeVisibility.h"
#include <chrono>

namespace GRuntime {
struct RenderView;

// Optional, borrowed from a window viewport via dynamic_cast. Call on the
// window owner thread under the same conditions as IRuntimeRenderer::Render.
class GRUNTIME_PUBLIC_TYPE IRuntimeSubmissionTiming {
public:
    virtual ~IRuntimeSubmissionTiming()=default;
    // Render once, delaying only the normal submission of an acquired frame
    // until earliestSubmit. Past times are immediate. More than 100 ms ahead
    // is rejected before acquisition (false, see the viewport's GetLastError).
    // Unavailable frames and error cleanup never wait for this deadline.
    // No schedule persists. This does not guarantee a presentation timestamp.
    virtual bool RenderScheduled(const RenderView&,std::chrono::steady_clock::time_point earliestSubmit)=0;
};
}
