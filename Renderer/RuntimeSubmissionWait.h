#pragma once
#include <chrono>
#include <thread>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

namespace GRuntime {
// A window owns only the reusable OS handle. The deadline lives on the
// calling stack, never in a viewport, command buffer or resource cache.
class SubmissionTimer {
    using Clock=std::chrono::steady_clock;
#if defined(_WIN32)
    HANDLE _Timer=nullptr;
    bool _Attempted=false;
#endif
public:
    SubmissionTimer()=default;
    SubmissionTimer(const SubmissionTimer&)=delete;
    SubmissionTimer& operator=(const SubmissionTimer&)=delete;
    ~SubmissionTimer() {
#if defined(_WIN32)
        if(_Timer)CloseHandle(_Timer);
#endif
    }
    void WaitUntil(Clock::time_point deadline) {
        if(deadline<=Clock::now())return;
#if defined(_WIN32)
        if(!_Attempted) {
            _Attempted=true;
            constexpr DWORD highResolution=0x00000002; // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
            _Timer=CreateWaitableTimerExW(nullptr,nullptr,highResolution,TIMER_MODIFY_STATE|SYNCHRONIZE);
        }
        while(_Timer) {
            const auto now=Clock::now();
            if(deadline<=now)return;
            const auto remaining=deadline-now;
            using TimerTick=std::chrono::duration<LONGLONG,std::ratio<1,10000000>>;
            LARGE_INTEGER relative;
            relative.QuadPart=-std::chrono::ceil<TimerTick>(remaining).count();
            if(!SetWaitableTimer(_Timer,&relative,0,nullptr,nullptr,FALSE))break;
            const auto timeout=std::chrono::ceil<std::chrono::milliseconds>(remaining).count()+1;
            if(WaitForSingleObject(_Timer,static_cast<DWORD>(timeout))!=WAIT_OBJECT_0)break;
        }
#endif
        std::this_thread::sleep_until(deadline);
    }
};

struct WindowSubmission {
    using Clock=std::chrono::steady_clock;
    SubmissionTimer& Timer;
    Clock::time_point Deadline;
    bool InRange() const {
        // Compare time points before subtracting. Both time_point extrema are
        // valid inputs, even when their difference from now is not representable.
        constexpr auto limit=std::chrono::milliseconds(100);
        const auto now=Clock::now();
        return now>=Clock::time_point::max()-limit||Deadline<=now+limit;
    }
    void Wait() const {Timer.WaitUntil(Deadline);}
};
}
