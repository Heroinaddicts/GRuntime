#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include "Renderer/RuntimeShaderVertexInput.h"
#include "Renderer/Shaders/GeneratedShaders.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>

using namespace GRuntime;
namespace {
void Check(bool ok,const std::string& why) {if(!ok)throw std::runtime_error(why);}
struct Format {
    std::uint32_t Stride,Position,Normal;
    std::int32_t Color,UV;
};
constexpr Format Formats[]={
    {56,0,12,24,40}, {56,32,0,16,48}, {64,0,12,24,40},
    {40,16,28,0,-1}, {32,20,8,-1,0}, {24,12,0,-1,-1}
};
constexpr unsigned Count=std::size(Formats),Width=Count*32,Height=64;
constexpr char Guid[]="592c2773b05e4ae99d6860364b29ca53";
const ResourceReference Material{Guid,20},Shader{Guid,21},Texture{Guid,22};
void SetLayout(MeshRenderData& data,const Format& f) {
    data.VertexStride=f.Stride;data.PositionOffset=f.Position;data.NormalOffset=f.Normal;
    data.ColorOffset=f.Color;data.UVOffset=f.UV;
}
void CheckLayouts() {
    using namespace GRHI;
    std::set<ShaderVertexLayout> layouts;
    ShaderVertexInput input;
    GraphicsPipelineDesc sky;
    input.Describe({},sky);
    Check(!sky.VertexBindingCount&&!sky.VertexAttributeCount&&!sky.VertexBindings&&!sky.VertexAttributes,
          "Procedural sky unexpectedly required mesh input");
    const ShaderVertexDefaults values{};
    Check(values.Tint.R==1&&values.Tint.G==1&&values.Tint.B==1&&values.Tint.A==1&&
          values.UV.X==0&&values.UV.Y==0,"Missing mesh attribute defaults changed");
    for(const auto& f:Formats) {
        MeshRenderData data;
        SetLayout(data,f);
        const ShaderVertexLayout layout(data);
        Check(layouts.insert(layout).second,"Pipeline key collapsed distinct layouts");
        GraphicsPipelineDesc desc;
        input.Describe(layout,desc);
        const bool fallback=f.Color<0||f.UV<0;
        Check(desc.VertexBindingCount==(fallback?2u:1u)&&desc.VertexAttributeCount==4&&
              desc.VertexBindings[0].Stride==f.Stride&&desc.VertexBindings[0].Rate==VertexInputRate::Vertex,
              "Incorrect vertex binding count, rate or stride");
        if(fallback)Check(desc.VertexBindings[1].Stride==sizeof(values)&&
                         desc.VertexBindings[1].Rate==VertexInputRate::Instance,"Default binding must not step per index");
        const auto* a=desc.VertexAttributes;
        Check(a[0].Offset==f.Position&&a[1].Offset==f.Normal&&!a[0].Binding&&!a[1].Binding&&
              a[2].Binding==unsigned(f.Color<0)&&a[2].Offset==(f.Color<0?0u:unsigned(f.Color))&&
              a[3].Binding==unsigned(f.UV<0)&&a[3].Offset==(f.UV<0?16u:unsigned(f.UV)),
              "An attribute read a different layout or wrong default");
        for(unsigned i=0;i<4;++i)Check(a[i].Location==i&&a[i].Format==(i<2?VertexFormat::Float3:
            i==2?VertexFormat::Float4:VertexFormat::Float2),"User shader input location or format changed");
    }
    // Changing only one offset must also produce a distinct key.
    MeshRenderData mesh;SetLayout(mesh,Formats[2]);
    for(unsigned i=0;i<4;++i) {
        auto changed=mesh;
        switch(i) {
        case 0:changed.PositionOffset=48;break;
        case 1:changed.NormalOffset=48;break;
        case 2:changed.ColorOffset=48;break;
        case 3:changed.UVOffset=48;break;
        }
        Check(layouts.emplace(changed).second,"One layout offset missing from the key");
    }
}

template<std::size_t N>
void Add(ShaderProgramData& data,ShaderProgramFormat format,ShaderProgramPlatform platform,
         const unsigned char (&bytes)[N],const char* entry) {
    data.Codes.push_back({format,platform,entry,{bytes,bytes+N}});
}
struct Provider final:IRuntimeResourceProvider {
    std::array<unsigned,Count> LastRead{};
    unsigned Revision=1,MeshRevision=1,ShaderRevision=1,Meshes=0,Shaders=0;
    std::uint32_t FirstStride=0;
    std::uint64_t GetRevision() const override {return Revision;}
    std::uint64_t GetResourceRevision(const ResourceReference& resource) const override {
        return resource==Shader?ShaderRevision:resource.LocalID==10?MeshRevision:1u;
    }
    const Format& Layout(unsigned i) const {return Formats[i==0&&MeshRevision>1?Count-1:i];}
    bool LoadMesh(const ResourceReference& ref,MeshRenderData& data,std::string& error) override {
        ++Meshes;
        const auto i=unsigned(ref.LocalID-10);
        if(i>=Count||LastRead[i]==GetResourceRevision(ref)) {
            error="Unexpected duplicate mesh read";return false;
        }
        LastRead[i]=unsigned(GetResourceRevision(ref));
        data={};SetLayout(data,Layout(i));
        if(!i&&FirstStride)data.VertexStride=FirstStride;
        const float x=(float(2*i+1)/Count)-1.f,z=.25f+.0625f*i;
        const Vector3 vertices[]={{x-.14f,-.8f,z},{x+.14f,-.8f,z},{x,.8f,z}};
        const Vector3 normal{0,0,1};
        const Color color{.5f,.25f,.75f,.5f};
        const Vector2 uv{.75f,.75f};
        data.VertexCount=4;data.IndexOffset=4*data.VertexStride+16;data.IndexCount=6;
        data.Sections={{3,3,0}};
        data.LocalBounds={{x,0,z},{.14f,.8f,0}};
        data.Bytes.resize(std::size_t(data.IndexOffset)+24);
        // Index 0 and the first triangle are intentionally unused. This
        // checks both the non-packed index offset and section FirstIndex.
        for(unsigned v=0;v<3;++v) {
            auto* bytes=data.Bytes.data()+(v+1)*data.VertexStride;
            std::memcpy(bytes+data.PositionOffset,&vertices[v],sizeof(Vector3));
            std::memcpy(bytes+data.NormalOffset,&normal,sizeof(normal));
            if(data.ColorOffset>=0)std::memcpy(bytes+data.ColorOffset,&color,sizeof(color));
            if(data.UVOffset>=0)std::memcpy(bytes+data.UVOffset,&uv,sizeof(uv));
        }
        const std::uint32_t indices[]={0,0,0,1,2,3};
        std::memcpy(data.Bytes.data()+data.IndexOffset,indices,sizeof(indices));
        if(!i&&MeshRevision==3) {
            const float nan=std::numeric_limits<float>::quiet_NaN();
            std::memcpy(data.Bytes.data()+data.NormalOffset,&nan,sizeof(nan));
        }
        return true;
    }
    bool LoadTexture(const ResourceReference&,TextureRenderData& data,std::string&) override {
        data={};data.Width=data.Height=2;data.SRGB=false;
        data.Sampler.MinFilter=data.Sampler.MagFilter=TextureFilter::Nearest;
        data.Pixels={255,255,255,255, 0,0,0,255, 0,0,0,255, 255,128,64,255};
        return true;
    }
    bool LoadMaterial(const ResourceReference&,MaterialRenderData& data,std::string&) override {
        data={};data.Shader=Shader;data.Textures.push_back({"Base",Texture});
        // Drive the shipped preview vertex program through the public
        // custom-material ABI. Positions in this fixture are already clip coordinates.
        for(unsigned i=0;i<17;++i) {
            auto& value=data.Properties.emplace_back();
            value.Name="Row"+std::to_string(i);value.Type=ShaderValueType::Float4;
            if(i<12)value.Numbers[i%4]=1;
            else if(i==12)for(auto& n:value.Numbers)n=1;
            else if(i==13)value.Numbers[0]=value.Numbers[1]=1;
        }
        return true;
    }
    bool LoadShader(const ResourceReference&,ShaderRenderData& data,std::string&) override {
        ++Shaders;
        data={};data.Name="Resident vertex layout";
        ShaderPassData color,depth;
        color.Cull=depth.Cull=ShaderCullMode::Off;
        auto& block=color.Vertex.Uniforms.emplace_back();
        block.Size=17*16;
        for(unsigned i=0;i<17;++i)block.Members.push_back({"Row"+std::to_string(i),ShaderValueType::Float4,16*i});
        color.Fragment.Textures.push_back({"Base",0});
#define GS_PROGRAM(P,Name) do { \
        Add(P,ShaderProgramFormat::SPIRV,ShaderProgramPlatform::Vulkan,EmbeddedShaders::Name##SPIRV,EmbeddedShaders::Name##SPIRVEntry); \
        Add(P,ShaderProgramFormat::MSL,ShaderProgramPlatform::Apple,EmbeddedShaders::Name##MSL,EmbeddedShaders::Name##MSLEntry); \
        Add(P,ShaderProgramFormat::DXIL,ShaderProgramPlatform::Direct3D12,EmbeddedShaders::Name##DXIL,EmbeddedShaders::Name##DXILEntry); \
    } while(false)
        if(ShaderRevision==2)GS_PROGRAM(color.Vertex,MeshNoColorVertex);
        else GS_PROGRAM(color.Vertex,MeshVertex);
        GS_PROGRAM(color.Fragment,MeshFragment);
        depth.Name=depth.LightMode="DepthOnly";
        depth.Vertex=color.Vertex;
        GS_PROGRAM(depth.Fragment,ShadowFragment);
#undef GS_PROGRAM
        data.Passes.push_back(std::move(color));data.Passes.push_back(std::move(depth));
        return true;
    }
};

void Render(IRuntimeViewport& viewport,RenderView view,const Provider& provider,const std::string& rejected={}) {
    for(const auto mode:{ClusterDebugView::None,ClusterDebugView::SceneDepth,ClusterDebugView::Overdraw}) {
        view.ClusterDebug=mode;
        Check(viewport.Render(view),viewport.GetLastError());
        const auto& stats=viewport.GetStatistics();
        const auto expected=Count-unsigned(!rejected.empty());
        Check(stats.DrawCalls==expected&&stats.DepthPrepassDrawCalls==expected,
              "Unexpected custom draw count: "+viewport.GetLastError());
        if(!rejected.empty()) {
            const auto& message=viewport.GetLastError();
            Check(message.find(std::string(Guid)+"_10")!=std::string::npos&&message.find(rejected)!=std::string::npos,
                  "Missing mesh identity or rejection reason: "+message);
        }
        std::string error;
        std::vector<std::uint8_t> rgba;
        Check(viewport.ReadPixels(rgba,error)&&rgba.size()==Width*Height*4,error);
        for(unsigned i=0;i<Count;++i) {
            const auto* pixel=rgba.data()+4*((Height/2)*Width+32*i+16);
            const auto& f=provider.Layout(i);
            const bool tint=f.Color>=0&&provider.ShaderRevision!=2;
            const auto close=[](unsigned actual,double ref){return std::abs(double(actual)-ref)<=2;};
            bool ok;
            if(!i&&expected!=Count)ok=!pixel[0]&&!pixel[1]&&!pixel[2];
            else if(mode==ClusterDebugView::SceneDepth) {
                const auto value=255*std::pow(.25+.0625*i,.25);
                ok=close(pixel[0],value)&&close(pixel[1],value)&&close(pixel[2],value);
            }else if(mode==ClusterDebugView::Overdraw) {
                ok=close(pixel[0],64)&&close(pixel[1],128)&&close(pixel[2],191);
            }else {
                const double lighting=.28+.72*.6/std::sqrt(.35*.35+.8*.8+.6*.6);
                ok=close(pixel[0],lighting*255*(tint?.5:1))&&
                   close(pixel[1],lighting*(f.UV<0?255:128)*(tint?.25:1))&&
                   close(pixel[2],lighting*(f.UV<0?255:64)*(tint?.75:1))&&close(pixel[3],tint?128:255);
            }
            Check(ok,"Shader layout "+std::to_string(i)+" diagnostic "+std::to_string(unsigned(mode))+
                " RGBA "+std::to_string(pixel[0])+","+std::to_string(pixel[1])+","+
                std::to_string(pixel[2])+","+std::to_string(pixel[3]));
        }
    }
}

int RunGPU(const char* sdk) {
    std::unique_ptr<IGRuntime> runtime(Export(sdk));
    Check(bool(runtime),"Cannot load Runtime");
    Provider provider;
    std::string error;
    const auto open=[&]{return std::unique_ptr<IRuntimeViewport>(
        runtime->CreateOffscreenRenderer(Width,Height,&provider,error));};
    auto first=open();
    if(!first){std::cout<<"SKIP GPU unavailable: "<<error<<'\n';return 77;}
    auto second=open();Check(bool(second),error);
    RenderView view;view.Scene=runtime->CreateScene("Resident vertices");
    view.ClearColor={0,0,0,1};view.DrawGrid=false;
    view.Camera.Position={0,0,3};
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"View matrix failed");
    for(unsigned i=0;i<Count;++i) {
        auto* node=view.Scene->CreateGameObject("Piece");
        node->AddComponent<IMeshComponent>()->SetMesh({Guid,10+i});
        Check(node->AddComponent<IMeshRendererComponent>()->SetMaterials({Material}),"Cannot bind shader");
    }
    Render(*first,view,provider);Render(*second,view,provider);
    Check(provider.Meshes==Count&&provider.Shaders==1,"Repeated reads within one cache lease");
    first.reset();
    for(unsigned generation=2;generation<=4;++generation) {
        ++provider.Revision;provider.MeshRevision=generation;
        Render(*second,view,provider,generation==3?"nonfinite":"");
        Check(provider.Meshes==Count+generation-1&&provider.Shaders==1,"Mesh revision affected a sibling");
    }
    // Four vertices keep IndexOffset aligned even for an unaligned vertex stride.
    // Each bad revision is bracketed by valid draws at the exact GRHI limit.
    for(const auto stride:{2048u,2052u,2048u,2047u,2048u}) {
        ++provider.Revision;++provider.MeshRevision;provider.FirstStride=stride;
        Render(*second,view,provider,stride==2052?"vertex stride 2052 exceeds 2048":
            stride==2047?"vertex stride 2047 is not 4-byte aligned":"");
        Check(provider.Meshes==Count+provider.MeshRevision-1&&provider.Shaders==1,
              "Vertex stride revision affected a sibling or retried an invalid mesh");
    }
    const unsigned reads=provider.Meshes;
    ++provider.Revision;++provider.ShaderRevision;
    Render(*second,view,provider);
    Check(provider.Meshes==reads&&provider.Shaders==2,"Shader revision reloaded mesh data");
    second.reset();provider.LastRead={};
    auto fresh=open();Check(bool(fresh),error);
    Render(*fresh,view,provider);
    Check(provider.Meshes==reads+Count&&provider.Shaders==3,"Closing the final viewport retained a stale cache");
    std::cout<<"PASS shared resident Shader input, depth, overdraw, revisions and lease lifetime\n";
    return 0;
}
}
int main(int argc,char** argv) {
    try {
        CheckLayouts();
        if(argc==1){std::cout<<"PASS Shader vertex input layout and defaults\n";return 0;}
        Check(argc==2,"Pass Runtime binary directory");
        return RunGPU(argv[1]);
    }catch(const std::exception& failure){std::cerr<<"FAIL "<<failure.what()<<'\n';return 1;}
}
