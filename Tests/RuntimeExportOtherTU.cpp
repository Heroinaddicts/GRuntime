#include "GRuntimeExport.h"

GRuntime::IGRuntime* LoadFromOtherTranslationUnit(const std::string& path) {
    return Export(path);
}
