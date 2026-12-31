#pragma once
#include "GRHIApi.h"
#include <deque>
#include <stdexcept>

namespace GRuntime::Test {
struct TimingProvider {
    using Status=GRHI::GpuTimingStatus;
    struct Record {
        GRHI::GpuTimingResult Result{};
        Status State=Status::Pending;
        bool ThrowPoll=false;
        bool Released=false;
        unsigned Polls=0;
    };
    struct Query final:GRHI::IGpuTimingQuery {
        TimingProvider& Owner;
        Record& Data;
        Query(TimingProvider& owner,Record& data):Owner(owner),Data(data){++Owner.Live;}
        ~Query() override {Data.Released=true;--Owner.Live;}
        bool TagActivePass(std::uint32_t slot) override {
            if(Owner.ThrowTag)throw std::runtime_error("tag");
            if(!Owner.Active||Owner.RejectTag||!slot||slot>=16)return false;
            ++Data.Result.Segments[slot];
            Data.Result.Nanoseconds[slot]+=slot*100;
            return true;
        }
        Status Poll(GRHI::GpuTimingResult& result) override {
            ++Data.Polls;
            if(Data.ThrowPoll)throw std::runtime_error("poll");
            result=Data.State==Status::Ready?Data.Result:GRHI::GpuTimingResult{};
            return Data.State;
        }
    };

    std::deque<Record> Records;
    unsigned Starts=0,Live=0;
    bool Active=false,ThrowBegin=false,RejectTag=false,ThrowTag=false,NullQuery=false;
    Status Start=Status::Pending;
    Status Begin(GRHI::IGpuTimingQuery*& query) {
        ++Starts;
        query=nullptr;
        if(Active)return Status::Failed;
        if(ThrowBegin)throw std::runtime_error("begin");
        if(Start==Status::Pending&&!NullQuery)query=new Query(*this,Records.emplace_back());
        return Start;
    }
};
}
