#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include "RuntimeRenderPreload.h"
#include "RuntimeBuiltinResources.h"
#include "../Renderer/Shaders/GeneratedShaders.h"
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <new>
#include <stdexcept>
#include <thread>

using namespace GRuntime;
namespace {
const ResourceReference MeshRef{"aabbccddeeff00112233445566778899",1};
const ResourceReference MaterialRef{"aabbccddeeff00112233445566778899",2};
const ResourceReference TextureRef{"aabbccddeeff00112233445566778899",3};
const ResourceReference ShaderRef{"aabbccddeeff00112233445566778899",4};
const ResourceReference FileMaterialRef{MaterialRef.Guid,6};
const ResourceReference FileTextureRef{TextureRef.Guid,7};
void Check(bool condition,const std::string& message){if(!condition)throw std::runtime_error(message);}
class Provider:public IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1;
    unsigned MeshLoads=0,TextureLoads=0,MaterialLoads=0,ShaderLoads=0;
    bool Custom=false,MissingMesh=false,MissingTexture=false,MissingMaterial=false,MissingShader=false;
    bool FineGrained=false,ShaderDepthNever=false,DistinctTextures=false;
    bool ThrowTexture=false;
    mutable unsigned BuiltinRevisionQueries=0;
    std::map<std::uint64_t,std::uint64_t> ResourceRevisions{{1,1},{2,1},{3,1},{4,1},{5,1}};
    std::map<std::uint64_t,unsigned> MeshLoadsByID;
    std::array<std::uint8_t,4> Pixel{255,0,0,255};
    std::uint64_t GetRevision()const override{return Revision;}
    std::uint64_t GetResourceRevision(const ResourceReference& reference)const override {
        if(IsBuiltinResource(reference)){++BuiltinRevisionQueries;return Revision;}
        if(!FineGrained)return Revision;
        const auto found=ResourceRevisions.find(reference.LocalID);
        return found==ResourceRevisions.end()?0:found->second;
    }
    bool LoadMesh(const ResourceReference& reference,MeshRenderData& data,std::string& error)override {
        ++MeshLoads;++MeshLoadsByID[reference.LocalID];data={};error.clear();
        if(MissingMesh&&reference==MeshRef){error="Missing mesh fixture";return false;}
        data.VertexCount=3;data.VertexStride=32;data.IndexCount=3;data.IndexOffset=96;data.UVOffset=24;
        const float vertices[]={-.8f,-.8f,0,0,0,1,0,0, .8f,-.8f,0,0,0,1,1,0, 0,.8f,0,0,0,1,.5f,1};
        const std::uint32_t indices[]={0,1,2};data.Bytes.resize(sizeof(vertices)+sizeof(indices));
        std::memcpy(data.Bytes.data(),vertices,sizeof(vertices));std::memcpy(data.Bytes.data()+sizeof(vertices),indices,sizeof(indices));
        data.LocalBounds={{},{.8f,.8f,0}};return true;
    }
    bool LoadTexture(const ResourceReference&,TextureRenderData& data,std::string& error)override {
        ++TextureLoads;data={};if(MissingTexture){error="Missing texture fixture";return false;}
        if(ThrowTexture)throw std::runtime_error("Injected texture exception");
        data.Width=data.Height=1;data.SRGB=false;
        data.Pixels.assign(Pixel.begin(),Pixel.end());error.clear();return true;
    }
    bool LoadMaterial(const ResourceReference& reference,MaterialRenderData& data,std::string& error)override {
        ++MaterialLoads;data={};error.clear();
        if(MissingMaterial){error="Missing material fixture";return false;}
        if(reference==FileMaterialRef){data.BaseColorTexture=FileTextureRef;return true;}
        if(DistinctTextures&&reference.LocalID>=100) {
            data.BaseColorTexture={TextureRef.Guid,reference.LocalID+100};
            return true;
        }
        if(!Custom){data.BaseColorTexture=TextureRef;return true;}
        data.Shader=ShaderRef;data.Textures.push_back({"Base",TextureRef});
        // Fixed model/normal and orthographic view-projection matrices reuse the
        // offline shader. From world +Z looking back, Unity camera right is -X.
        for(unsigned index=0;index<14;++index){
            MaterialPropertyData value;value.Name="Vector"+std::to_string(index);value.Type=ShaderValueType::Float4;
            if(index<12)value.Numbers[index%4]=index==4?-1:1;
            else if(index==12)for(auto& number:value.Numbers)number=1;
            else {value.Numbers[0]=value.Numbers[1]=1;}
            data.Properties.push_back(value);
        }
        return true;
    }
    template<std::size_t N> void Code(ShaderProgramData& program,ShaderProgramFormat format,ShaderProgramPlatform platform,
        const unsigned char(&bytes)[N],const char* entry) {
        ShaderProgramCode code;code.Format=format;code.Platform=platform;code.EntryPoint=entry;
        code.Bytes.assign(bytes,bytes+N);program.Codes.push_back(std::move(code));
    }
    bool LoadShader(const ResourceReference&,ShaderRenderData& data,std::string& error)override {
        ++ShaderLoads;data={};error.clear();if(MissingShader){error="Missing Shader fixture";return false;}
        data.Name="Shared shader fixture";ShaderPassData pass;
        if(ShaderDepthNever){pass.DepthCompare=ShaderDepthCompare::Never;pass.DepthWrite=false;}
        ShaderUniformBlock block;block.Size=224;
        for(unsigned index=0;index<14;++index)block.Members.push_back({"Vector"+std::to_string(index),ShaderValueType::Float4,index*16});
        pass.Vertex.Uniforms.push_back(std::move(block));pass.Fragment.Textures.push_back({"Base",0});
#define ADD(Name,Program) \
        Code(Program,ShaderProgramFormat::SPIRV,ShaderProgramPlatform::Vulkan,EmbeddedShaders::Name##SPIRV,EmbeddedShaders::Name##SPIRVEntry); \
        Code(Program,ShaderProgramFormat::MSL,ShaderProgramPlatform::Apple,EmbeddedShaders::Name##MSL,EmbeddedShaders::Name##MSLEntry); \
        Code(Program,ShaderProgramFormat::DXIL,ShaderProgramPlatform::Direct3D12,EmbeddedShaders::Name##DXIL,EmbeddedShaders::Name##DXILEntry)
        ADD(MeshNoColorVertex,pass.Vertex);ADD(MeshFragment,pass.Fragment);
        data.Passes.push_back(std::move(pass));
        if(!ShaderDepthNever) {
            ShaderPassData depth;
            depth.Name=depth.LightMode="DepthOnly";
            depth.Vertex=data.Passes.front().Vertex;
            ADD(ShadowFragment,depth.Fragment);
            data.Passes.push_back(std::move(depth));
        }
#undef ADD
        return true;
    }
    std::array<unsigned,4> Loads()const{return {MeshLoads,TextureLoads,MaterialLoads,ShaderLoads};}
};
class FileProvider:public Provider {
public:
    unsigned FileQueries=0;
    TexturePrefetchSource FileSource;
    bool ResolveTexturePrefetch(const ResourceReference& reference,TexturePrefetchSource& source)override {
        ++FileQueries;
        if(reference!=TextureRef||FileSource.ArtifactPath.empty())return false;
        source=FileSource;
        return true;
    }
};
class MaskProvider final:public FileProvider {
public:
    ResourceReference LastFileRequest;
    bool ResolveTexturePrefetch(const ResourceReference& ref,TexturePrefetchSource& source)override {
        if(ref!=TextureRef&&ref!=FileTextureRef)return false;
        LastFileRequest=ref;
        return FileProvider::ResolveTexturePrefetch(TextureRef,source);
    }
    bool LoadMaterial(const ResourceReference& ref,MaterialRenderData& data,std::string& error)override {
        if(!Provider::LoadMaterial(ref,data,error))return false;
        data.ShadingModel=MaterialShadingModel::Lit;
        data.AlphaClip=true;
        data.DoubleSided=true;
        return true;
    }
};
class UploadProvider final:public FileProvider,public ITextureUploadSourceProvider {
public:
    unsigned TextureResolutions=0,FileResolutions=0;
    TextureUploadSource PrefetchSource;
    bool ResolveTextureUploadSource(const ResourceReference& reference,TextureUploadSource& source)override {
        if(reference==FileTextureRef) {
            ++FileResolutions;
            static_cast<TexturePrefetchSource&>(source)=FileSource;
            return true;
        }
        if(reference!=TextureRef&&!(DistinctTextures&&reference.Guid==TextureRef.Guid&&reference.LocalID>=200))return false;
        if(PrefetchSource.ArtifactPath.empty()&&!PrefetchSource.ArtifactBytes)return false;
        ++TextureResolutions;source=PrefetchSource;return true;
    }
};
std::array<unsigned,4> Pixel(IRuntimeViewport& viewport,const RenderView& view) {
    Check(viewport.Render(view),viewport.GetLastError());
    std::string error;std::vector<std::uint8_t> pixels;Check(viewport.ReadPixels(pixels,error),error);
    const auto& size=viewport.GetStatistics();const auto offset=(std::size_t(size.Height/2)*size.Width+size.Width/2)*4;
    return {pixels[offset],pixels[offset+1],pixels[offset+2],pixels[offset+3]};
}
void Red(const std::array<unsigned,4>& value){Check(value[0]>100&&value[1]==0&&value[2]==0,"Expected red shared texture");}
void Blue(const std::array<unsigned,4>& value){Check(value[2]>100&&value[0]==0&&value[1]==0,"Expected blue shared texture");}
void Green(const std::array<unsigned,4>& value){Check(value[1]>100&&value[0]==0&&value[2]==0,"Expected green shared texture");}
void Black(const std::array<unsigned,4>& value){Check(value[0]==0&&value[1]==0&&value[2]==0,"Missing/hidden resource rendered stale cached pixels");}
void CheckPendingShadows(IGRuntime& runtime,RenderView view,const TexturePrefetchSource& source) {
    MaskProvider masks;
    masks.FileSource=source;
    view.Scene=runtime.CreateScene("Asynchronous shadow coverage");
    auto* card=view.Scene->CreateGameObject("Cutout");
    card->AddComponent<IMeshComponent>()->SetMesh(MeshRef);
    Check(card->AddComponent<IMeshRendererComponent>()->SetMaterials({MaterialRef}),"Bind cutout");
    auto* sun=view.Scene->CreateGameObject("Sun");
    auto* light=sun->AddComponent<ILightComponent>();
    Check(light&&sun->GetTransform()->SetLocalRotation({0,1,0,0}),"Aim cutout light");
    auto settings=light->GetShadows();
    settings.Enabled=true;settings.Soft=false;settings.Resolution=512;settings.Distance=20;
    settings.CascadeCount=1;settings.CacheStaticCasters=false;
    Check(light->SetShadows(settings),"Enable cutout shadows");
    std::string error;
    std::unique_ptr<IRuntimeViewport> target(runtime.CreateOffscreenRenderer(64,64,&masks,error));
    Check(bool(target),error);
    const auto render=[&]() {
        Check(target->Render(view),target->GetLastError());
        return target->GetStatistics();
    };
    const auto initial=render();
    Check(initial.TexturePrefetchPending&&initial.ShadowMapUpdates==1&&!initial.ShadowDrawCalls&&
          !initial.DrawCalls,"Pending cutout must not create a solid shadow or a visible card");
    // The file exceeds the frame budget. Its first transfer cannot finish it.
    const auto waiting=render();
    Check(waiting.TexturePrefetchPending&&!waiting.ShadowMapUpdates&&!waiting.ShadowDrawCalls&&
          !waiting.DrawCalls,"Unchanged in-flight cutout needlessly rebuilt its shadow atlas");
    for(unsigned i=0;i<400&&target->GetStatistics().TexturePrefetchPending;++i) {
        const auto step=render();
        if(step.TexturePrefetchPending) {
            Check(!step.ShadowMapUpdates&&!step.ShadowDrawCalls,"Rebuilt before cutout publication");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    const auto ready=target->GetStatistics();
    Check(!ready.TexturePrefetchPending&&ready.ShadowMapUpdates==1&&ready.ShadowDrawCalls==1&&
          ready.DrawCalls==1&&masks.FileQueries==1&&!masks.TextureLoads,
          "Published cutout did not enter depth, color and shadows together");
    Check(!render().ShadowMapUpdates,"Completed cutout atlas did not settle");
    ++masks.Revision;
    Check(render().TexturePrefetchPending,"Expected a new cutout after invalidation");
    card->GetTransform()->SetLocalPosition({.125,0,0});
    const auto moved=render();
    Check(moved.TexturePrefetchPending&&moved.ShadowMapUpdates==1&&!moved.ShadowDrawCalls,
          "An incomplete atlas survived a scene change");
    view.EnableTexturePrefetch=false;
    const auto required=render();
    Check(required.ShadowMapUpdates==1&&required.ShadowDrawCalls==1&&masks.TextureLoads==1,
          "Disabling prefetch reused the partial atlas");
    target.reset();
    Check(runtime.DestroyScene(view.Scene),"Release cutout scene");
}
void CheckPendingSurface(IGRuntime& runtime,RenderView view,const TexturePrefetchSource& source) {
    class Surface final:public FileProvider {
    public:
        bool LoadMaterial(const ResourceReference& ref,MaterialRenderData& data,std::string&) override {
            data={};data.ShadingModel=MaterialShadingModel::Lit;data.DoubleSided=true;
            data.Metallic=.65f;data.Roughness=.65f;data.EnvironmentReflections=false;
            data.SpecularHighlights=false;
            if(ref==FileMaterialRef)data.Textures.push_back({"ORMTexture",TextureRef});
            return true;
        }
    } maps;
    maps.FileSource=source;
    view.Scene=runtime.CreateScene("Surface map publication");
    view.EnableTexturePrefetch=true;
    auto* card=view.Scene->CreateGameObject("Lit quad");
    card->AddComponent<IMeshComponent>()->SetMesh(MeshRef);
    auto* material=card->AddComponent<IMeshRendererComponent>();
    Check(material->SetMaterials({MaterialRef}),"Bind plain Lit material");
    auto* sun=view.Scene->CreateGameObject("Sun");
    Check(sun->GetTransform()->SetLocalRotation({0,1,0,0})&&sun->AddComponent<ILightComponent>(),
          "Aim surface test light");
    std::string error;
    std::unique_ptr<IRuntimeViewport> target(runtime.CreateOffscreenRenderer(64,64,&maps,error));
    Check(bool(target),error);
    const auto plain=Pixel(*target,view);
    Check(!target->GetStatistics().TexturePrefetchPending&&!maps.FileQueries,"Unmapped material requested a texture");
    Check(material->SetMaterial(0,FileMaterialRef),"Bind textured Lit material");
    const auto waiting=Pixel(*target,view);
    Check(target->GetStatistics().TexturePrefetchPending&&plain==waiting,
          "A pending ORM map changed the surface's authored scalar parameters");
    for(unsigned i=0;i<400&&target->GetStatistics().TexturePrefetchPending;++i) {
        Check(target->Render(view),target->GetLastError());
        if(target->GetStatistics().TexturePrefetchPending)std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Check(!target->GetStatistics().TexturePrefetchPending&&Pixel(*target,view)!=plain&&
          maps.FileQueries==1&&!maps.TextureLoads&&target->GetStatistics().DepthPrepassDrawCalls==1,
          "Published ORM did not replace the scalar parameters on the existing surface");
    target.reset();
    Check(runtime.DestroyScene(view.Scene),"Release surface scene");
}
void CheckSiblingPublication(IGRuntime& runtime,RenderView view,const TexturePrefetchSource& source) {
    // Start two distinct visible reads. Only the first can be in flight and
    // even its first upload spans multiple frames. A sibling can therefore
    // publish the queued texture without relying on a slow filesystem.
    MaskProvider masks;
    masks.FileSource=source;
    std::string error;
    std::unique_ptr<IRuntimeViewport> a(runtime.CreateOffscreenRenderer(64,64,&masks,error));
    std::unique_ptr<IRuntimeViewport> b(runtime.CreateOffscreenRenderer(64,64,&masks,error));
    Check(a&&b,error);
    const auto add=[](IScene* scene,const ResourceReference& material) {
        auto* node=scene->CreateGameObject("Cutout");
        node->AddComponent<IMeshComponent>()->SetMesh(MeshRef);
        Check(node->AddComponent<IMeshRendererComponent>()->SetMaterials({material}),"Bind shared cutout");
    };
    view.Scene=runtime.CreateScene("Queued coverage");
    view.EnableTexturePrefetch=true;
    add(view.Scene,MaterialRef);
    add(view.Scene,FileMaterialRef);
    auto* sun=view.Scene->CreateGameObject("Sun");
    auto* light=sun->AddComponent<ILightComponent>();
    Check(light&&sun->GetTransform()->SetLocalRotation({0,1,0,0}),"Aim shared cutout light");
    auto settings=light->GetShadows();
    settings.Enabled=true;settings.Soft=false;settings.Resolution=512;settings.Distance=20;
    settings.CascadeCount=1;settings.CacheStaticCasters=false;
    Check(light->SetShadows(settings),"Enable shared cutout shadows");
    Check(a->Render(view),a->GetLastError());
    Check(!a->GetStatistics().DrawCalls&&!a->GetStatistics().ShadowDrawCalls&&
          a->GetStatistics().TexturePrefetchPending&&masks.FileQueries==2,"Expected two pending cutouts");
    RenderView sibling=view;
    sibling.EnableTexturePrefetch=false;
    sibling.Scene=runtime.CreateScene("Synchronous publication");
    add(sibling.Scene,masks.LastFileRequest==FileTextureRef?FileMaterialRef:MaterialRef);
    Check(b->Render(sibling),b->GetLastError());
    Check(b->GetStatistics().DrawCalls==1&&masks.TextureLoads==1,"Second view did not publish a cutout");
    Check(a->Render(view),a->GetLastError());
    const auto& stats=a->GetStatistics();
    Check(stats.TexturePrefetchPending&&stats.ShadowDrawCalls==1&&stats.ShadowMapUpdates==1,
          "The newly available mask did not update the first view's atlas");
    Check(stats.DepthPrepassDrawCalls==1&&stats.DrawCalls==1&&masks.TextureLoads==1,
          "A sibling published a shadow before the matching depth and color");
    b.reset();a.reset();
    Check(runtime.DestroyScene(view.Scene)&&runtime.DestroyScene(sibling.Scene),"Release shared cutout scenes");
}
void CheckPreloads(IGRuntime& runtime,Provider& warm,IRuntimeViewport& unrelated,const RenderView& visible) {
    using Kind=RenderPreloadKind;
    using Item=RenderPreloadItem;
    const std::array request{Item{Kind::Mesh,MeshRef},Item{Kind::Material,MaterialRef}};
    const std::array extra{Item{Kind::VegetationMesh,MeshRef},Item{Kind::Texture,TextureRef}};
    auto* preload=dynamic_cast<IRenderResourcePreloader*>(&runtime);
    Check(preload,"Runtime does not expose render preload across the SDK boundary");
    std::string error;
    Check(!preload->RequestRenderPreload(request,error)&&!error.empty(),"Accepted a missing provider");
    runtime.SetResourceProvider(&warm);
    Check(!preload->RequestRenderPreload(request,error)&&!error.empty(),"Accepted a different provider's viewport");
    const auto open=[&] {
        std::unique_ptr<IRuntimeViewport> result(runtime.CreateOffscreenRenderer(64,64,&warm,error));
        Check(bool(result),error);
        return result;
    };
    auto a=open(),b=open();
    warm.FineGrained=true;
    auto blank=visible;
    blank.Scene=runtime.CreateScene("Preload without drawables");
    Check(blank.Scene,"Cannot create empty preload scene");
    Black(Pixel(*a,blank));
    auto copied=request;
    Check(preload->RequestRenderPreload(copied,error)&&error.empty(),error);
    copied={};
    Check(preload->RequestRenderPreload(extra,error),error);
    auto clear=blank;clear.DrawScene=false;
    Check(a->Render(clear),a->GetLastError());
    Black(Pixel(unrelated,blank));
    Check(warm.Loads()==std::array<unsigned,4>{},"A callback, clear or other provider consumed the queue");
    a.reset();
    Black(Pixel(*b,blank));
    const std::array<unsigned,4> initial{1,1,1,0};
    Check(warm.Loads()==initial,"An empty frame did not prepare exactly the requested resources");
    a=open();
    Check(preload->RequestRenderPreload(request,error),error);
    Red(Pixel(*a,visible));Red(Pixel(*b,visible));
    Check(warm.Loads()==initial,"A repeated request or sibling viewport reloaded prepared resources");

    Check(preload->RequestRenderPreload(request,error),error);
    warm.Pixel={0,0,255,255};++warm.ResourceRevisions[3];++warm.Revision;
    Black(Pixel(*b,blank));
    Check(warm.Loads()==std::array<unsigned,4>{1,2,1,0},"Request did not pick up the latest texture revision");
    Blue(Pixel(*a,visible));Blue(Pixel(*b,visible));
    Check(warm.TextureLoads==2,"A material retained an obsolete binding or reuploaded its dependency");

    warm.Custom=true;++warm.ResourceRevisions[2];++warm.Revision;
    Check(preload->RequestRenderPreload(request,error),error);
    Black(Pixel(*a,blank));
    Check(warm.Loads()==std::array<unsigned,4>{1,2,2,1},"Material preload missed its reflected shader");
    Blue(Pixel(*b,visible));
    const auto bound=warm.Loads();
    Blue(Pixel(*a,visible));
    Check(warm.Loads()==bound&&bound[3]==1,"A sibling reloaded a custom shader or its vertex stream");

    warm.Custom=false;++warm.Revision;++warm.ResourceRevisions[2];++warm.ResourceRevisions[3];
    warm.ThrowTexture=true;
    Check(preload->RequestRenderPreload(request,error)&&preload->RequestRenderPreload(extra,error),error);
    Black(Pixel(*a,blank));
    Check(a->GetLastError().find("Injected texture exception")!=std::string::npos&&warm.TextureLoads==3,
        "Preload swallowed the provider failure or retried a failed dependency within the batch");
    warm.ThrowTexture=false;
    Blue(Pixel(*b,visible));
    Check(warm.TextureLoads==4,"A failed optional preload poisoned the ordinary path at the same revision");

    const std::array unused{Item{Kind::Mesh,{MeshRef.Guid,5}}};
    Check(preload->RequestRenderPreload(unused,error),error);
    runtime.SetResourceProvider(nullptr);
    runtime.SetResourceProvider(&warm);
    Black(Pixel(*a,blank));
    Check(!warm.MeshLoadsByID.contains(5),"Provider detachment did not cancel pending work");
    Check(preload->RequestRenderPreload(unused,error),error);
    a.reset();b.reset();
    Check(!preload->RequestRenderPreload(request,error)&&!error.empty(),"Final viewport left a live queue");
    const auto before=warm.Loads();
    a=open();Black(Pixel(*a,blank));
    Check(warm.Loads()==before,"A new lease inherited the old queue");
    Blue(Pixel(*a,visible));
    Check(warm.MeshLoads==before[0]+1&&warm.TextureLoads==before[1]+1&&warm.MaterialLoads==before[2]+1,
        "Closing the last viewport retained preloaded resources");
    runtime.SetResourceProvider(nullptr);
    Check(runtime.DestroyScene(blank.Scene),"Cannot release preload fixture scene");
}
struct TextureFile {
    std::filesystem::path Path=std::filesystem::temp_directory_path()/
        ("gamesprout-prefetch-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+".rgba");
    ~TextureFile(){std::error_code error;std::filesystem::remove(Path,error);}
};
}
int main(int argc,char** argv) {
    IGRuntime* runtime=nullptr;IRuntimeViewport *first=nullptr,*second=nullptr,*other=nullptr,*later=nullptr;
    Provider provider,separate,targeted,warm;
    FileProvider files;
    UploadProvider prefetched;
    try {
        Check(argc==2,"Pass Runtime binary directory");runtime=Export(argv[1]);Check(runtime,"Cannot load Runtime");
        std::string error;first=runtime->CreateOffscreenRenderer(64,64,&provider,error);
        if(!first){delete runtime;std::cout<<"SKIP GPU unavailable: "<<error<<'\n';return 77;}
        second=runtime->CreateOffscreenRenderer(96,64,&provider,error);Check(second,error);
        auto* scene=runtime->CreateScene("Shared GPU resources");auto* object=scene->CreateGameObject("Triangle");
        object->AddComponent<IMeshComponent>()->SetMesh(MeshRef);
        Check(object->AddComponent<IMeshRendererComponent>()->SetMaterials({MaterialRef}),"Cannot bind material");
        RenderView view;view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};view.Camera.Position={0,0,3};
        view.Camera.Projection.Projection=CameraProjection::Orthographic;view.Camera.Projection.OrthographicHeight=2;
        Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot aim shared-resource camera");
        Red(Pixel(*first,view));Check(provider.Loads()==std::array<unsigned,4>{1,1,1,0},"First viewport did not load each fixture once");
        const auto firstLoads=provider.Loads();Red(Pixel(*second,view));
        Check(provider.Loads()==firstLoads,"Second viewport reread/uploaded shared mesh, texture or material");
        Check(second->Resize(48,96,error),error);Red(Pixel(*second,view));
        Check(provider.Loads()==firstLoads,"Resizing a private target invalidated shared resources");
        auto clear=view;clear.DrawScene=false;Check(first->Render(clear),first->GetLastError());Red(Pixel(*first,view));
        Check(provider.Loads()==firstLoads,"Clear-only frame invalidated shared resources");
        CheckPreloads(*runtime,warm,*first,view);

        separate.Pixel={0,255,0,255};other=runtime->CreateOffscreenRenderer(64,64,&separate,error);Check(other,error);
        const auto green=Pixel(*other,view);Check(green[1]>100&&green[0]==0&&green[2]==0,"Different provider reused another provider's GUID cache");
        Check(separate.Loads()==std::array<unsigned,4>{1,1,1,0}&&provider.Loads()==firstLoads,"Provider cache keys or read counts were not isolated");
        delete other;other=nullptr;

        provider.Pixel={0,0,255,255};++provider.Revision;
        Blue(Pixel(*second,view));const auto secondLoads=provider.Loads();
        Check(secondLoads==std::array<unsigned,4>{2,2,2,0},"Resource revision did not rebuild the shared generation once");
        Blue(Pixel(*first,view));Check(provider.Loads()==secondLoads,"Sibling viewport rebuilt the same generation or dereferenced stale resource pointers");
        delete first;first=nullptr;Blue(Pixel(*second,view));
        Check(provider.Loads()==secondLoads,"Deleting the first viewport released resources still used by its sibling");

        later=runtime->CreateOffscreenRenderer(64,64,&provider,error);Check(later,error);
        provider.Custom=true;++provider.Revision;
        Blue(Pixel(*second,view));const auto shaderLoads=provider.Loads();
        Check(shaderLoads[3]==1&&second->GetStatistics().DrawCalls==1,"Custom Shader did not load/render successfully");
        Blue(Pixel(*later,view));Check(provider.Loads()==shaderLoads,"Second custom-Shader viewport rebuilt canonical geometry, material bindings or native program");
        Blue(Pixel(*second,view));Check(provider.Loads()==shaderLoads,"Repeated custom-Shader rendering reloaded resources");
        delete second;second=nullptr;Blue(Pixel(*later,view));
        Check(provider.Loads()==shaderLoads,"Shared Shader resources depended on the first viewport's lifetime");
        delete later;later=nullptr;

        // Cache leases must not pin a destroyed provider by address forever.
        // No renderer remains: a subsequent renderer must start a fresh cache.
        provider.Custom=false;const auto beforeFresh=provider.Loads();
        first=runtime->CreateOffscreenRenderer(64,64,&provider,error);Check(first,error);Blue(Pixel(*first,view));
        Check(provider.MeshLoads==beforeFresh[0]+1&&provider.TextureLoads==beforeFresh[1]+1&&provider.MaterialLoads==beforeFresh[2]+1,
            "Last viewport destruction left a provider-address cache permanently alive");
        delete first;first=nullptr;
        Check(!runtime->CreateOffscreenRenderer(0xffffffffu,0xffffffffu,&provider,error),"Invalid viewport size unexpectedly succeeded");
        first=runtime->CreateOffscreenRenderer(64,64,&provider,error);Check(first,error);Blue(Pixel(*first,view));
        delete first;first=nullptr;

        // Fine-grained providers keep unrelated resident GPU objects alive even
        // when many project assets are published while both viewports are open.
        targeted.FineGrained=true;
        first=runtime->CreateOffscreenRenderer(64,64,&targeted,error);Check(first,error);
        second=runtime->CreateOffscreenRenderer(64,64,&targeted,error);Check(second,error);
        auto* sibling=scene->CreateGameObject("Same GUID, different mesh LocalID");
        sibling->GetTransform()->SetLocalPosition({10,0,0});
        sibling->AddComponent<IMeshComponent>()->SetMesh({MeshRef.Guid,5});
        Check(sibling->AddComponent<IMeshRendererComponent>()->SetMaterials({MaterialRef}),"Cannot bind sibling material");
        auto* primitive=scene->CreateGameObject("Builtin mesh outside view");
        primitive->GetTransform()->SetLocalPosition({100,0,0});
        primitive->AddComponent<IMeshComponent>()->SetMesh(GetBuiltinMeshReference(PrimitiveType::Cube));
        primitive->AddComponent<IMeshRendererComponent>();
        Red(Pixel(*first,view));Red(Pixel(*second,view));
        auto before=targeted.Loads();
        Check(before==std::array<unsigned,4>{2,1,1,0},"Fine-grained fixtures were not shared between viewports");
        ++targeted.ResourceRevisions[99];++targeted.Revision;
        Red(Pixel(*second,view));Red(Pixel(*first,view));
        Check(targeted.Loads()==before&&first->GetStatistics().SceneSnapshotRebuilds==0&&second->GetStatistics().SceneSnapshotRebuilds==0,
            "An unrelated asset invalidated resident resources or viewport snapshots");
        ++targeted.Revision; // Reimported contents and every resource token are identical.
        Red(Pixel(*first,view));Red(Pixel(*second,view));
        Check(targeted.Loads()==before&&targeted.BuiltinRevisionQueries==0,"An unchanged token/builtin was queried or reloaded");

        targeted.Pixel={0,0,255,255};++targeted.ResourceRevisions[3];++targeted.Revision;
        Blue(Pixel(*second,view));Blue(Pixel(*first,view));
        Check(targeted.Loads()==std::array<unsigned,4>{before[0],before[1]+1,before[2],before[3]},
            "Changing only a texture reloaded mesh/material data or uploaded the texture twice");

        before=targeted.Loads();targeted.MissingMesh=true;targeted.ResourceRevisions[1]=0;++targeted.Revision;
        Black(Pixel(*first,view));Black(Pixel(*second,view));
        Check(targeted.MeshLoads==before[0]+1&&targeted.MeshLoadsByID[5]==1,"Mesh deletion invalidated another LocalID or retried per viewport");
        Black(Pixel(*first,view));Check(targeted.MeshLoads==before[0]+1,"Missing mesh was polled every frame");
        targeted.MissingMesh=false;targeted.ResourceRevisions[1]=2;++targeted.Revision;
        Blue(Pixel(*second,view));Blue(Pixel(*first,view));
        Check(targeted.Loads()==std::array<unsigned,4>{before[0]+2,before[1],before[2],before[3]}&&targeted.MeshLoadsByID[5]==1,
            "Mesh recovery failed or reloaded unaffected subresources");

        before=targeted.Loads();targeted.MissingMaterial=true;targeted.ResourceRevisions[2]=0;++targeted.Revision;
        Black(Pixel(*second,view));Black(Pixel(*first,view));
        targeted.MissingMaterial=false;targeted.ResourceRevisions[2]=2;++targeted.Revision;
        Blue(Pixel(*first,view));Blue(Pixel(*second,view));
        Check(targeted.Loads()==std::array<unsigned,4>{before[0],before[1],before[2]+2,before[3]},"Material deletion/recovery invalidated mesh or texture");

        // A custom Shader intentionally uses a fixed transform in this fixture;
        // remove offscreen fixtures before switching the primary material.
        Check(scene->DestroyGameObject(sibling)&&scene->DestroyGameObject(primitive),"Cannot remove isolation fixtures");
        targeted.Custom=true;++targeted.ResourceRevisions[2];++targeted.Revision;
        Blue(Pixel(*first,view));Blue(Pixel(*second,view));before=targeted.Loads();
        Check(before[3]==1,"Fine-grained custom Shader did not load");
        targeted.ShaderDepthNever=true;++targeted.ResourceRevisions[4];++targeted.Revision;
        Black(Pixel(*second,view));Black(Pixel(*first,view));
        Check(targeted.Loads()==std::array<unsigned,4>{before[0],before[1],before[2],before[3]+1}&&first->GetStatistics().DrawCalls==1,
            "Shader-only change did not rebuild its pipeline/bindings while retaining geometry/materials");
        targeted.ShaderDepthNever=false;++targeted.ResourceRevisions[4];++targeted.Revision;
        Blue(Pixel(*first,view));Blue(Pixel(*second,view));

        before=targeted.Loads();targeted.Pixel={0,255,0,255};++targeted.ResourceRevisions[3];++targeted.Revision;
        Green(Pixel(*second,view));Green(Pixel(*first,view));
        Check(targeted.Loads()==std::array<unsigned,4>{before[0],before[1]+1,before[2],before[3]},
            "Custom material retained a stale texture pointer or reread unchanged material/Shader");
        before=targeted.Loads();targeted.MissingTexture=true;targeted.ResourceRevisions[3]=0;++targeted.Revision;
        Black(Pixel(*first,view));Black(Pixel(*second,view));
        targeted.MissingTexture=false;targeted.ResourceRevisions[3]=4;++targeted.Revision;
        Green(Pixel(*second,view));Green(Pixel(*first,view));
        Check(targeted.Loads()==std::array<unsigned,4>{before[0],before[1]+2,before[2],before[3]},
            "Custom material's failed texture binding did not recover independently");
        before=targeted.Loads();targeted.MissingShader=true;targeted.ResourceRevisions[4]=0;++targeted.Revision;
        Black(Pixel(*second,view));Black(Pixel(*first,view));
        targeted.MissingShader=false;targeted.ResourceRevisions[4]=5;++targeted.Revision;
        Green(Pixel(*first,view));Green(Pixel(*second,view));
        Check(targeted.Loads()==std::array<unsigned,4>{before[0],before[1],before[2],before[3]+2},
            "Missing Shader recovery reread unrelated resources or retained stale program bindings");
        // Reusing a material binding must still prepare canonical vertices
        // when another mesh first uses that same shader.
        before=targeted.Loads();
        auto* geometry=object->GetComponent<IMeshComponent>();
        geometry->SetMesh({MeshRef.Guid,5});
        Green(Pixel(*second,view));
        const auto switched=targeted.Loads();
        Green(Pixel(*first,view));
        geometry->SetMesh(MeshRef);
        Green(Pixel(*first,view));Green(Pixel(*second,view));
        Check(targeted.Loads()==switched&&switched[1]==before[1]&&switched[2]==before[2]&&switched[3]==before[3],
            "A different mesh invalidated a ready shader binding or uploaded its vertices twice");
        delete first;first=nullptr;Green(Pixel(*second,view));delete second;second=nullptr;

        // A material outside the view should become resident without a
        // synchronous provider read, even when mip 0 needs multiple frames.
        // A minified draw must sample the uploaded green mip, not the blue base level.
        TextureFile artifact;
        constexpr std::uint32_t width=2048,height=1025;
        constexpr std::uint64_t mipOffset=std::uint64_t(width)*height*4;
        constexpr std::uint32_t mipWidth=width/2,mipHeight=height/2;
        {
            std::ofstream file(artifact.Path,std::ios::binary);
            const std::vector<std::uint8_t> row=[]{
                std::vector<std::uint8_t> pixels(width*4);
                for(std::size_t x=0;x<pixels.size();x+=4)pixels[x+2]=pixels[x+3]=255;
                return pixels;
            }();
            for(std::uint32_t y=0;y<height;++y)file.write(reinterpret_cast<const char*>(row.data()),row.size());
            std::vector<std::uint8_t> lowerRow(mipWidth*4);
            for(std::size_t x=0;x<lowerRow.size();x+=4)lowerRow[x+1]=lowerRow[x+3]=255;
            for(std::uint32_t y=0;y<mipHeight;++y)
                file.write(reinterpret_cast<const char*>(lowerRow.data()),lowerRow.size());
            Check(bool(file),"Cannot write texture prefetch fixture");
        }
        const auto path=artifact.Path.u8string();
        prefetched.PrefetchSource.ArtifactPath.assign(path.begin(),path.end());
        prefetched.PrefetchSource.ArtifactSize=mipOffset+std::uint64_t(mipWidth)*mipHeight*4;
        prefetched.PrefetchSource.Width=width;prefetched.PrefetchSource.Height=height;prefetched.PrefetchSource.SRGB=false;
        prefetched.PrefetchSource.MipLevels=2;
        prefetched.PrefetchSource.Sampler.MipFilter=TextureFilter::Linear;
        prefetched.PrefetchSource.Subresources={{0,0,width,height,width*4,0},
                                                {1,0,mipWidth,mipHeight,mipWidth*4,mipOffset}};
        // Both providers can serve this file. A provider exposing the
        // extension must never be queried through the file-only method.
        files.FileSource=prefetched.FileSource=prefetched.PrefetchSource;
        first=runtime->CreateOffscreenRenderer(64,64,&files,error);Check(first,error);
        second=runtime->CreateOffscreenRenderer(64,64,&files,error);Check(second,error);
        auto prefetchView=view;prefetchView.EnableTexturePrefetch=true;
        auto sweep=prefetchView;
        sweep.Camera.Projection.Projection=CameraProjection::Perspective;
        sweep.Camera.Projection.VerticalFovRadians=DegreesToRadians(60.f);
        const WorldPoint distant{120,0,-115};
        const auto checkOutside=[&](IRuntimeViewport& viewport) {
            Black(Pixel(viewport,sweep));
            const auto& stats=viewport.GetStatistics();
            Check(!stats.VisibleObjects&&!stats.TexturePrefetchPending&&!stats.PrefetchUploadBytes&&
                !stats.PrefetchedTextures,"An offscreen object beyond 80 m triggered prediction");
        };
        object->GetTransform()->SetLocalPosition(distant-WorldPoint{});
        checkOutside(*first);
        Check(!files.FileQueries&&!files.TextureLoads,"File-only provider predicted a distant texture");
        object->GetTransform()->SetLocalPosition({5,0,0});
        Black(Pixel(*first,prefetchView));
        Check(first->GetStatistics().TexturePrefetchPending&&files.FileQueries==1&&files.TextureLoads==0,
            "Offscreen texture did not enter the prefetch queue once");
        const auto finishFile=[&](IRuntimeViewport& viewport,const RenderView& frame) {
            unsigned completed=0,uploadFrames=0;
            std::uint64_t uploadBytes=0;
            for(unsigned attempt=0;attempt<400&&viewport.GetStatistics().TexturePrefetchPending;++attempt) {
                Check(viewport.Render(frame),viewport.GetLastError());
                const auto& statistics=viewport.GetStatistics();
                completed+=statistics.PrefetchedTextures;
                uploadFrames+=statistics.PrefetchUploadBytes!=0;
                uploadBytes+=statistics.PrefetchUploadBytes;
                if(!statistics.PrefetchUploadBytes)std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            Check(completed==1&&uploadFrames>=2&&uploadBytes==files.FileSource.ArtifactSize,
                "A large prefetched texture was not uploaded incrementally");
        };
        finishFile(*first,prefetchView);
        object->GetTransform()->SetLocalPosition({});
        const auto filePixel=Pixel(*first,prefetchView);
        Green(filePixel);Green(Pixel(*second,view));
        Check(files.TextureLoads==0&&files.FileQueries==1,
            "Entering the view or reusing the texture in a sibling triggered a synchronous read");
        delete first;first=nullptr;delete second;second=nullptr;

        const auto fileSource=prefetched.PrefetchSource;
        CheckPendingShadows(*runtime,prefetchView,fileSource);
        CheckPendingSurface(*runtime,prefetchView,fileSource);
        CheckSiblingPublication(*runtime,prefetchView,fileSource);
        constexpr std::uint64_t budget=8u*1024u*1024u;
        const auto publishMemory=[&] {
            auto bytes=std::make_shared<std::vector<std::uint8_t>>(fileSource.ArtifactSize);
            std::ifstream input(artifact.Path,std::ios::binary);
            Check(bool(input.read(reinterpret_cast<char*>(bytes->data()),bytes->size())),"Read memory fixture");
            prefetched.PrefetchSource=fileSource;
            prefetched.PrefetchSource.ArtifactPath.clear();
            prefetched.PrefetchSource.ArtifactBytes=std::move(bytes);
            ++prefetched.Revision;
            return std::weak_ptr<const std::vector<std::uint8_t>>(prefetched.PrefetchSource.ArtifactBytes);
        };
        first=runtime->CreateOffscreenRenderer(64,64,&prefetched,error);Check(first,error);
        const auto predict=[&] {
            auto lease=publishMemory();
            object->GetTransform()->SetLocalPosition({5,0,0});
            Black(Pixel(*first,prefetchView));
            prefetched.PrefetchSource.ArtifactBytes.reset();
            Check(!lease.expired()&&first->GetStatistics().TexturePrefetchPending,
                "Renderer failed to acquire its own resident texture lease");
            return lease;
        };
        auto lease=predict();
        Black(Pixel(*first,prefetchView));
        Check(!lease.expired()&&first->GetStatistics().PrefetchUploadBytes==budget&&
            first->GetStatistics().PrefetchedTextures==0,"A partial resident mip was published or exceeded its budget");
        Black(Pixel(*first,prefetchView));
        Check(lease.expired()&&first->GetStatistics().PrefetchedTextures==1&&
            first->GetStatistics().PrefetchUploadBytes==fileSource.ArtifactSize-budget,
            "Resident prefetch did not publish the complete texture and release the lease");
        object->GetTransform()->SetLocalPosition({});
        Check(Pixel(*first,prefetchView)==filePixel,"File and resident mip results differ");

        lease=predict();
        Black(Pixel(*first,prefetchView));
        Check(!lease.expired()&&first->GetStatistics().PrefetchUploadBytes==budget,"Expected an in-flight mip");
        const auto resolutions=prefetched.TextureResolutions;
        runtime->SetResourceProvider(&prefetched);
        const RenderPreloadItem promote{RenderPreloadKind::Texture,TextureRef};
        Check(dynamic_cast<IRenderResourcePreloader&>(*runtime).RequestRenderPreload({&promote,1},error),error);
        Black(Pixel(*first,prefetchView));
        runtime->SetResourceProvider(nullptr);
        object->GetTransform()->SetLocalPosition({});
        Check(lease.expired()&&Pixel(*first,prefetchView)==filePixel&&prefetched.TextureLoads==0&&
            prefetched.TextureResolutions==resolutions,"Preload duplicated or discarded a partial resident upload");

        // A shared cache has already consumed memory sources. Neither this
        // viewport nor another one may expand the prediction radius.
        lease=publishMemory();
        const auto priorMemory=prefetched.TextureResolutions;
        object->GetTransform()->SetLocalPosition(distant-WorldPoint{});
        object->GetTransform()->SetLocalScale({18,18,18});
        checkOutside(*first);
        checkOutside(*first);
        Check(prefetched.TextureResolutions==priorMemory&&!prefetched.TextureLoads,
            "A previous memory source broadened prediction");
        runtime->SetResourceProvider(&prefetched);
        Check(dynamic_cast<IRenderResourcePreloader&>(*runtime).RequestRenderPreload({&promote,1},error),error);
        checkOutside(*first);
        runtime->SetResourceProvider(nullptr);
        prefetched.PrefetchSource.ArtifactBytes.reset();
        Check(lease.expired()&&prefetched.TextureResolutions==priorMemory+1&&!prefetched.TextureLoads,
            "Explicit preload did not prepare exactly the requested distant texture");

        // Change only the material, keeping the provider revision and the
        // preloaded texture intact. The sibling now encounters a file source.
        second=runtime->CreateOffscreenRenderer(64,64,&prefetched,error);Check(second,error);
        auto* surface=object->GetComponent<IMeshRendererComponent>();
        Check(surface->SetMaterial(0,FileMaterialRef),"Cannot bind file-backed material");
        checkOutside(*second);
        checkOutside(*first);
        // Move the camera so the offscreen material is reconsidered on both
        // sides of the radius. The 64/48 displacement is exactly 80 metres.
        const auto moveCamera=[&](double distance) {
            auto& camera=sweep.Camera;
            camera.Position=distant-Vector3d{.8*distance,0,-.6*distance};
            Check(TryMakeLookAt(camera.Position,camera.Position+Vector3d{0,0,-1},{0,1,0},camera.View),
                "Cannot aim boundary camera");
        };
        moveCamera(80.001);
        checkOutside(*second);
        Check(!prefetched.FileResolutions&&!prefetched.FileQueries&&!prefetched.TextureLoads,
            "Memory preload enlarged file prediction in a shared viewport");
        moveCamera(80);
        Black(Pixel(*second,sweep));
        Check(prefetched.FileResolutions==1&&second->GetStatistics().TexturePrefetchPending,
            "An eligible file at exactly 80 m did not enter the prediction queue");
        finishFile(*second,sweep);
        sweep.Camera.Position=view.Camera.Position;
        Check(TryMakeLookAt(sweep.Camera.Position,distant,{0,1,0},sweep.Camera.View),"Cannot turn camera");
        Green(Pixel(*first,sweep));
        Check(surface->SetMaterial(0,MaterialRef),"Cannot restore preloaded material");
        Green(Pixel(*second,sweep));
        Check(prefetched.TextureResolutions==priorMemory+1&&prefetched.FileResolutions==1&&
            !prefetched.FileQueries&&!prefetched.TextureLoads,"Sibling reread a preloaded or predicted texture");
        delete second;second=nullptr;
        object->GetTransform()->SetLocalScale({1,1,1});

        lease=predict();
        object->GetTransform()->SetLocalPosition({});
        Check(Pixel(*first,prefetchView)==filePixel&&lease.expired()&&prefetched.TextureLoads==0,
            "First visibility delayed a resident texture or copied it through LoadTexture");
        lease=predict();
        Black(Pixel(*first,prefetchView));
        prefetched.PrefetchSource=fileSource;++prefetched.Revision;
        const auto priorFile=prefetched.TextureResolutions;
        Black(Pixel(*first,prefetchView));
        Check(lease.expired()&&first->GetStatistics().TexturePrefetchPending&&
            prefetched.TextureResolutions==priorFile+1&&!prefetched.FileQueries,
            "Switching to a file kept the old lease or used the wrong provider method");
        // Switch back while the file read may still be running. Only the
        // current generation may satisfy this visible draw.
        lease=publishMemory();
        object->GetTransform()->SetLocalPosition({});
        Check(Pixel(*first,prefetchView)==filePixel&&prefetched.TextureLoads==0,
            "In-flight file read blocked the current resident revision");
        prefetched.PrefetchSource.ArtifactBytes.reset();
        Check(lease.expired(),"Required texture retained a lease after its upload");

        lease=predict();
        Black(Pixel(*first,view));
        Check(lease.expired(),"Disabling prediction retained an unused lease");
        lease=predict();
        delete first;first=nullptr;
        Check(lease.expired(),"Closing the final viewport retained an unused lease");
        first=runtime->CreateOffscreenRenderer(64,64,&prefetched,error);Check(first,error);
        object->GetTransform()->SetLocalPosition({});
        for(bool conflicting:{false,true}) {
            publishMemory();
            if(conflicting)prefetched.PrefetchSource.ArtifactPath=fileSource.ArtifactPath;
            else --prefetched.PrefetchSource.ArtifactSize;
            const auto loads=prefetched.TextureLoads;
            Red(Pixel(*first,prefetchView));
            Check(prefetched.TextureLoads==loads+1&&!prefetched.FileQueries&&
                first->GetLastError().find("Invalid texture prefetch source")!=std::string::npos,
                "Invalid resident source reached disk or hid the synchronous fallback diagnostic");
        }

        // Queue saturation must not lose materials when the camera stops
        // and subsequent frames reuse a complete prepared draw list.
        auto& tiny=prefetched.PrefetchSource;
        tiny={};tiny.Width=tiny.Height=1;tiny.ArtifactSize=4;tiny.SRGB=false;
        tiny.Subresources={{0,0,1,1,4,0}};
        tiny.ArtifactBytes=std::make_shared<const std::vector<std::uint8_t>>(
            std::initializer_list<std::uint8_t>{0,255,0,255});
        prefetched.DistinctTextures=true;++prefetched.Revision;
        object->GetTransform()->SetLocalPosition({5,0,0});
        auto* last=object;
        for(unsigned i=0;i<18;++i) {
            last=scene->CreateGameObject("Offscreen");
            last->GetTransform()->SetLocalPosition({5,0,0});
            last->AddComponent<IMeshComponent>()->SetMesh(MeshRef);
            Check(last->AddComponent<IMeshRendererComponent>()->SetMaterials({{MaterialRef.Guid,100+i}}),
                "Cannot bind offscreen material");
        }
        const auto resolved=prefetched.TextureResolutions,loads=prefetched.TextureLoads;
        Black(Pixel(*first,prefetchView));
        Check(prefetched.TextureResolutions-resolved==16,"Exceeded or underfilled the prediction queue");
        unsigned completed=0;
        for(unsigned i=0;i<24&&first->GetStatistics().TexturePrefetchPending;++i) {
            Black(Pixel(*first,prefetchView));
            const auto& stats=first->GetStatistics();
            Check(stats.PrefetchUploadBytes<=budget,"Deferred predictions exceeded the per-frame budget");
            completed+=stats.PrefetchedTextures;
            Check(prefetched.TextureResolutions-resolved-completed<=16,"Active upload bypassed the prediction limit");
        }
        Check(completed==19&&prefetched.TextureResolutions-resolved==19&&!first->GetStatistics().TexturePrefetchPending,
            "Stationary view dropped or resolved deferred textures repeatedly");
        last->GetTransform()->SetLocalPosition({});
        Green(Pixel(*first,prefetchView));
        Check(prefetched.TextureLoads==loads&&prefetched.TextureResolutions-resolved==19&&!prefetched.FileQueries,
            "Revealing a deferred material missed its prefetched texture");
        delete first;first=nullptr;
        delete runtime;runtime=nullptr;
        std::cout<<"PASS shared GPU resources: provider/viewport isolation, targeted revisions, Shader/texture updates, and incremental offscreen texture prefetch\n";return 0;
    }catch(const std::exception& failure){delete later;delete other;delete second;delete first;delete runtime;std::cerr<<"FAIL "<<failure.what()<<'\n';return 1;}
}
