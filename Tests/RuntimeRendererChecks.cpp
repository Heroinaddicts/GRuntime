#include "GRuntimeExport.h"
#include "RuntimePhysicsApi.h"
#include "RuntimeRenderApi.h"
#include "RuntimeUIApi.h"
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>

static void Check(bool condition,const std::string& message) {if(!condition) throw std::runtime_error(message);}
static void Float(std::vector<std::uint8_t>& bytes,float value) {
    std::uint8_t data[4];std::memcpy(data,&value,4);bytes.insert(bytes.end(),data,data+4);
}
class Provider final : public GRuntime::IRuntimeResourceProvider {
public:
    std::uint64_t Revision=1,BlueRevision=0;
    std::vector<GRuntime::ResourceReference> TerrainMaterials;
    std::array<std::array<float,4>,3> TerrainWeights{};
    bool MissingBlue=false;
    int MeshLoads=0,TextureLoads=0,MaterialLoads=0;
    bool UV=true,Color=true,SRGB=true,BadIndex=false,Missing=false,DiagonalNormal=false,MissingMaterial=false,MissingTexture=false;
    std::uint8_t Green=255;
    std::uint64_t GetRevision() const override {return Revision+BlueRevision;}
    std::uint64_t GetResourceRevision(const GRuntime::ResourceReference& reference) const override {
        return reference.LocalID==9 ? GetRevision() : Revision;
    }
    bool LoadMesh(const GRuntime::ResourceReference&,GRuntime::MeshRenderData& data,std::string& error) override {
        ++MeshLoads;data={};
        if(Missing) {error="Missing prepared mesh fixture";return false;}
        data.VertexCount=3;data.VertexStride=24+(Color?16:0)+(UV?8:0);data.ColorOffset=Color?24:-1;data.UVOffset=UV?(Color?40:24):-1;
        const float positions[3][3]={{-1,-1,0},{1,-1,0},{0,1,0}};
        data.TerrainMaterials=TerrainMaterials;
        if(!TerrainMaterials.empty())data.Sections={{0,3,0}};
        for(std::size_t vertex=0;vertex<TerrainWeights.size();++vertex) {
            for(float value:positions[vertex]) Float(data.Bytes,value);
            Float(data.Bytes,DiagonalNormal?1.0f:0.0f);Float(data.Bytes,DiagonalNormal?1.0f:0.0f);Float(data.Bytes,DiagonalNormal?0.0f:1.0f);
            if(Color) for(float weight:TerrainWeights[vertex]) Float(data.Bytes,TerrainMaterials.empty()?1.0f:weight);
            if(UV) {Float(data.Bytes,0.5f);Float(data.Bytes,0.5f);}
        }
        data.IndexOffset=data.Bytes.size();data.IndexCount=3;
        for(std::uint32_t index:{0u,1u,BadIndex?99u:2u}) {
            data.Bytes.push_back(std::uint8_t(index));data.Bytes.push_back(0);data.Bytes.push_back(0);data.Bytes.push_back(0);
        }
        data.LocalBounds={{0,0,0},{1,1,0}};return true;
    }
    bool LoadTexture(const GRuntime::ResourceReference&,GRuntime::TextureRenderData& data,std::string& error) override {
        ++TextureLoads;data={};data.Width=2;data.Height=2;data.SRGB=SRGB;
        if(MissingTexture) {data={};error="Missing prepared texture fixture";return false;}
        data.Pixels={0,Green,0,255,0,Green,0,255,0,Green,0,255,0,Green,0,255};return true;
    }
    bool LoadMaterial(const GRuntime::ResourceReference& reference,GRuntime::MaterialRenderData& data,std::string& error) override {
        ++MaterialLoads;data={};
        if(MissingMaterial) {error="Missing prepared material fixture";return false;}
        if(reference.LocalID==2) data.BaseColorTexture={"0123456789abcdef0123456789abcdef",3};
        if(reference.LocalID==4) data.BaseColor={1,0,0,1};
        if(reference.LocalID==9) {
            if(MissingBlue) {error="Missing terrain target";return false;}
            data.BaseColor={0,0,1,1};
            data.SortingPriority=35;
        }
        if(reference.LocalID==10) {
            data.ShadingModel=GRuntime::MaterialShadingModel::Lit;
            data.BaseColor={0,0,0,1};
            data.EmissionColor={0,0,.5f,1};
            data.SortingPriority=-40;
        }
        return true;
    }
    bool LoadFont(const GRuntime::ResourceReference& reference,GRuntime::FontRenderData& data,std::string& error) override {
        if(reference.LocalID!=6)return IRuntimeResourceProvider::LoadFont(reference,data,error);
        data={};
        data.Atlas={reference.Guid,7};data.PixelSize=2;data.Ascent=2;
        data.Glyphs={{0x6C49,0,0,2,2,0,-2,2}};
        return true;
    }
};
class Probe final : public GRuntime::IRuntimeListener {
public:
    int Calls=0;
    void OnSceneNodeEvent(const GRuntime::SceneNodeEvent&) override {++Calls;}
};
static std::array<int,4> Center(GRuntime::IRuntimeViewport& renderer) {
    std::vector<std::uint8_t> pixels;std::string error;
    Check(renderer.ReadPixels(pixels,error),error);
    const auto& extent=renderer.GetStatistics();
    const auto offset=(std::size_t(extent.Height/2)*extent.Width+extent.Width/2)*4;
    Check(pixels.size()==std::size_t(extent.Width)*extent.Height*4,"Readback extent mismatch");
    return {pixels[offset],pixels[offset+1],pixels[offset+2],pixels[offset+3]};
}
#include "RuntimeSceneToolsChecks.h"
static void CheckWorldGrid(GRuntime::IRuntimeViewport& renderer,GRuntime::RenderView view) {
    using namespace GRuntime;
    const auto gridPixels=[&](WorldPoint eye,double direction) {
        view.Camera.Position=eye;
        Check(TryMakeLookAt(eye,eye+Vector3d{0,direction,0},{0,0,-1},view.Camera.View),"Vertical grid camera failed");
        Check(renderer.Render(view),renderer.GetLastError());
        std::vector<std::uint8_t> pixels;
        std::string error;
        Check(renderer.ReadPixels(pixels,error),error);
        Check(pixels.size()==128*128*4,"Grid readback extent mismatch");
        std::size_t count=0;
        for(std::size_t i=0;i<pixels.size();i+=4) if(pixels[i]||pixels[i+1]||pixels[i+2])++count;
        return count;
    };
    // Above 32 m the frame origin jumps to Y=64. The reference plane must stay below the eye.
    const auto sky=gridPixels({0,40,0},1);
    const auto ground=gridPixels({0,40,0},-1);
    std::cout<<"World grid at 40 m: sky="<<sky<<", ground="<<ground<<" pixels\n";
    Check(sky==0 && ground>20,"Reference grid moved into the sky after a vertical origin shift");
    Check(gridPixels({0,31.9,0},-1)>20 && gridPixels({0,32.1,0},-1)>20,
          "Reference grid disappeared across a render tile boundary");
    Check(gridPixels({0,-40,0},1)>20 && gridPixels({0,-40,0},-1)==0,"Reference grid followed the camera below ground");
    // A narrow orthographic frustum brackets the plane and excludes its finite extent off-axis.
    auto& projection=view.Camera.Projection;
    projection.Projection=CameraProjection::Orthographic;
    projection.OrthographicHeight=16;
    projection.FarPlane=39.9f;
    Check(gridPixels({0,40,0},-1)==0,"Reference grid is above world Y=0");
    projection.FarPlane=40.1f;
    Check(gridPixels({0,40,0},-1)>20,"Reference grid is below world Y=0");
    Check(gridPixels({128,10,0},-1)==0 && gridPixels({0,10,-128},-1)==0,
          "Reference grid repeated at a horizontal render origin");
}
static void CheckTerrainMaterials(GRuntime::IGRuntime& runtime,
        GRuntime::IRuntimeViewport& renderer,Provider& provider) {
    using namespace GRuntime;
    const std::string guid="0123456789abcdef0123456789abcdef";
    const ResourceReference mesh{guid,1},greenTexture{guid,2},red{guid,4},white{guid,5},blue{guid,9},litBlue{guid,10};
    RenderView view;
    view.Scene=runtime.CreateScene("Terrain material weights");
    Check(view.Scene,"Cannot create terrain scene");
    auto* terrain=view.Scene->CreateGameObject("Painted triangle");
    terrain->AddComponent<IMeshComponent>()->SetMesh(mesh);
    auto* surface=terrain->AddComponent<IMeshRendererComponent>();
    Check(surface->SetMaterials({greenTexture}),"Cannot set the terrain's fallback material");
    view.DrawGrid=false;
    view.ClearColor={0,0,0,1};
    view.Camera.Position={0,0,3};
    view.Camera.Projection.Projection=CameraProjection::Orthographic;
    view.Camera.Projection.OrthographicHeight=2;
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Terrain camera");

    std::string error;
    const auto render=[&] {
        Check(renderer.Render(view),renderer.GetLastError());
        std::vector<std::uint8_t> pixels;
        Check(renderer.ReadPixels(pixels,error),error);
        Check(pixels.size()==128*128*4,"Terrain readback extent mismatch");
        return pixels;
    };
    const auto publish=[&] {
        ++provider.Revision;
        return render();
    };
    const auto expect=[](const std::vector<std::uint8_t>& pixels,float r,float g,float b,const char* message,int row=64) {
        const auto* p=pixels.data()+(row*128+64)*4;
        Check(std::abs(p[0]-r)<=2&&std::abs(p[1]-g)<=2&&std::abs(p[2]-b)<=2,
            std::string(message)+" (RGB "+std::to_string(p[0])+", "+std::to_string(p[1])+", "+std::to_string(p[2])+")");
    };

    provider.DiagonalNormal=false;
    provider.Color=false;
    provider.TerrainMaterials={red};
    const auto base=publish();
    const float brightness=base[(64*128+64)*4];
    Check(brightness>120,"Terrain base did not override the renderer slot without a color stream");
    expect(base,brightness,0,0,"Terrain base was tinted by the renderer slot");
    provider.TerrainMaterials={ResourceReference{}};
    expect(publish(),0,brightness,0,"Empty terrain base lost the renderer's texture");
    Check(surface->SetMaterials({}),"Cannot clear the terrain's fallback material");
    expect(render(),brightness,brightness,brightness,"Empty terrain base and slot lost the default material");

    provider.Color=true;
    provider.TerrainMaterials={red,greenTexture,blue};
    provider.TerrainWeights.fill({.25f,.5f,0,0});
    const auto mixed=publish();
    expect(mixed,.25f*brightness,.25f*brightness,.5f*brightness,"Terrain R/G weights or textured layer were lost");
    const auto mixedCenter=Center(renderer);
    std::cout<<"Terrain GPU: base red "<<brightness<<", 25% base + 25% textured green + 50% blue = RGB ("
             <<mixedCenter[0]<<", "<<mixedCenter[1]<<", "<<mixedCenter[2]<<")\n";
    const int meshLoads=provider.MeshLoads;
    provider.MissingBlue=true;
    ++provider.BlueRevision;
    expect(render(),.75f*brightness,.25f*brightness,0,"Missing target weight did not return to the base");
    provider.MissingBlue=false;
    ++provider.BlueRevision;
    Check(render()==mixed&&provider.MeshLoads==meshLoads,"A target-only revision failed to restore the blend independently of the mesh");
    // The denominator for the first overlay varies across this triangle.
    // Computing its alpha per vertex instead of per pixel darkens the middle.
    provider.TerrainWeights.fill({.75f,0,0,0});
    provider.TerrainWeights[2]={0,1,0,0};
    const auto gradient=publish();
    for(int row:{32,96}) {
        const float t=(row+.5f)/128;
        expect(gradient,.25f*t*brightness,.75f*t*brightness,(1-t)*brightness,
            "Terrain blend normalized weights before interpolation",row);
    }
    provider.TerrainWeights.fill({.25f,.5f,0,0});
    provider.TerrainMaterials[2]={};
    expect(publish(),.75f*brightness,.25f*brightness,0,"Empty target weight did not return to the base");

    // Four channels share one section. Lit emission contributes 0.5 * 0.5 in linear blue.
    provider.TerrainMaterials={red,greenTexture,blue,white,litBlue};
    provider.TerrainWeights.fill({.125f,.125f,.25f,.5f});
    expect(publish(),.25f*brightness,.375f*brightness,.375f*brightness+63.75f,
        "Terrain RGBA channels, material priorities or Lit emission changed the weighted sum");

    // The top vertex is green. With an orthographic height of two its
    // barycentric weight at pixel row y is 1 - (y + 0.5) / 128.
    provider.TerrainMaterials={red,greenTexture};
    provider.TerrainWeights={};
    provider.TerrainWeights[2][0]=1;
    const auto painted=publish();
    for(int row:{32,96}) {
        const float t=(row+.5f)/128;
        expect(painted,t*brightness,(1-t)*brightness,0,"Terrain weights were not interpolated across the triangle",row);
    }
    auto previewMesh=std::make_shared<MeshRenderData>();
    Check(provider.LoadMesh(mesh,*previewMesh,error),error);
    provider.TerrainWeights={};
    const auto unpainted=publish();
    expect(unpainted,brightness,0,0,"Zero terrain weights did not preserve the base");
    const std::array<RenderMeshPreview,1> previews{RenderMeshPreview{terrain->GetInstanceID(),1,previewMesh}};
    view.MeshPreviews=previews;
    Check(render()==painted,"Terrain mesh preview disagreed with the published per-vertex blend");
    view.MeshPreviews={};
    Check(render()==unpainted,"Clearing terrain preview did not restore the published mesh");
}

