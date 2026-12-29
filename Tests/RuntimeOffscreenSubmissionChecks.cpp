#include "GRuntime.h"
#include "Renderer/RuntimeRenderer.h"
#include <iostream>
#include <stdexcept>

namespace {
using namespace GRHI;
struct Target final : ITexture {
    explicit Target(TextureDesc desc):ITexture(1),Desc(desc) {}
    TextureDesc Desc;
    void Release() override {}
    uint32_t GetWidth() const override {return Desc.Width;}
    uint32_t GetHeight() const override {return Desc.Height;}
    TextureFormat GetFormat() const override {return Desc.Format;}
    ColorTargetView GetColorTargetView() const override {return {1};}
    DepthTargetView GetDepthTargetView() const override {return {};}
};
struct ClearPass final : IRenderPass {
    void SetPipeline(IGraphicsPipeline*) override {}
    void SetViewport(const Viewport&) override {}
    void SetFragmentTextureSampler(uint32_t,ITexture*,ISampler*) override {}
    void SetVertexBuffer(uint32_t,IBuffer*,size_t) override {}
    void SetIndexBuffer(IBuffer*,IndexFormat,size_t) override {}
    void SetVertexUniform(uint32_t,const void*,size_t) override {}
    void SetFragmentUniform(uint32_t,const void*,size_t) override {}
    void Draw(uint32_t,uint32_t,uint32_t,uint32_t) override {}
    void DrawIndexed(uint32_t,uint32_t,uint32_t,int32_t,uint32_t) override {}
    void SetVertexStorageBuffer(uint32_t,IBuffer*) override {}
};
struct Command final : ICommandBuffer {
    ClearPass Pass;
    IRenderPass* BeginRenderPass(const RenderPassDesc&) override {return &Pass;}
    void EndRenderPass(IRenderPass*) override {}
    bool UploadBuffers(const BufferUpload*,uint32_t) override {return false;}
};
struct Device final : IDevice {
    bool Reject=false;
    unsigned Reads=0,Submissions=0;
    std::string Error;
    void Release() override {}
    ISurface* CreateSurface(GRHIWindowHandle) override {return nullptr;}
    ITexture* CreateTexture(const TextureDesc& desc,const TextureInitialData*) override {return new Target(desc);}
    IBuffer* CreateBuffer(const BufferDesc&,const BufferInitialData*) override {return nullptr;}
    ISampler* CreateSampler(const SamplerDesc&) override {return nullptr;}
    IShader* CreateShader(const ShaderDesc&) override {return nullptr;}
    IGraphicsPipeline* CreateGraphicsPipeline(const GraphicsPipelineDesc&) override {return nullptr;}
    bool UploadTextureRows(ITexture*,uint32_t,uint32_t,const TextureInitialData&) override {return false;}
    ICommandBuffer* AcquireCommandBuffer() override {return new Command;}
    bool Submit(ICommandBuffer* command) override {
        delete command;
        ++Submissions;
        Error=Reject?"Injected submit failure":"";
        return !Reject;
    }
    bool Cancel(ICommandBuffer* command) override {delete command;return true;}
    const std::string& GetLastError() const override {return Error;}
    bool ReadTexture(ITexture* texture,std::vector<uint8_t>& pixels) override {
        ++Reads;
        pixels.assign(texture->GetWidth()*texture->GetHeight()*4,255);
        return true;
    }
};
struct Resources final : GRuntime::IRuntimeResourceProvider {
    uint64_t GetRevision() const override {return 0;}
    bool LoadMesh(const GRuntime::ResourceReference&,GRuntime::MeshRenderData&,std::string&) override {return false;}
    bool LoadTexture(const GRuntime::ResourceReference&,GRuntime::TextureRenderData&,std::string&) override {return false;}
    bool LoadMaterial(const GRuntime::ResourceReference&,GRuntime::MaterialRenderData&,std::string&) override {return false;}
};
void Check(bool success,const std::string& message) {if(!success)throw std::runtime_error(message);}
}

int main() {
    try {
        GRuntime::Runtime runtime;
        Device device;
        Resources resources;
        GRuntime::Renderer renderer(runtime,device,resources);
        GRuntime::RenderView clear;
        clear.DrawScene=false;
        std::string error;
        std::vector<uint8_t> pixels;
        const auto rejectRead=[&]{
            const auto reads=device.Reads;
            pixels={1};
            Check(!renderer.ReadPixels(pixels,error)&&pixels.empty()&&!error.empty()&&device.Reads==reads,
                  "Readback reached the device without a submitted frame");
        };
        Check(renderer.Resize(8,8,error),error);
        rejectRead();
        Check(renderer.Render(clear)&&renderer.ReadPixels(pixels,error)&&pixels.size()==256,"Clear readback failed");
        device.Reject=true;
        Check(!renderer.Render(clear)&&device.Submissions==2&&
              renderer.GetLastError().find("Injected submit failure")!=std::string::npos,"Submit failure was hidden");
        rejectRead();
        device.Reject=false;
        Check(renderer.Render(clear)&&renderer.ReadPixels(pixels,error)&&device.Reads==2,"Recovery failed");
        Check(!renderer.Resize(0xffffffffu,0xffffffffu,error)&&renderer.ReadPixels(pixels,error),
              "Rejected resize discarded a valid image");
        Check(renderer.Resize(8,8,error),error);
        rejectRead();
        std::cout<<"PASS RGBA8 readback gated by successful offscreen submission\n";
        return 0;
    } catch(const std::exception& failure) {
        std::cerr<<"FAIL "<<failure.what()<<'\n';
        return 1;
    }
}
