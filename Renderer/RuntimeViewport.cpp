#include "RuntimeRenderer.h"
#include "GRuntime.h"
#if !defined(GAMESPROUT_SERVER_ONLY)
#include "Api/GRuntimeExport.h"
#include "GRHIExport.h"
#include <filesystem>
#endif
#include <limits>

namespace GRuntime {
namespace {
GRHI::PresentationMode SurfaceMode(PresentationMode mode) {
    switch(mode) {
    case PresentationMode::VSync:return GRHI::PresentationMode::VSync;
    case PresentationMode::Mailbox:return GRHI::PresentationMode::Mailbox;
    case PresentationMode::Immediate:return GRHI::PresentationMode::Immediate;
    default:return GRHI::PresentationMode::Unavailable;
    }
}
}

GRHI::IPresentationControl* Renderer::PresentationControl() const {
    if(_Rendering||_Runtime.IsExecuting()||_Runtime.IsShuttingDown()||_Runtime.IsConstructing())return nullptr;
    return dynamic_cast<GRHI::IPresentationControl*>(_Surface);
}
bool Renderer::SupportsPresentationMode(PresentationMode mode) const {
    const auto* control=PresentationControl();
    return control&&control->SupportsPresentationMode(SurfaceMode(mode));
}
PresentationMode Renderer::GetPresentationMode() const {
    const auto* control=PresentationControl();
    if(!control)return PresentationMode::Unavailable;
    switch(control->GetPresentationMode()) {
    case GRHI::PresentationMode::VSync:return PresentationMode::VSync;
    case GRHI::PresentationMode::Mailbox:return PresentationMode::Mailbox;
    case GRHI::PresentationMode::Immediate:return PresentationMode::Immediate;
    default:return PresentationMode::Unavailable;
    }
}
bool Renderer::SetPresentationMode(PresentationMode mode,std::string& error) {
    error.clear();
    auto* control=PresentationControl();
    if(!control){error="Presentation control requires an idle window viewport and backend support";return false;}
    if(control->SetPresentationMode(SurfaceMode(mode)))return true;
    error=DeviceError("Set viewport presentation mode");
    return false;
}

#if defined(GAMESPROUT_SERVER_ONLY)
GRHI::IDevice* Runtime::RenderDevice(std::string& error) {
    error="Graphics are unavailable in a server-only Runtime";
    return nullptr;
}
void Runtime::ReleaseGraphics() {}
#else
namespace {
struct GraphicsApiUsers {
    GRHI::GRHIApi* Api=nullptr;
    std::size_t Count=0;
};
// Runtime and GRHI are confined to the host thread. The last live user tears
// down SDL video before returning to the host, while graphics DLLs are active.
GraphicsApiUsers graphics;
#if !defined(GAMESPROUT_GRHI_STATIC_LINK)
std::string LibraryDirectory() {
#if defined(_WIN32)
    HMODULE module=nullptr;
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&CreateGRuntime),&module))return {};
    std::wstring path(32768,L'\0');
    const DWORD length=GetModuleFileNameW(module,path.data(),DWORD(path.size()));
    if(!length||length==path.size())return {};
    path.resize(length);const auto utf8=std::filesystem::path(path).parent_path().u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()),utf8.size());
#else
    Dl_info image{};
    if(!dladdr(reinterpret_cast<void*>(&CreateGRuntime),&image)||!image.dli_fname)return {};
    return std::filesystem::absolute(image.dli_fname).parent_path().string();