static void CheckUI(GRuntime::IGRuntime& runtime,GRuntime::IRuntimeViewport& renderer) {
    using namespace GRuntime;
    auto* scene=runtime.CreateScene("Screen UI");Check(scene,"Cannot create UI scene");
    auto* canvas=scene->CreateGameObject("Canvas");
    auto* canvasComponent=canvas->AddComponent<ICanvasComponent>();
    Check(canvasComponent&&canvasComponent->SetReferenceResolution({128,128}),"Cannot configure Canvas");
    Check(canvas->AddComponent<IRectTransformComponent>(),"Canvas rectangle unavailable");
    auto* panel=scene->CreateGameObject("Panel",canvas);
    panel->AddComponent<IRectTransformComponent>()->SetSizeDelta({80,60});
    auto* panelImage=panel->AddComponent<IImageComponent>();panelImage->SetColor({1,0,0,0.5f});
    auto* sprite=scene->CreateGameObject("Top-left Image",canvas);
    auto* spriteRect=sprite->AddComponent<IRectTransformComponent>();
    spriteRect->SetAnchors({0,1},{0,1});spriteRect->SetPivot({0,1});
    spriteRect->SetAnchoredPosition({8,-8});spriteRect->SetSizeDelta({16,16});
    const std::string guid="0123456789abcdef0123456789abcdef";
    sprite->AddComponent<IImageComponent>()->SetTexture({guid,3});
    auto* label=scene->CreateGameObject("Text",panel);
    label->AddComponent<IRectTransformComponent>()->SetSizeDelta({75,50});
    auto* text=label->AddComponent<ITextComponent>();
    Check(text&&text->SetFontSize(18)&&text->SetText("UI"),"Cannot configure text fixture");

    RenderView view;view.Scene=scene;view.DrawScene=false;view.DrawUI=true;view.ClearColor={0,0,0,1};
    Check(renderer.Render(view),renderer.GetLastError());
    RenderedCamera camera;
    Check(!renderer.GetRenderedCamera(camera)&&renderer.GetStatistics().UIDrawCalls==3,"UI-only view requires a camera or lost draws");
    std::vector<std::uint8_t> pixels;std::string error;
    Check(renderer.ReadPixels(pixels,error),error);
    const auto pixel=[&](unsigned x,unsigned y,unsigned channel) {return pixels[(y*128u+x)*4u+channel];};
    Check(pixel(35,47,0)>=127&&pixel(35,47,0)<=129&&pixel(35,47,1)==0,"UI panel did not alpha blend over the clear color");
    Check(pixel(12,12,1)==255&&pixel(12,115,1)==0,"UI texture not drawn at the top-left layout rectangle");
    unsigned white=0;
    for(unsigned y=45;y<83;++y)for(unsigned x=40;x<88;++x)
        if(pixel(x,y,0)>200&&pixel(x,y,1)>200&&pixel(x,y,2)>200)++white;
    Check(white>20,"Fallback font did not render visible glyphs");

    text->SetFont({guid,6});
    Check(text->SetText("\xE6\xB1\x89"),"Cannot set UTF-8 text");
    Check(renderer.Render(view),renderer.GetLastError());
    Check(renderer.ReadPixels(pixels,error),error);
    Check(pixel(64,64,0)==0&&pixel(64,64,1)==255,"Prepared UTF-8 font glyph did not sample its atlas");
    text->SetText("");
    Check(renderer.Render(view)&&renderer.ReadPixels(pixels,error),renderer.GetLastError()+error);
    Check(pixel(64,64,0)>=127&&pixel(64,64,1)==0,"Clearing Text retained cached geometry");

    view.DrawScene=true;view.DrawGrid=false;
    Check(renderer.Render(view),renderer.GetLastError());
    Check(renderer.GetStatistics().UIDrawCalls==2&&renderer.GetRenderedCamera(camera),"UI overlay failed with a 3D depth target");
    const auto nativeUI=pixels;
    auto project=runtime.GetProjectSettings();
    for(auto mode:{AntiAliasingMode::SSAA2x,AntiAliasingMode::SSAA4x,AntiAliasingMode::Off}) {
        project.AntiAliasing=mode;
        Check(runtime.SetProjectSettings(project,error),error);
        for(bool withScene:{true,false}) {
            view.DrawScene=withScene;
            Check(renderer.Render(view)&&renderer.ReadPixels(pixels,error),renderer.GetLastError()+error);
            const auto& stats=renderer.GetStatistics();
            Check(pixels==nativeUI&&stats.UIDrawCalls==2&&stats.DrawCalls==2u+unsigned(withScene&&mode!=AntiAliasingMode::Off),
                  "Project SSAA changed the Canvas or added a UI-only resolve");
        }
    }
    view.DrawScene=false;
    view.UIPreviewObjectID=canvas->GetInstanceID();
    Check(renderer.Render(view)&&renderer.ReadPixels(pixels,error),renderer.GetLastError()+error);
    Check(pixel(5,64,2)==0&&pixel(11,64,2)>200,"Canvas preview did not draw a bounded 2D selection frame");
    Check(runtime.PickUIScreenPreview(scene,view.UIPreviewObjectID,{128,128},{22,22})==sprite->GetInstanceID(),
        "Canvas preview hit test did not use its framed layout");
    Check(!runtime.PickUIScreenPreview(scene,view.UIPreviewObjectID,{128,128},{5,64}),
        "Canvas preview intercepted a click outside its frame");
    canvasComponent->SetRenderMode(CanvasRenderMode::WorldSpace);
    Check(renderer.Render(view)&&renderer.GetStatistics().UIDrawCalls==0,"World-space Canvas entered the screen-space preview");
    canvasComponent->SetRenderMode(CanvasRenderMode::ScreenSpace);
    view.UIPreviewObjectID=0;

    Check(renderer.Render(view)&&renderer.ReadPixels(pixels,error),renderer.GetLastError()+error);
    Check(pixel(12,12,1)==255,"UI fixture lost its original placement before rotation");
    Check(sprite->GetTransform()->SetLocalRotation({0,0,0.70710678f,0.70710678f}),"Cannot rotate sprite about its upper-left pivot");
    Check(renderer.Render(view)&&renderer.ReadPixels(pixels,error),renderer.GetLastError()+error);
    Check(pixel(12,4,1)==255&&pixel(12,12,1)==0,"Game UI did not update its clipped and rotated sprite");

    view.UIPreviewObjectID=sprite->GetInstanceID();
    view.UIScreenPreviewLayoutSize={128,64};
    Check(renderer.Render(view)&&renderer.ReadPixels(pixels,error),renderer.GetLastError()+error);
    Check(pixel(15,39,1)==255&&pixel(15,35,1)==0,"Rotated Scene UI was not clipped by its canvas frame");
    Check(runtime.PickUIScreenPreview(scene,view.UIPreviewObjectID,{128,128},{15.5f,39.5f},{128,64})==sprite->GetInstanceID()&&
        !runtime.PickUIScreenPreview(scene,view.UIPreviewObjectID,{128,128},{15,35},{128,64}),
        "Scene preview rendering and picking disagreed at the canvas clip");

    UIDebugDrawList overlay;
    overlay.Triangles.push_back({{13,38},{20,38},{13,44},{1,0,1,1}});
    view.UIScreenDebugDraw=&overlay;
    Check(renderer.Render(view)&&renderer.ReadPixels(pixels,error),renderer.GetLastError()+error);
    Check(pixel(15,39,0)==255&&pixel(15,39,1)==0&&pixel(15,39,2)==255,"Host screen overlay did not draw over Scene UI");
    const auto overlayStats=renderer.GetStatistics();
    Check(renderer.Render(view)&&renderer.ReadPixels(pixels,error),renderer.GetLastError()+error);
    Check(pixel(15,39,0)==255&&pixel(15,39,1)==0&&pixel(15,39,2)==255&&
          renderer.GetStatistics().DrawCalls==overlayStats.DrawCalls&&renderer.GetStatistics().Triangles==overlayStats.Triangles,
          "An unchanged overlay lost its color or draw statistics");
    overlay.Triangles.front().Tint={0,0,1,1};
    Check(renderer.Render(view)&&renderer.ReadPixels(pixels,error),renderer.GetLastError()+error);
    Check(pixel(15,39,0)==0&&pixel(15,39,1)==0&&pixel(15,39,2)==255,"Overlay reused the previous in-place tint");
    overlay.Triangles.clear();
    Check(renderer.Render(view)&&renderer.ReadPixels(pixels,error),renderer.GetLastError()+error);
    Check(pixel(15,39,1)==255&&renderer.GetStatistics().DrawCalls+1==overlayStats.DrawCalls&&
          renderer.GetStatistics().Triangles+1==overlayStats.Triangles,"An empty overlay left stale geometry");
    view.UIScreenDebugDraw=nullptr;
    view.UIPreviewObjectID=0;
    view.DrawScene=true;
    view.DrawUI=false;
    Check(renderer.Render(view)&&renderer.GetStatistics().UIDrawCalls==0,"UI was drawn when disabled on this view");
}

