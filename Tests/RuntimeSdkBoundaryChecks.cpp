#include "GRuntimeApi.h"
#include "RuntimeRenderApi.h"
#include "RuntimeResourceApi.h"
#include "GRuntimeExport.h"
#include <type_traits>

#if defined(__GRHIApi_h__)
#error The public Runtime SDK must not include GRHI headers.
#endif

// A Runtime-only consumer must neither inherit host declarations nor be
// given the host SDK's include directory by the Runtime CMake interface.
#if defined(GAMESPROUT_SERVER_HOST_EXPORT) || defined(GAMESPROUT_CLIENT_HOST_EXPORT) || \
    __has_include(<GameSproutHost/ServerHostApi.h>) || __has_include(<GameSproutHost/ClientHostApi.h>)
#error The public Runtime SDK must not expose the host SDK.
#endif

static_assert(std::is_same_v<decltype(GRuntime::NativeWindow::Handle),std::uintptr_t>);
static_assert(std::is_same_v<decltype(GRuntime::TextureRenderData::Sampler),GRuntime::SamplerSettings>);
static_assert(std::is_base_of_v<GRuntime::IRuntimeRenderer,GRuntime::IRuntimeViewport>);

int main() {
    GRuntime::NativeWindow window;
    GRuntime::RenderView view;
    GRuntime::SamplerSettings sampler;
    return window.Handle==0&&view.Scene==nullptr&&sampler.AddressU==GRuntime::TextureAddressMode::ClampToEdge?0:1;
}
