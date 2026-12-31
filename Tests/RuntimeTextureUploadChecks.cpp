#include "../Renderer/RuntimeTextureUpload.h"
#include "../Api/Internal/PreparedTextureLayout.h"
#include <iostream>
#include <stdexcept>
#include <type_traits>

namespace {
using namespace GRHI;
using namespace GRuntime;
using Result=TextureUploadResult;

template<class T> concept HasLease=requires(T value){value.ArtifactBytes;};
static_assert(!HasLease<TexturePrefetchSource>);
static_assert(std::is_base_of_v<TexturePrefetchSource,TextureUploadSource>&&HasLease<TextureUploadSource>);

void Check(bool ok,const char* message) {if(!ok)throw std::runtime_error(message);}

struct Target final : ITexture {
    Target():ITexture(1) {}
    void Release() override {}
    uint32_t GetWidth() const override {return 4;}
    uint32_t GetHeight() const override {return 4;}
    TextureFormat GetFormat() const override {return TextureFormat::RGBA8_UNorm;}
    ColorTargetView GetColorTargetView() const override {return {};}
    DepthTargetView GetDepthTargetView() const override {return {};}
};

// Exercise the public serial fallback too. Treat each target as fresh and
// collect only logical texels, leaving inter-level gaps and row padding out.
struct SerialDevice : IDevice {
    unsigned Singles=0,Batches=0,Segments=0,FailAt=0;
    bool InBatch=false;
    std::vector<uint8_t> Output;
    struct Call {uint32_t MipLevel,ArrayLayer,FirstRow;std::uintptr_t Address;};
    std::vector<Call> Calls;
    bool UploadTextureSubresourceRows(ITexture* target,uint32_t mip,uint32_t layer,
        uint32_t first,uint32_t count,const TextureInitialData& data) override {
        if(!InBatch)++Singles;
        if(++Segments==FailAt)return false;
        const auto width=target->GetWidth()>>mip;
        Check(width&&first+count<=(target->GetHeight()>>mip)&&data.RowPitch==width*4+4&&
            data.DataSize==data.RowPitch*count,"Invalid row extent or padding");
        Calls.push_back({mip,layer,first,reinterpret_cast<std::uintptr_t>(data.Pixels)});
        const auto* row=static_cast<const uint8_t*>(data.Pixels);
        for(uint32_t i=0;i<count;++i,row+=data.RowPitch)Output.insert(Output.end(),row,row+width*4);
        return true;
    }
    void Release() override {}
    ISurface* CreateSurface(GRHIWindowHandle) override {return nullptr;}
    ITexture* CreateTexture(const TextureDesc&,const TextureInitialData*) override {return nullptr;}
    IBuffer* CreateBuffer(const BufferDesc&,const BufferInitialData*) override {return nullptr;}
    bool ReadTexture(ITexture*,std::vector<uint8_t>&) override {return false;}
    ISampler* CreateSampler(const SamplerDesc&) override {return nullptr;}
    IShader* CreateShader(const ShaderDesc&) override {return nullptr;}
    IGraphicsPipeline* CreateGraphicsPipeline(const GraphicsPipelineDesc&) override {return nullptr;}
    IComputePipeline* CreateComputePipeline(const ComputePipelineDesc&) override {return nullptr;}
    ICommandBuffer* AcquireCommandBuffer() override {return nullptr;}
    bool Submit(ICommandBuffer*) override {return false;}
    bool Cancel(ICommandBuffer*) override {return false;}
    const std::string& GetLastError() const override {static const std::string empty;return empty;}
    bool UploadTextureRows(ITexture*,uint32_t,uint32_t,const TextureInitialData&) override {return false;}
};

struct Device final : SerialDevice,ITextureBatchUploader {
    bool TryUploadTextureBatch(ITexture* target,const TextureRowUpload* rows,uint32_t count) override {
        Check(count>1&&!InBatch,"Single row or recursive batch dispatch");
        ++Batches;InBatch=true;
        const bool ok=UploadTextureRowsIndividually(target,rows,count);
        InBatch=false;
        return ok;
    }
};

struct Fixture {
    TexturePrefetchSource Layout;
    std::vector<uint8_t> Bytes;
    Target Texture;
    uint64_t Size=0;
    explicit Fixture(bool cube=false,uint32_t levels=3) {
        Layout.Width=Layout.Height=4;
        Layout.MipLevels=levels;
        Layout.Dimension=cube?GRuntime::TextureDimension::Cube:GRuntime::TextureDimension::Texture2D;
        for(uint32_t level=0;level<levels;++level)for(uint32_t face=0;face<(cube?6u:1u);++face) {
            const auto side=4u>>level,pitch=side*4+4;
            Bytes.insert(Bytes.end(),7,0xee);
            Layout.Subresources.push_back({level,face,side,side,pitch,Bytes.size()});
            for(uint32_t row=0;row<side;++row) {
                Bytes.insert(Bytes.end(),side*4,static_cast<uint8_t>(level*50+face*5+row));
                Bytes.insert(Bytes.end(),4,0xdd);
            }
            Size+=pitch*side;
        }
        Check(PreparedTextureLayout::Validate(Layout,Bytes.size()),"Invalid texture fixture");
    }
    Result Send(IDevice& device,TextureUploadProgress& cursor,uint64_t budget=UINT64_MAX) {
        return UploadPreparedRows(device,&Texture,Layout.Subresources,Bytes,cursor,budget);
    }
    std::vector<uint8_t> Serial() {
        Device device;
        for(const auto& sub:Layout.Subresources) {
            const TextureInitialData data{Bytes.data()+sub.Offset,std::size_t(sub.RowPitch)*sub.Height,sub.RowPitch};
            Check(device.UploadTextureSubresourceRows(&Texture,sub.MipLevel,sub.ArrayLayer,0,sub.Height,data),
                "Serial reference failed");
        }
        return device.Output;
    }
};

void Complete(bool cube,uint32_t levels) {
    Fixture image(cube,levels);
    Device device;
    TextureUploadProgress p;
    const auto& subs=image.Layout.Subresources;
    Check(image.Send(device,p)==Result::Complete&&p.Subresource==subs.size()&&!p.Row&&p.Bytes==image.Size,
        "Full upload returned an invalid cursor or byte count");
    Check(device.Singles==(subs.size()==1)&&device.Batches==(subs.size()>1)&&device.Calls.size()==subs.size()&&
        device.Output==image.Serial(),"Expected one device call with unchanged texels");
    SerialDevice serial;
    TextureUploadProgress fallback;
    Check(image.Send(serial,fallback)==Result::Complete&&serial.Singles==subs.size()&&
        !serial.Batches&&serial.Output==device.Output&&fallback.Bytes==p.Bytes,
        "A device without the extension did not upload the same rows individually");
    for(std::size_t i=0;i<subs.size();++i) {
        const auto& call=device.Calls[i];
        Check(call.MipLevel==subs[i].MipLevel&&call.ArrayLayer==subs[i].ArrayLayer&&call.FirstRow==0&&
            call.Address==reinterpret_cast<std::uintptr_t>(image.Bytes.data()+subs[i].Offset),
            "Mip, layer or source address changed");
    }
}

void Resume() {
    Fixture image;
    for(auto budget:{19u,40u,59u,80u,92u,104u}) {
        Device device;
        TextureUploadProgress p;
        Check(image.Send(device,p,budget)==Result::Pending&&p.Bytes<=budget,"Exceeded prediction budget");
        const auto before=p;
        const auto next=device.Calls.size();
        const auto& sub=image.Layout.Subresources[p.Subresource];
        Check(before.Bytes==(budget==19?0:budget==59?40:budget)&&
            device.Batches+device.Singles==(budget>=20),"Incomplete row submitted, overcounted or split");
        Check(image.Send(device,p)==Result::Complete&&before.Bytes+p.Bytes==image.Size&&
            device.Output==image.Serial(),"Promotion repeated, omitted or corrupted rows");
        const auto& resume=device.Calls.at(next);
        Check(resume.MipLevel==sub.MipLevel&&resume.FirstRow==before.Row&&
            resume.Address==reinterpret_cast<std::uintptr_t>(image.Bytes.data()+sub.Offset+before.Row*sub.RowPitch),
            "Promotion restarted a partially uploaded level");
    }
}

void Reject() {
    Fixture image;
    Device device;
    TextureUploadProgress p;
    auto& last=image.Layout.Subresources.back();
    const auto valid=last;
    last.Offset=UINT64_MAX-1;
    Check(image.Send(device,p)==Result::Invalid,"Overflowing offset accepted");
    last=valid;last.RowPitch=0;
    Check(image.Send(device,p)==Result::Invalid,"Zero pitch accepted");
    last=valid;last.Height=UINT32_MAX;last.RowPitch=UINT32_MAX;
    Check(image.Send(device,p)==Result::Invalid,"Overflowing row span accepted");
    last=valid;
    p.Row=4;
    Check(image.Send(device,p)==Result::Invalid,"Out-of-range starting row accepted");
    p={};
    image.Bytes.pop_back();
    Check(image.Send(device,p)==Result::Invalid&&!device.Segments&&!device.Batches,
        "Invalid tail reached device or committed a prefix");

    Fixture failed;
    device.FailAt=2;
    Check(failed.Send(device,p)==Result::Failed&&device.Segments==2&&device.Batches==1&&
        !device.Singles&&!p.Subresource&&!p.Row&&!p.Bytes,"Failed batch retried on a damaged target or advanced");
    Fixture replacement;
    Device retry;
    Check(replacement.Send(retry,p)==Result::Complete&&retry.Output==replacement.Serial(),
        "A fresh target did not recover all levels");
}
}

int main() {
    try {
        Complete(false,1);Complete(false,3);Complete(true,1);Complete(true,3);
        Resume();Reject();
        std::cout<<"PASS texture upload: one call for 18 cube subresources, row budgets, tail promotion, rejection and retry\n";
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"FAIL "<<e.what()<<'\n';return 1;
    }
}