static void CheckPhysicsPresentation(GRuntime::IGRuntime& runtime,
        GRuntime::IRuntimeViewport& renderer) {
    using namespace GRuntime;
    auto* scene=runtime.CreateScene("Display interpolation");
    auto* actor=scene->CreateGameObject("Physics root");
    actor->GetTransform()->SetLocalPosition({-1.25f,0,0});
    auto* body=actor->AddComponent<IRigidbodyComponent>();
    auto settings=body->GetSettings();
    settings.GravityFactor=0;
    settings.LinearDamping=0;
    settings.Interpolate=true;
    Check(actor->AddComponent<IBoxColliderComponent>()&&body->SetSettings(settings),"Interpolation body");
    auto* child=scene->CreateGameObject("Drawn child",actor);
    child->GetTransform()->SetLocalScale({.3f,.3f,.3f});
    child->AddComponent<IMeshComponent>()->SetMesh({"0123456789abcdef0123456789abcdef",1});
    child->AddComponent<IMeshRendererComponent>();
    auto* camera=scene->CreateGameObject("Child camera",actor)->AddComponent<ICameraComponent>();

    RenderView view;view.Scene=scene;view.Camera.Position={0,0,3};view.DrawGrid=false;
    view.ClearColor={0,0,0,1};
    Check(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Test camera");
    std::string error;
    Check(runtime.BeginExecution(error),error);
    Check(body->SetLinearVelocity({10,0,0}),"Test body velocity");
    runtime.AdvanceFrame(.25f,2,.125f,0);
    Check(renderer.Render(view)&&Center(renderer)[0]>32,"The mesh skipped the first interpolated position");
    SceneRaycastHit hit;
    Check(renderer.Raycast(scene,{{0,0,3},{0,0,-1}},hit)&&hit.ObjectID==child->GetInstanceID(),
        "Viewport raycast missed the displayed position");
    runtime.AdvanceFrame(.0875f,0,.125f,.7f);
    Check(renderer.Render(view)&&Center(renderer)[0]==0,"The renderer reused a stale display pose on a zero-step frame");
    Check(renderer.GetStatistics().SceneSnapshotRebuilds==0,"Display interpolation rebuilt the scene snapshot");
    Check(!renderer.Raycast(scene,{{0,0,3},{0,0,-1}},hit),"Picking used a stale display pose");
    Mat4d displayView;
    Check(camera->GetPresentationViewMatrix(displayView)&&std::abs(displayView(0,3)+.875f)<.002f,
        "A camera child did not use the same interpolated position");
    Check(runtime.EndExecution(error),error);
}

static void CheckPresentation(GRuntime::IGRuntime& runtime,
                              Provider& provider, GRuntime::IRuntimeViewport& offscreen) {
    using namespace GRuntime;
    std::string error;
    auto* offline=dynamic_cast<IPresentationControl*>(&offscreen);
    Check(offline && !offline->SupportsPresentationMode(PresentationMode::VSync) &&
          offline->GetPresentationMode()==PresentationMode::Unavailable &&
          !offline->SetPresentationMode(PresentationMode::VSync,error) && !error.empty(),
          "Offscreen viewport accepted swapchain settings");
#if defined(_WIN32)
    const std::unique_ptr<HWND__, decltype(&DestroyWindow)> window(
        CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,L"STATIC",L"Viewport presentation check",
            WS_POPUP|WS_VISIBLE,-10000,-10000,64,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr),
        DestroyWindow);
    Check(window!=nullptr,"Cannot create native presentation window");
    NativeWindow native{NativeWindowSystem::Win32,reinterpret_cast<std::uintptr_t>(window.get())};
    std::unique_ptr<IRuntimeViewport> viewport(runtime.CreateViewport(native,&provider,error));
    Check(viewport!=nullptr,error);
    auto* control=dynamic_cast<IPresentationControl*>(viewport.get());
    Check(control && control->GetPresentationMode()==PresentationMode::VSync &&
          control->SupportsPresentationMode(PresentationMode::VSync),"Missing default presentation mode");
    RenderView view;
    view.DrawScene=false;
    view.WaitForSurface=true;
    for(auto mode:{PresentationMode::Mailbox,PresentationMode::Immediate,PresentationMode(42),PresentationMode::VSync}) {
        const auto before=control->GetPresentationMode();
        if(!control->SupportsPresentationMode(mode)) {
            Check(!control->SetPresentationMode(mode,error) && !error.empty() &&
                  control->GetPresentationMode()==before,"Unsupported presentation mode accepted");
            continue;
        }
        Check(mode!=PresentationMode(42) && control->SetPresentationMode(mode,error) && error.empty() &&
              control->GetPresentationMode()==mode,"Cannot apply supported presentation mode");
        Check(viewport->Render(view) && viewport->GetStatistics().Width!=0,"No frame after presentation switch");
    }
#endif
}

