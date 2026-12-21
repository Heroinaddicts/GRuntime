#pragma once
#include "GRuntimeApi.h"

class GRUNTIME_PUBLIC_TYPE IFixtureService : public GRuntime::IRuntimeService {
public:
    virtual void Observe(GRuntime::IGRuntime*,char phase) = 0;
};
