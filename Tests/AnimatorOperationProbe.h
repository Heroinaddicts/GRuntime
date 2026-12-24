#pragma once
#include "GRuntimeApi.h"
#include <functional>
#include <vector>

namespace Test {
struct AnimatorOperationProbe final : GRuntime::IRuntimeAnimatorOperationObserver {
    std::vector<GRuntime::AnimatorOperation> Calls;
    std::function<void(const GRuntime::AnimatorOperation&)> Read;
    void OnAnimatorOperation(const GRuntime::AnimatorOperation& op) override {
        Calls.push_back(op);
        if(Read)Read(op);
    }
};
}
