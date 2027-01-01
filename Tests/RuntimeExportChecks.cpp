#include "GRuntimeExport.h"
#include <iostream>
#include <stdexcept>
#include <type_traits>
#include <vector>

static_assert(GRuntime::RuntimeABIVersion >= 15 && GRuntime::ScriptModuleABIVersion >= 25,
    "Surface binding, morph evaluation modes and corrective drivers change public C++ layouts");
static_assert(GRuntime::RuntimeABIVersion >= 11, "Animator operation observation requires Runtime ABI 11");
static_assert(GRuntime::ScriptModuleABIVersion >= 21, "Animator state layout requires module ABI 21");
static_assert(GRuntime::RuntimeABIVersion >= 12 && GRuntime::ScriptModuleABIVersion >= 22,
    "RuntimeProjectSettings::SimulationHz must be initialized by both hosts and script modules");
static_assert(GRuntime::RuntimeABIVersion >= 13 && GRuntime::ScriptModuleABIVersion >= 23,
    "Hosts and script modules must agree on the ForwardPlus view, statistics and prepared Shader layouts");
static_assert(std::is_same_v<decltype(&GRuntime::IGRuntime::RegisterAnimatorOperationObserver),
    bool (GRuntime::IGRuntime::*)(GRuntime::IRuntimeAnimatorOperationObserver*)>);

GRuntime::IGRuntime* LoadFromOtherTranslationUnit(const std::string& path);

static void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

static int RunChecks(int argc, const std::string* argv) {
    GRuntime::IGRuntime* first = nullptr;
    GRuntime::IGRuntime* second = nullptr;
    try {
#if defined(_WIN32) && defined(_MSC_VER) && !defined(GRUNTIME_STATIC_LINK)
        Check(argc == 7, "Expected good/null/missing/unversioned/mismatched SDK/MSVC fixture directories");
        static_assert((GRuntime::RuntimeMsvcAbi >> 16) == GRuntime::RuntimeABIVersion);
#else
        Check(argc == 6, "Expected good/null/missing/unversioned/mismatched SDK fixture directories");
#endif
        using GRuntime::RuntimeLoadError;
        RuntimeLoadError loadError = RuntimeLoadError::Loaded;
        static_assert(std::is_same_v<decltype(&CreateGRuntime), fCreateGRuntime>);
        Check(!Export(""), "Empty path accepted");
        Check(!Export(std::string(argv[1]) + "/nonexistent"), "Missing library accepted");
        Check(!Export(std::string(argv[1]) + std::string("\0suffix", 7)), "Embedded NUL accepted");
        Check(!Export(argv[2], &loadError) && loadError == RuntimeLoadError::Unavailable,
            "Null factory was accepted or reported incorrectly");
        Check(!Export(argv[3], &loadError) && loadError == RuntimeLoadError::Unavailable,
            "Missing symbol was accepted or reported incorrectly");
        Check(!Export(argv[4], &loadError) && loadError == RuntimeLoadError::IncompatibleRuntimeAbi,
            "Unversioned Runtime was accepted or reported incorrectly");
        Check(!Export(argv[5], &loadError) && loadError == RuntimeLoadError::IncompatibleRuntimeAbi,
            "Incompatible Runtime SDK was accepted or reported incorrectly");
        // 重复失败后成功加载，检查失败路径没有破坏后续调用。
        Check(!Export(argv[2]) && !Export(argv[3]), "Repeated failure changed result");
#if defined(_WIN32) && defined(_MSC_VER) && !defined(GRUNTIME_STATIC_LINK)
        Check(!Export(argv[6], &loadError) && loadError == RuntimeLoadError::IncompatibleMsvcAbi,
            "Incompatible Runtime ABI was accepted or reported incorrectly");
#endif
        first = Export(argv[1], &loadError);
        Check(loadError == RuntimeLoadError::Loaded, "Successful load did not clear the previous failure");
        Check(first != nullptr && first->GetSceneCount() == 0, "Cannot load/call Runtime interface");
        auto settings=first->GetProjectSettings();
        Check(settings.SimulationHz==60,"Runtime library did not initialize SimulationHz");
        std::string settingsError;
        settings.SimulationHz=30;
        Check(first->SetProjectSettings(settings,settingsError)&&first->GetProjectSettings()==settings,
              "SimulationHz did not cross the Runtime library boundary");
        settings.SimulationHz=0;
        Check(!first->SetProjectSettings(settings,settingsError)&&!settingsError.empty()&&
              first->GetProjectSettings().SimulationHz==30,"Invalid SimulationHz replaced the published settings");
        first->Update(0.016f);
        const std::filesystem::path relative = std::filesystem::relative(std::filesystem::path(std::u8string(
            reinterpret_cast<const char8_t*>(argv[1].data()), argv[1].size())));
        const std::u8string utf8 = relative.u8string();
        const std::string relativePath(reinterpret_cast<const char*>(utf8.data()), utf8.size());
        second = LoadFromOtherTranslationUnit(relativePath + "/");
        Check(second && second != first, "Loader cached instance or failed in other translation unit");
        Check(second->GetProjectSettings().SimulationHz==60,"Separate Runtime instances shared SimulationHz");
        // 退出加载函数后仍可调用虚函数、delete，证明代码没有提前卸载。
        delete first; first = nullptr;
        Check(second->GetSceneCount() == 0 && !second->GetScene(0), "Other Runtime invalidated");
        delete second; second = nullptr;
        std::cout << "PASS dynamic loading, SDK ABI, UTF-8/relative/trailing paths, missing library/symbol, null factory, multiple instances/TUs and destruction\n";
        return 0;
    } catch (const std::exception& error) {
        delete first;
        delete second;
        std::cerr << error.what() << '\n';
        return 1;
    }
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
    // Windows 的普通 main(argv) 可能使用本地代码页；测试必须明确传递 UTF-8。
    std::vector<std::string> arguments;
    for (int i = 0; i < argc; ++i) {
        const int length = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, nullptr, 0, nullptr, nullptr);
        if (length <= 0) return 1;
        std::string utf8(static_cast<std::size_t>(length), '\0');
        if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, utf8.data(), length, nullptr, nullptr) != length) return 1;
        utf8.pop_back();
        arguments.push_back(std::move(utf8));
    }
    return RunChecks(argc, arguments.data());
}
#else
int main(int argc, char** argv) {
    const std::vector<std::string> arguments(argv, argv + argc);
    return RunChecks(argc, arguments.data());
}
#endif
