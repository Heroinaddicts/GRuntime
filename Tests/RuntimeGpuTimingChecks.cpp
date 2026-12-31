#include "Renderer/RuntimeGpuTiming.h"
#include "RuntimeGpuTimingFixture.h"
#include <iostream>
#include <stdexcept>
using namespace GRuntime;
namespace {
using State=GpuTimingState;
using Status=GRHI::GpuTimingStatus;
using Stage=GpuStage;
using Provider=Test::TimingProvider;
void Check(bool ok,const char* message) {if(!ok)throw std::runtime_error(message);}

struct Plain:GRHI::ICommandBuffer {
    GRHI::IRenderPass* BeginRenderPass(const GRHI::RenderPassDesc&) override {return nullptr;}
    void EndRenderPass(GRHI::IRenderPass*) override {}
    GRHI::IComputePass* BeginComputePass(const GRHI::ComputePassDesc&) override {return nullptr;}
    void EndComputePass(GRHI::IComputePass*) override {}
    bool UploadBuffers(const GRHI::BufferUpload*,std::uint32_t) override {return false;}
};
struct Command final:Plain,GRHI::IGpuTimingRecorder {
    Provider& Device;
    explicit Command(Provider& device):Device(device){}
    Status TryBeginTiming(GRHI::IGpuTimingQuery*& out) override {return Device.Begin(out);}
};
struct Fixture {
    Provider Device;
    GpuTimingQueue Queue;
    void Draw(unsigned id,unsigned width=120) {
        Command command(Device);
        GpuTimingFrame frame(&Queue);
        Queue.Begin(command,id,width,60);
        Device.Active=true;
        Queue.Tag(Stage::Forward);
        Device.Active=false;
        frame.Submitted();
    }
    GpuFrameTiming Expect(State expected,unsigned id=0) {
        GpuFrameTiming sample{};sample.SampleId=999;sample.Width=999;sample.Diagnostics.Segments=999;
        Check(Queue.Poll(sample)==expected&&sample.SampleId==id,"Wrong queue state or sample ID");
        if(!id)Check(!sample.Width&&!sample.Height&&!sample.Forward.Segments&&!sample.Diagnostics.Segments,
                    "A pending or failed sample was published");
        return sample;
    }
};
void Mapping() {
    Fixture f;
    f.Expect(State::Pending);
    Plain plain;
    f.Queue.Begin(plain,1,120,60);f.Queue.Submitted();f.Expect(State::Unsupported);
    f.Queue.Reset();
    Command command(f.Device);
    f.Queue.Begin(command,77,120,60);
    f.Device.Active=true;
    for(auto stage:{Stage::DirectionalShadow,Stage::SpotShadow,Stage::DepthPrepass,Stage::HiZ,Stage::HiZ,
                    Stage::LightCulling,Stage::Forward,Stage::Reflection,Stage::Display,Stage::Diagnostics})
        f.Queue.Tag(stage);
    f.Device.Active=false;
    f.Queue.Submitted();
    f.Expect(State::Pending);
    auto& record=f.Device.Records.back();
    record.Result.Segments[6]=3; // native split
    record.Result.Nanoseconds[7]=0; // real same-tick result
    record.State=Status::Ready;
    const auto out=f.Expect(State::Ready,77);
    Check(out.Width==120&&out.Height==60&&out.DirectionalShadow.Nanoseconds==100&&
          out.SpotShadow.Nanoseconds==200&&out.DepthPrepass.Nanoseconds==300&&out.HiZ.Segments==2&&
          out.HiZ.Nanoseconds==800&&out.LightCulling.Nanoseconds==500&&out.Forward.Segments==3&&
          out.Forward.Nanoseconds==600&&out.Reflection.Segments==1&&!out.Reflection.Nanoseconds&&
          out.Display.Nanoseconds==800&&out.Diagnostics.Nanoseconds==900,"Stage mapping or segment accounting");
    f.Expect(State::Ready,77);
    Check(record.Polls==2&&record.Released&&!f.Device.Live,"Last draw polling retained or requeried the handle");
}
void Lifetime() {
    Fixture f;
    for(unsigned id=1;id<=12;++id)f.Draw(id);
    Check(f.Device.Starts==4&&f.Device.Live==4,"Saturation blocked or replaced pending queries");
    f.Device.Records[1].State=Status::Ready;
    f.Expect(State::Ready,2);
    Check(f.Device.Live==2&&f.Device.Records.front().Released,"Superseded pending sample retained");
    f.Draw(13);
    f.Expect(State::Ready,2);
    f.Device.Records[2].State=Status::Ready;
    f.Device.Records[3].State=Status::Ready;
    f.Expect(State::Ready,4);
    f.Device.Records.back().State=Status::Ready;
    f.Expect(State::Ready,13);
    f.Draw(14);f.Draw(15,144);
    f.Expect(State::Pending);
    Check(f.Device.Live==1,"Resize retained a sample with obsolete dimensions");
    f.Device.Records.back().State=Status::Ready;
    Check(f.Expect(State::Ready,15).Width==144,"Resized sample extent was not retained");
    f.Draw(16,144);
    {
        Command command(f.Device);
        GpuTimingFrame cancelled(&f.Queue);
        f.Queue.Begin(command,17,144,60);
    }
    f.Expect(State::Failed);
    Check(!f.Device.Live,"Failed Submit retained a pending or in-progress query");
    f.Draw(18);f.Queue.Reset();f.Expect(State::Pending);
    Check(!f.Device.Live,"Disable retained an outstanding query");
    Provider provider;
    {
        GpuTimingQueue view;
        Command command(provider);view.Begin(command,1,1,1);
        provider.Active=true;view.Tag(Stage::Forward);view.Submitted();
        Check(provider.Live==1,"No outstanding query before destruction");
    }
    Check(!provider.Live,"Viewport destruction retained a query");
}
void Failures() {
    for(int failure=0;failure<10;++failure) {
        Fixture f;
        f.Draw(1);f.Device.Records.front().State=Status::Ready;f.Expect(State::Ready,1);
        f.Device.ThrowBegin=failure==0;
        f.Device.ThrowTag=failure==1;
        f.Device.RejectTag=failure==2;
        f.Device.NullQuery=failure==3;
        if(failure==4)f.Device.Start=Status::Failed;
        f.Draw(2);
        auto& record=f.Device.Records.back();
        record.State=failure==5?Status::Failed:Status::Ready;
        record.ThrowPoll=failure==6;
        if(failure==7)record.Result.Segments[6]=0;
        if(failure==8)record.Result.Segments[15]=1;
        if(failure==9)record.Result.Nanoseconds[0]=1;
        f.Expect(State::Failed);f.Expect(State::Failed);
        Check(!f.Device.Live,"Failure leaked a query");
    }
    Fixture f;
    f.Draw(1);f.Draw(2);f.Draw(3);
    f.Device.Records[0].State=Status::Ready;
    f.Device.Records[1].State=Status::Failed;
    f.Expect(State::Failed);
    f.Device.Records[2].State=Status::Ready;
    f.Expect(State::Ready,3);
}
}
int main() {
    try {
        Mapping();Lifetime();Failures();
        std::cout<<"PASS Runtime GPU timing queue, stage mapping, nonblocking lifetime, saturation and recovery\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<'\n';return 1;}
}
