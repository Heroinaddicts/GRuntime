#include <cstdlib>

#if defined(_WIN32)
#define FIXTURE_API __declspec(dllexport)
#define FIXTURE_CALL __cdecl
#else
#define FIXTURE_API __attribute__((visibility("default")))
#define FIXTURE_CALL
#endif

#if defined(GAMESPROUT_TEST_UNVERSIONED)
// Legacy libraries export a factory without the SDK version query.
namespace GRuntime { class IGRuntime; }
extern "C" FIXTURE_API GRuntime::IGRuntime* FIXTURE_CALL CreateGRuntime() noexcept {
    std::abort();
}
#elif defined(__APPLE__)
// Keep the dependency even when the linker strips unused dylibs.
extern "C" unsigned GetGRuntimeAbiVersion() noexcept;
extern "C" FIXTURE_API unsigned FixtureMarker() { return GetGRuntimeAbiVersion(); }
#else
extern "C" FIXTURE_API int FixtureMarker() { return 1; }
#endif