int main(int argc,char** argv) {
    GRuntime::IGRuntime* runtime=nullptr;
    GRuntime::IRuntimeViewport* renderer=nullptr;
    std::string error;
    Provider provider;
    try {
        Check(argc==2,"Pass the SDK binary directory");
        runtime=Export(argv[1]);Check(runtime,"Cannot load real Runtime SDK");
        renderer=runtime->CreateOffscreenRenderer(128,128,&provider,error);
        if(!renderer){delete runtime;std::cout<<"SKIP Runtime GPU unavailable: "<<error<<'\n';return 77;}
        const auto checkUnreadable=[&]{
            std::vector<std::uint8_t> stale{255};
            Check(!renderer->ReadPixels(stale,error)&&stale.empty()&&!error.empty(),
                  "Unsubmitted viewport exposed stale RGBA8 pixels");
        };
        checkUnreadable();
        CheckPresentation(*runtime,provider,*renderer);
        Check(!runtime->CreateOffscreenRenderer(128,128,nullptr,error),"Invalid viewport dependencies accepted");
        Check(!runtime->CreateViewport({},&provider,error),"Invalid native window accepted");
        auto* second=runtime->CreateOffscreenRenderer(16,16,&provider,error);Check(second,error);delete second;
        GRuntime::RenderView startupClear;startupClear.DrawScene=false;startupClear.ClearColor={1,0,0,1};
        Check(renderer->Render(startupClear),renderer->GetLastError());
        const auto startupPixel=Center(*renderer);
        Check(startupPixel[0]==255&&startupPixel[1]==0&&startupPixel[2]==0&&provider.MeshLoads==0,
            "An empty startup view required a scene or loaded draw resources");
        auto invalid=startupClear;invalid.DrawScene=true;invalid.Scene=nullptr;
        Check(!renderer->Render(invalid),"Accepted a missing scene");
        checkUnreadable();
        auto* scene=runtime->CreateScene("Offscreen scene");auto* object=scene->CreateGameObject("Real triangle");
        auto* mesh=object->AddComponent<GRuntime::IMeshComponent>();
        auto* meshRenderer=object->AddComponent<GRuntime::IMeshRendererComponent>();
        mesh->SetMesh({"0123456789abcdef0123456789abcdef",1});
        Check(meshRenderer->SetMaterials({{"0123456789abcdef0123456789abcdef",2}}),"Material fixture failed");
        GRuntime::RenderView view;view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};view.Camera.Position={0,0,3};
        Check(GRuntime::TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Cannot create explicit camera");
        runtime->Update(0);Probe probe;Check(runtime->RegisterListener(&probe),"Cannot observe derived bounds changes");
        Check(renderer->Render(view),renderer->GetLastError());
        auto pixel=Center(*renderer);
        Check(pixel[1]>120 && pixel[0]<5 && pixel[2]<5,"Actual HLSL matrix/texture pixel is not lit green");
        Check(renderer->GetStatistics().VisibleObjects==1 && renderer->GetStatistics().Triangles==1 && mesh->GetLocalBounds().Extents.X==1,
              "Renderer mesh/statistics/loaded bounds mismatch");
        Check(object->SetLayer(31),"Cannot set high-bit render layer");
        view.Camera.Projection.CullingMask=1u<<31;
        Check(renderer->Render(view),renderer->GetLastError());pixel=Center(*renderer);
        Check(pixel[1]>120 && renderer->GetStatistics().VisibleObjects==1,"Layer31 object was rejected by matching camera mask");
        view.Camera.Projection.CullingMask=1u;
        Check(renderer->Render(view),renderer->GetLastError());pixel=Center(*renderer);
        Check(pixel[0]<5&&pixel[1]<5&&pixel[2]<5&&renderer->GetStatistics().VisibleObjects==0,
              "Camera mask ignored the object's authored Layer");
        Check(object->SetLayer(0),"Cannot restore render fixture layer");
        view.Camera.Projection.CullingMask=GRuntime::AllLayers;
        Check(renderer->Render(view),renderer->GetLastError());
        runtime->Update(0);probe.Calls=0;
        runtime->Update(0);Check(probe.Calls==0 && scene->GetChildCount()==1 && !scene->GetMainCamera(),"Render changed scene/main camera or emitted derived-cache changes");
        GRuntime::RenderedCamera rendered;
        Check(renderer->GetRenderedCamera(rendered)&&rendered.SceneID==scene->GetInstanceID(),"Scene frame has no camera snapshot");
        auto clear=view;clear.DrawScene=false;clear.Scene=nullptr;clear.DrawGrid=true;clear.ClearColor={.25f,.5f,.75f,1};
        clear.Camera.View.Data[0]=std::numeric_limits<float>::quiet_NaN();
        GRuntime::DebugDrawList ignoredDebug;
        ignoredDebug.Lines.push_back({{std::numeric_limits<float>::quiet_NaN(),0,0},{}, {}});clear.DebugDraw=&ignoredDebug;
        Check(renderer->Render(clear),renderer->GetLastError());pixel=Center(*renderer);
        Check(std::abs(pixel[0]-64)<=1&&std::abs(pixel[1]-128)<=1&&std::abs(pixel[2]-191)<=1,"Clear-only view retained previous geometry or ignored clear color");
        Check(!renderer->GetRenderedCamera(rendered)&&rendered.SceneID==0&&rendered.Width==0&&
            renderer->GetStatistics().DrawCalls==0&&renderer->GetStatistics().Triangles==0,"Clear-only view retained a pick camera or submitted grid/debug/scene geometry");
        GRuntime::SceneRaycastHit clearHit;clearHit.ObjectID=123;
        Check(!renderer->Raycast(nullptr,{{0,0,3},{0,0,-1}},clearHit)&&clearHit.ObjectID==0,"A missing scene reused stale picking data");
        Check(renderer->Raycast(scene,{{0,0,3},{0,0,-1}},clearHit)&&clearHit.ObjectID==object->GetInstanceID(),"Explicit scene queries incorrectly depended on the previous view camera");
        Check(renderer->Render(view)&&renderer->GetRenderedCamera(rendered),"Scene rendering did not recover after clear-only frame");
        const int loads=provider.MeshLoads;
        Check(renderer->Render(view) && provider.MeshLoads==loads,"Unchanged prepared mesh was uploaded again");
        for(const auto flags:std::initializer_list<std::array<bool,2>>{{true,true},{false,true},{true,false},{false,false}}) {
            provider.UV=flags[0];provider.Color=flags[1];++provider.Revision;
            Check(renderer->Render(view),renderer->GetLastError());pixel=Center(*renderer);
            Check(flags[0]?(pixel[1]>120 && pixel[0]<5):(pixel[0]>120 && pixel[1]>120 && pixel[2]>120),
                  "Missing UV/color shader variant read wrong vertex fields");
        }
        provider.UV=true;provider.Color=true;provider.Green=128;provider.SRGB=true;++provider.Revision;
        Check(renderer->Render(view),renderer->GetLastError());const auto srgb=Center(*renderer);
        provider.SRGB=false;++provider.Revision;Check(renderer->Render(view),renderer->GetLastError());const auto linear=Center(*renderer);
        Check(srgb[1]>20 && linear[1]>srgb[1]+25,"sRGB source texture decoding was not applied");
        provider.Green=255;provider.SRGB=true;++provider.Revision;
        auto* front=scene->CreateGameObject("Near red triangle");front->GetTransform()->SetLocalPosition({0,0,0.5f});
        front->AddComponent<GRuntime::IMeshComponent>()->SetMesh(mesh->GetMesh());
        front->AddComponent<GRuntime::IMeshRendererComponent>()->SetMaterials({{"0123456789abcdef0123456789abcdef",4}});
        // Render near object first and far green object second: depth must keep the red foreground.
        auto* reorder=scene->CreateGameObject("Reorder helper");
        Check(reorder->AddChild(object,false) && scene->AddChild(object,false) && scene->DestroyGameObject(reorder),"Cannot reorder depth fixture");
        Check(renderer->Render(view),renderer->GetLastError());pixel=Center(*renderer);
        Check(pixel[0]>120 && pixel[1]<5,"Depth test allowed farther geometry to overwrite foreground");
        Check(scene->DestroyGameObject(front),"Cannot remove depth fixture");
        meshRenderer->SetMaterials({});provider.DiagonalNormal=true;++provider.Revision;
        object->GetTransform()->SetLocalScale({1,0.2f,1});
        Check(renderer->Render(view),renderer->GetLastError());pixel=Center(*renderer);
        Check(pixel[0]>190,"Nonuniform scale did not use inverse-transpose normals");
        object->GetTransform()->SetLocalScale({-1,1,1});
        Check(renderer->Render(view),renderer->GetLastError());pixel=Center(*renderer);
        Check(pixel[0]>20,"Negative scale winding was culled incorrectly");
        object->GetTransform()->SetLocalScale({0,1,1});Check(renderer->Render(view),renderer->GetLastError());
        Check(Center(*renderer)[0]==0 && renderer->GetStatistics().SkippedObjects==1,"Singular transform was not safely skipped");
        object->GetTransform()->SetLocalScale({1,1,1});object->SetActive(false);
        Check(renderer->Render(view) && Center(*renderer)[0]==0,"Inactive object was rendered");object->SetActive(true);
        meshRenderer->SetVisible(false);Check(renderer->Render(view) && Center(*renderer)[0]==0,"Hidden renderer was rendered");meshRenderer->SetVisible(true);
        Check(renderer->Render(view),renderer->GetLastError());
        CheckSceneTools(*runtime,*renderer,*scene,*object,provider,view);
        provider.BadIndex=true;++provider.Revision;Check(renderer->Render(view),renderer->GetLastError());
        Check(renderer->GetStatistics().DrawCalls==0 && !renderer->GetLastError().empty(),"Corrupt prepared indices were sent to GPU or had no diagnostic");
        provider.BadIndex=false;provider.Missing=true;++provider.Revision;Check(renderer->Render(view),renderer->GetLastError());
        Check(Center(*renderer)[0]==0 && renderer->GetStatistics().VisibleObjects==0 && !renderer->GetLastError().empty() &&
              mesh->GetLocalBounds().Extents.X==0,"Missing mesh was replaced with fake geometry or retained stale derived bounds");
        auto hiddenView=view;Check(renderer->Resize(0,0,error),error);
        Check(renderer->Render(hiddenView) && !renderer->GetStatistics().Width && !renderer->GetStatistics().Height,"Unavailable Surface was not a successful skip");
        GRuntime::RenderedCamera unavailableCamera;
        Check(!renderer->GetRenderedCamera(unavailableCamera) && !unavailableCamera.Width,"Unavailable view retained a stale pixel camera");
        Check(renderer->Resize(128,128,error),error);
        checkUnreadable();
        bool rejected=false;scene->ForeachChild([&](GRuntime::IGameObject*) {rejected=!renderer->Render(view);});
        Check(rejected,"Renderer ran from Runtime traversal callback");
        auto* empty=runtime->CreateScene("Grid only");view.Scene=empty;view.DrawGrid=true;view.Camera.Position={0,3,5};
        Check(GRuntime::TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Grid camera failed");
        Check(renderer->Render(view),renderer->GetLastError());
        std::vector<std::uint8_t> pixels;Check(renderer->ReadPixels(pixels,error),error);
        std::size_t colored=0;for(std::size_t i=0;i<pixels.size();i+=4) if(pixels[i]||pixels[i+1]||pixels[i+2])++colored;
        Check(colored>20 && renderer->GetStatistics().DrawCalls==1,"Empty scene reference grid missing");
        CheckWorldGrid(*renderer,view);
        Check(renderer->Resize(64,96,error),error);Check(renderer->Render(view) && renderer->GetStatistics().Width==64 && renderer->GetStatistics().Height==96,"Resized viewport did not rebuild depth/projection");
        Check(!renderer->Resize(0xffffffffu,0xffffffffu,error),"Oversized viewport accepted");
        Check(renderer->Render(view)&&renderer->GetStatistics().Width==64,"Failed viewport resize destroyed its previous target");
        Check(renderer->Resize(128,128,error),error);Check(renderer->Render(view),renderer->GetLastError());
        CheckUI(*runtime,*renderer);
        provider.Missing=false;++provider.Revision;
        CheckPhysicsPresentation(*runtime,*renderer);
        CheckTerrainMaterials(*runtime,*renderer,provider);
        runtime->UnregisterListener(&probe);
        delete renderer;renderer=nullptr;delete runtime;runtime=nullptr;
        std::cout<<"PASS actual GPU Runtime Renderer: mesh and depth, terrain material blends and previews, viewport, resource cache, screen UI blending, texture placement and font glyphs\n";
        return 0;
    } catch(const std::exception& exception) {
        delete renderer;delete runtime;
        std::cerr<<"FAIL "<<exception.what()<<'\n';return 1;
    }
}
