#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
void Check(bool condition,const std::string& message){if(!condition)throw std::runtime_error(message);}
const GRuntime::ResourceReference MeshRef{"9876543210abcdef9876543210abcdef",1};
const GRuntime::ResourceReference MaterialRef{"9876543210abcdef9876543210abcdef",2};
const GRuntime::ResourceReference ShaderRef{"9876543210abcdef9876543210abcdef",3};
class Provider final : public GRuntime::IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1;
    unsigned Loads=0,Mode=0;
    std::uint64_t GetRevision() const override{return Revision;}
    bool LoadMesh(const GRuntime::ResourceReference&,GRuntime::MeshRenderData& data,std::string& error) override {
        data={};error.clear();data.VertexCount=3;data.VertexStride=24;data.IndexCount=3;data.IndexOffset=72;
        const float vertices[]={-1,-1,0,0,0,1, 1,-1,0,0,0,1, 0,1,0,0,0,1};
        const std::uint32_t indices[]={0,1,2};data.Bytes.resize(sizeof(vertices)+sizeof(indices));
        std::memcpy(data.Bytes.data(),vertices,sizeof(vertices));std::memcpy(data.Bytes.data()+sizeof(vertices),indices,sizeof(indices));
        data.LocalBounds={{0,0,0},{1,1,0}};return true;
    }
    bool LoadTexture(const GRuntime::ResourceReference&,GRuntime::TextureRenderData& data,std::string& error) override {
        data={};error="No texture fixture";return false;
    }
    bool LoadMaterial(const GRuntime::ResourceReference&,GRuntime::MaterialRenderData& data,std::string& error) override {
        data={};data.Shader=ShaderRef;error.clear();return true;
    }
    bool LoadShader(const GRuntime::ResourceReference&,GRuntime::ShaderRenderData& data,std::string& error) override {
        ++Loads;data={};error.clear();data.Name="Invalid metadata fixture";
        if(Mode==0)return true;
        GRuntime::ShaderPassData pass;
        GRuntime::ShaderProgramCode code;code.EntryPoint="main";code.Bytes.resize(20);code.Bytes[0]=3;code.Bytes[1]=2;code.Bytes[2]=35;code.Bytes[3]=7;
        pass.Vertex.Codes.push_back(code);pass.Fragment.Codes.push_back(code);
        if(Mode==1)pass.LightMode="ShadowCaster";
        if(Mode==2)pass.Vertex.Uniforms.push_back({0,176,GRuntime::ShaderUniformSource::Draw,{}});
        if(Mode==8)pass.Vertex.Uniforms.push_back({0,192,GRuntime::ShaderUniformSource::Draw,{}});
        if(Mode==3)pass.Fragment.Uniforms.push_back({0,16,GRuntime::ShaderUniformSource::Material,
            {{"OutOfBounds",GRuntime::ShaderValueType::Float4,4}}});
        if(Mode==4)pass.Fragment.Uniforms.push_back({0,16,GRuntime::ShaderUniformSource::Material,
            {{"A",GRuntime::ShaderValueType::Float4,0},{"B",GRuntime::ShaderValueType::Float,4}}});
        if(Mode==5)pass.Fragment.Uniforms.push_back({0,48,GRuntime::ShaderUniformSource::Frame,{}});
        if(Mode==6)pass.Fragment.Uniforms.push_back({0,64,GRuntime::ShaderUniformSource::Frame,
            {{"Time",GRuntime::ShaderValueType::Float4,0}}});
        if(Mode==7){
            pass.Fragment.Uniforms.push_back({0,64,GRuntime::ShaderUniformSource::Frame,{}});
            pass.Fragment.Uniforms.push_back({1,64,GRuntime::ShaderUniformSource::Frame,{}});
        }
        using Source=GRuntime::ShaderUniformSource;
        if(Mode==10)pass.Fragment.StorageBufferCount=2;
        if(Mode==11)pass.Fragment.Uniforms.push_back({0,16,Source::Cluster,{}});
        if(Mode==12)pass.Fragment.Uniforms.push_back({0,464,Source::SpotShadow,{}});
        if(Mode==13)pass.Vertex.Uniforms.push_back({0,16,Source::Cluster,{}});
        if(Mode==14)pass.Blend=GRuntime::ShaderBlendMode::Alpha;
        if(Mode==15)pass.Fragment.Uniforms.push_back({0,32,Source::Cluster,{}});
        if(Mode==21||Mode==22)pass.DepthCompare=GRuntime::ShaderDepthCompare::Less;
        if(Mode==23||Mode==24)pass.DepthCompare=GRuntime::ShaderDepthCompare::Always;
        if(Mode==25)pass.DepthTest=false;
        if(Mode==26)pass.DepthCompare=GRuntime::ShaderDepthCompare::Greater;
        data.Passes.push_back(std::move(pass));
        if(Mode==14||(Mode>=16&&Mode<=21)||Mode==24) {
            auto depth=data.Passes.front();
            depth.Name=depth.LightMode="DepthOnly";
            depth.Blend=GRuntime::ShaderBlendMode::Opaque;
            depth.Fragment.Codes.front().EntryPoint="depth";
            if(Mode==16)depth.Cull=GRuntime::ShaderCullMode::Off;
            if(Mode==17)depth.Vertex.Codes.front().Bytes.back()=7;
            if(Mode==18) {
                depth.Fragment.Uniforms.push_back({0,16,Source::Cluster,{}});
                depth.Fragment.StorageBufferCount=2;
            }
            if(Mode==19)depth.Fragment.Textures.push_back({"MissingCoverage",0});
            if(Mode==20)depth.Fragment.Uniforms.push_back({0,16,Source::Material,{{"UnboundCutoff",GRuntime::ShaderValueType::Float,0}}});
            data.Passes.push_back(std::move(depth));
        }
        return true;
    }
};
}
int main(int argc,char** argv) {
    GRuntime::IGRuntime* runtime=nullptr;GRuntime::IRuntimeViewport* viewport=nullptr;
    try {
        Check(argc==2,"Pass Runtime binary directory");runtime=Export(argv[1]);Check(runtime,"Cannot load Runtime");
        Provider provider;std::string error;viewport=runtime->CreateOffscreenRenderer(32,32,&provider,error);
        if(!viewport){delete runtime;std::cout<<"SKIP GPU unavailable: "<<error<<'\n';return 77;}
        auto* scene=runtime->CreateScene("Invalid Shader metadata");auto* object=scene->CreateGameObject("Triangle");
        object->AddComponent<GRuntime::IMeshComponent>()->SetMesh(MeshRef);
        Check(object->AddComponent<GRuntime::IMeshRendererComponent>()->SetMaterials({MaterialRef}),"Cannot set material");
        GRuntime::RenderView view;view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};view.Camera.Position={0,0,3};
        Check(GRuntime::TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim camera");
        static constexpr std::array expected{
            "ForwardPlus","ForwardPlus","ObjectToClip","member layout","overlap","GameSproutFrame",
            "GameSproutFrame","GameSproutFrame","ObjectToClip","requires a DepthOnly","two fragment storage",
            "two fragment storage","SpotShadow","final 16-byte","Unexpected DepthOnly","final 16-byte",
            "culling state","reuse the ForwardPlus vertex","before it has been built","material textures","material properties",
            "cannot use strict Less","cannot use strict Less","requires DepthTest and LessEqual",
            "requires DepthTest and LessEqual","requires DepthTest and LessEqual","requires DepthTest and LessEqual"};
        for(unsigned mode=0;mode<expected.size();++mode) {
            provider.Mode=mode;++provider.Revision;const auto before=provider.Loads;
            Check(viewport->Render(view),viewport->GetLastError());
            Check(viewport->GetStatistics().DrawCalls==0&&viewport->GetStatistics().SkippedObjects==1,"Invalid Shader silently used preview draw");
            const auto diagnostic=viewport->GetLastError();Check(!diagnostic.empty(),"Invalid Shader produced no diagnostic");
            Check(diagnostic.find(expected[mode])!=std::string::npos,
                "Unexpected diagnostic for case "+std::to_string(mode)+": "+diagnostic);
            Check(viewport->Render(view)&&provider.Loads==before+1,"Invalid Shader provider was polled every frame");
            std::vector<std::uint8_t> pixels;Check(viewport->ReadPixels(pixels,error),error);
            const auto center=(16u*32u+16u)*4u;
            Check(pixels[center]==0&&pixels[center+1]==0&&pixels[center+2]==0,"Invalid Shader drew unrelated fallback pixels");
        }
        delete viewport;viewport=nullptr;delete runtime;runtime=nullptr;
        std::cout<<"PASS invalid Shader metadata is diagnosed, cached and never rendered with preview fallback\n";return 0;
    }catch(const std::exception& failure){delete viewport;delete runtime;std::cerr<<"FAIL "<<failure.what()<<'\n';return 1;}
}
