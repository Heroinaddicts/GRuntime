#ifndef __GRuntimeExport_h__
#define __GRuntimeExport_h__

#include "GRuntimeApi.h"
#include <filesystem>

#if defined(GRUNTIME_STATIC_LINK)
#define GRUNTIME_CALL
#define GRUNTIME_API
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// Keep the loader from introducing Win16 keywords into SDK consumers.
#pragma push_macro("near")
#pragma push_macro("far")
#include <Windows.h>
#pragma pop_macro("far")
#pragma pop_macro("near")
#define GRUNTIME_CALL __cdecl
#if defined(GRUNTIME_EXPORTS)
#define GRUNTIME_API __declspec(dllexport)
#else
#define GRUNTIME_API __declspec(dllimport)
#endif
#elif defined(__APPLE__) || defined(__linux__)
#include <dlfcn.h>
#define GRUNTIME_CALL
#define GRUNTIME_API __attribute__((visibility("default")))
#else
#error GRuntime dynamic loading does not support this platform.
#endif

#define CreateGRuntimeFunctionName "CreateGRuntime"

typedef GRuntime::IGRuntime*
    (GRUNTIME_CALL *fCreateGRuntime)() noexcept;

// 由动态库实现；使用独立宏，避免和 Foundation/GRHI 的 API、CALL 宏冲突。
// 工厂不得让异常跨过此入口；失败返回 nullptr。
extern "C" GRUNTIME_API GRuntime::IGRuntime*
    GRUNTIME_CALL CreateGRuntime() noexcept;

namespace GRuntime {
    // Bump when a public C++ layout or calling contract changes. Unversioned SDKs predate 1.
    inline constexpr unsigned RuntimeABIVersion = 10;
}

#if !defined(GRUNTIME_STATIC_LINK)
extern "C" GRUNTIME_API unsigned
    GRUNTIME_CALL GetGRuntimeAbiVersion() noexcept;
#endif

#if defined(_WIN32) && defined(_MSC_VER) && !defined(GRUNTIME_STATIC_LINK)
namespace GRuntime {
    // Older MSVC hosts only query this value. Preserve the STL/CRT bits and
    // include the SDK version so those hosts reject an incompatible DLL too.
    constexpr unsigned RuntimeMsvcAbi = (RuntimeABIVersion << 16) | _ITERATOR_DEBUG_LEVEL
#if defined(_DLL)
        | 0x100u
#endif
#if defined(_DEBUG)
        | 0x200u
#endif
        ;
}

extern "C" GRUNTIME_API unsigned
    GRUNTIME_CALL GetGRuntimeMsvcAbi() noexcept;
#endif

// dlPath 是动态库所在目录，不是文件名；允许 UTF-8、相对目录和末尾分隔符。
// 宿主线程调用。失败返回 nullptr，释放本次取得的库引用。
// 成功后库保持加载至进程退出，使对象的虚函数、析构和内部代码一直有效。
// 返回对象由调用方在停止使用其场景/对象/组件后 delete，不支持热卸载。
// 这里只加载并调用工厂，不擅自缓存 Runtime 实例。
#if !defined(GRUNTIME_STATIC_LINK)
namespace GRuntime {
    enum class RuntimeLoadError { Loaded, Unavailable, IncompatibleMsvcAbi, IncompatibleRuntimeAbi };
}

inline GRuntime::IGRuntime* Export(const std::string& dlPath,
    GRuntime::RuntimeLoadError* error = nullptr) noexcept {
    if (error) *error = GRuntime::RuntimeLoadError::Unavailable;
    if (dlPath.empty() || dlPath.find('\0') != std::string::npos) return nullptr;

    try {
#if defined(_WIN32)
        const char* const libraryName = "GRuntime.dll";
#elif defined(__APPLE__)
        const char* const libraryName = "libGRuntime.dylib";
#else
        const char* const libraryName = "libGRuntime.so";
#endif
        // 先转换为绝对路径。Windows 的依赖搜索选项要求 DLL 路径为绝对路径。
        const std::filesystem::path directory(std::u8string(
            reinterpret_cast<const char8_t*>(dlPath.data()), dlPath.size()));
        const std::filesystem::path libraryPath =
            std::filesystem::absolute(directory) / libraryName;

#if defined(_WIN32)
        HMODULE const library = ::LoadLibraryExW(libraryPath.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!library) return nullptr;
        const auto findSymbol = [library](const char* name) { return ::GetProcAddress(library, name); };
        const auto releaseLibrary = [library]() { ::FreeLibrary(library); };
#else
#if defined(__APPLE__)
        // The factory and ABI query must belong to this image, not a dependency.
        void* const library = ::dlopen(libraryPath.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
#else
        void* const library = ::dlopen(libraryPath.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
        if (!library) return nullptr;
        const auto findSymbol = [library](const char* name) { return ::dlsym(library, name); };
        const auto releaseLibrary = [library]() { ::dlclose(library); };
#endif
        const fCreateGRuntime create = reinterpret_cast<fCreateGRuntime>(
            findSymbol(CreateGRuntimeFunctionName));
        if (!create) {
            releaseLibrary();
            return nullptr;
        }
        const auto getVersion = reinterpret_cast<decltype(&GetGRuntimeAbiVersion)>(
            findSymbol("GetGRuntimeAbiVersion"));
        if (!getVersion || getVersion() != GRuntime::RuntimeABIVersion) {
            releaseLibrary();
            if (error) *error = GRuntime::RuntimeLoadError::IncompatibleRuntimeAbi;
            return nullptr;
        }
#if defined(_WIN32) && defined(_MSC_VER)
        const auto getAbi = reinterpret_cast<decltype(&GetGRuntimeMsvcAbi)>(
            findSymbol("GetGRuntimeMsvcAbi"));
        if (!getAbi || getAbi() != GRuntime::RuntimeMsvcAbi) {
            releaseLibrary();
            if (error) *error = GRuntime::RuntimeLoadError::IncompatibleMsvcAbi;
            return nullptr;
        }
#endif
        GRuntime::IGRuntime* const runtime = create();
        if (!runtime) {
            releaseLibrary();
        } else if (error) {
            *error = GRuntime::RuntimeLoadError::Loaded;
        }
        return runtime;
    } catch (...) {
        // 路径转换/内存分配在加载模块之前完成，异常时尚未取得库引用。
        return nullptr;
    }
}
#endif

#endif //__GRuntimeExport_h__