#endif
}
#endif
}
GRHI::IDevice* Runtime::RenderDevice(std::string& error) {
    error.clear();
    if(IsExecuting()||IsShuttingDown()){error="Cannot create a viewport while Runtime is executing";return nullptr;}
    if(_RenderDevice)return _RenderDevice;
    if(!_RenderApi) {
        if(!graphics.Api) {
#if defined(GAMESPROUT_GRHI_STATIC_LINK)
            graphics.Api=GRHI::CreateGRHI();
#else
            graphics.Api=ExportGRHIApi(LibraryDirectory());
#endif
        }
        if(!graphics.Api){error="Cannot load the Runtime graphics backend beside the Runtime library";return nullptr;}
        _RenderApi=graphics.Api;
        ++graphics.Count;
    }
    _RenderDevice=_RenderApi->CreateDevice();
    if(!_RenderDevice)error=_RenderApi->GetLastError();
    return _RenderDevice;
}
void Runtime::ReleaseGraphics() {
    if(_RenderDevice){_RenderDevice->Release();delete _RenderDevice;_RenderDevice=nullptr;}
    if(_RenderApi) {
        _RenderApi=nullptr;
        if(--graphics.Count==0) {
            delete graphics.Api;
            graphics.Api=nullptr;
        }
    }
}
#endif
IRuntimeViewport* Runtime::CreateViewport(const NativeWindow& window,IRuntimeResourceProvider* resources,std::string& error) {
    error.clear();
    if(!resources||!window.Handle){error="A viewport requires a resource provider and a native window";return nullptr;}
    const bool sdlWindow=window.System==NativeWindowSystem::SDL;
#if defined(__APPLE__) && TARGET_OS_OSX
    const bool supported=window.System==NativeWindowSystem::Cocoa;
#elif defined(_WIN32)
    const bool supported=window.System==NativeWindowSystem::Win32;
#elif defined(__linux__) && !defined(__ANDROID__) && !defined(__OHOS__)
    const bool supported=window.System==NativeWindowSystem::X11;
#else
    const bool supported=false;
#endif
    if(!supported&&!sdlWindow){error="The native window system is unsupported by the current Runtime backend";return nullptr;}
    auto* device=RenderDevice(error);if(!device)return nullptr;
#if defined(__APPLE__)||defined(_WIN32)
    const auto handle=reinterpret_cast<GRHI::GRHIWindowHandle>(window.Handle);
#else
    const auto handle=static_cast<GRHI::GRHIWindowHandle>(window.Handle);
#endif
    auto* surface=sdlWindow?device->CreateSDLSurface(reinterpret_cast<void*>(window.Handle)):device->CreateSurface(handle);
    if(!surface){error=device->GetLastError();return nullptr;}
    try {
        return Renderer::CreateWindowRenderer(*this,*device,*resources,surface);
    }catch(...){surface->Release();delete surface;error="Cannot allocate the Runtime viewport";return nullptr;}
}
IRuntimeViewport* Runtime::CreateOffscreenRenderer(std::uint32_t width,std::uint32_t height,IRuntimeResourceProvider* resources,std::string& error) {
    error.clear();
    if(!resources){error="An offscreen viewport requires a resource provider";return nullptr;}
    auto* device=RenderDevice(error);if(!device)return nullptr;
    Renderer* renderer=nullptr;
    try {
        renderer=new Renderer(*this,*device,*resources);
        if(!renderer->Resize(width,height,error)){delete renderer;return nullptr;}
        return renderer;
    }catch(...){delete renderer;error="Cannot allocate the Runtime offscreen viewport";return nullptr;}
}
bool Renderer::Resize(std::uint32_t width,std::uint32_t height,std::string& error) {
    error.clear();
    if(_Rendering||_Runtime.IsExecuting()||_Runtime.IsShuttingDown()||_Surface){error="Only an idle offscreen viewport can be resized";return false;}
    if(std::uint64_t(width)*height>128u*1024u*1024u){error="Offscreen pixel extent exceeds the Runtime limit";return false;}
    GRHI::ITexture* next=nullptr;
    if(width&&height){
        GRHI::TextureDesc description;description.Width=width;description.Height=height;description.Usage=GRHI::TextureUsage::ColorTarget;
        next=_Device.CreateTexture(description);
        if(!next){error=_Device.GetLastError();return false;}
    }
    if(_GpuTiming)_GpuTiming->Reset();
    delete _ColorTarget;_ColorTarget=next;_Statistics={};_RenderedCamera={};
    _HasRenderedCamera=false;_PixelsReady=false;_LinearCaptureReady=false;return true;
}
bool Renderer::ReadPixels(std::vector<std::uint8_t>& pixels,std::string& error) {
    pixels.clear();error.clear();
    if(_Rendering||_Runtime.IsExecuting()||_Runtime.IsShuttingDown()||_Surface||!_ColorTarget){error="Readback requires an idle offscreen viewport with a nonzero extent";return false;}
    if(!_PixelsReady){error="Readback requires a successfully submitted offscreen frame";return false;}
    if(!_Device.ReadTexture(_ColorTarget,pixels)){pixels.clear();error=_Device.GetLastError();return false;}
    return true;
}
bool Renderer::ReadLinearColorHalf(std::vector<std::uint8_t>& pixels,std::string& error) {
    pixels.clear();error.clear();
    if(_Rendering||_Runtime.IsExecuting()||_Runtime.IsShuttingDown()||_Surface||!_LinearCaptureReady||!_HDRTarget) {
        error="Readback requires a successfully submitted offscreen linear capture frame";
        return false;
    }
    if(!_Device.ReadTextureRGBA16F(_HDRTarget.get(),pixels)) {
        pixels.clear();error=DeviceError("Read linear scene color");return false;
    }
    return true;
}

}
