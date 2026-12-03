// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "analysis/ParameterDebugBinding.hpp"

namespace llvm
{
    class Function;
    class Module;
} // namespace llvm

namespace ctrace::stack::analysis
{
    struct ConstParamIssue
    {
        std::string funcName;
        ParameterDebugBinding binding;
        std::string currentType;
        std::string suggestedType;
        std::string suggestedTypeAlt;
        double confidence = -1.0;
        std::uint64_t pointerConstOnly : 1 = false; // ex: T * const param
        std::uint64_t isReference : 1 = false;
        std::uint64_t isRvalueRef : 1 = false;
        // The parameter is only passed to callees whose parameter is declared to point to const:
        // their bodies are not read, so the object is not known to be unmodified (#167).
        std::uint64_t reliesOnCalleeConst : 1 = false;
        std::uint64_t reservedFlags : 60 = 0;
    };

    // For the functions of the modules analyzed together, keyed by linker symbol.
    struct ConstPointeeParamIndex
    {
        // Defined in one of them: whether each parameter is declared to point to const (#157).
        std::unordered_map<std::string, std::vector<bool>> functions;
        // Used as a callback in one of them: the pointer to function that receives the address
        // sets the types of the parameters (#217).
        std::unordered_set<std::string> callbacks;
    };

    // The external definitions of mod. One that is not exact, which the linker may replace, or
    // that is variadic, declares no parameter const. And the external functions whose address
    // mod gives away, defined in mod or not.
    ConstPointeeParamIndex collectConstPointeeParams(const llvm::Module& mod);

    // otherModules gives the parameters of the functions that mod only declares, or is null.
    std::vector<ConstParamIssue>
    analyzeConstParams(llvm::Module& mod,
                       const std::function<bool(const llvm::Function&)>& shouldAnalyze,
                       const ConstPointeeParamIndex* otherModules);
} // namespace ctrace::stack::analysis
