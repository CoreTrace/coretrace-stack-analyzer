// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace llvm
{
    class Function;
    class Instruction;
    class Module;
} // namespace llvm

namespace ctrace::stack::analysis
{
    struct PreparedUninitializedExternalSummariesOpaque;
    struct PreparedUninitializedModuleContextOpaque;

    struct PreparedUninitializedExternalSummaries
    {
        std::shared_ptr<const PreparedUninitializedExternalSummariesOpaque> opaque;
    };

    struct PreparedUninitializedModuleContext
    {
        std::shared_ptr<const PreparedUninitializedModuleContextOpaque> opaque;
    };

    struct UninitializedSummaryRange
    {
        std::uint64_t begin = 0;
        std::uint64_t end = 0; // [begin, end)
    };

    struct UninitializedSummaryPointerSlotWrite
    {
        std::uint64_t slotOffset = 0;
        std::uint64_t writeSizeBytes = 0; // 0 => unknown/full pointee write.
        std::uint64_t pointeeOffset = 0;  // Where the write starts in the pointee.
        // A va_start or va_copy, kept because it is made on every path to a return.
        bool vaList = false;
        std::uint8_t reservedPadding[7] = {};
    };

    // The pointer that the function leaves, on every path to a return, in the slot at slotOffset
    // of what the parameter points to: the value of its parameter valueArgNo.
    struct UninitializedSummaryPointerSlotStore
    {
        std::uint64_t slotOffset = 0;
        unsigned valueArgNo = 0;
        std::uint8_t reservedPadding[4] = {};
    };

    struct UninitializedSummaryParamEffect
    {
        std::vector<UninitializedSummaryRange> readBeforeWriteRanges;
        std::vector<UninitializedSummaryRange> writeRanges;
        // The bytes that a va_start or a va_copy writes on every path to a return. One that a
        // path skips is no write for the callers.
        std::vector<UninitializedSummaryRange> vaListWriteRanges;
        std::vector<UninitializedSummaryPointerSlotWrite> pointerSlotWrites;
        std::vector<UninitializedSummaryPointerSlotStore> pointerSlotStores;
        std::uint64_t hasUnknownReadBeforeWrite : 1 = false;
        std::uint64_t hasUnknownWrite : 1 = false;
        // A write whose size is the parameter writeSizeParam of the function: nothing is
        // written when that argument is zero. It counts when hasUnknownWrite is false.
        std::uint64_t hasWriteSizedByParam : 1 = false;
        std::uint64_t writeSizeParam : 16 = 0;
        std::uint64_t reservedFlags : 45 = 0;
    };

    struct UninitializedSummaryFunction
    {
        std::vector<UninitializedSummaryParamEffect> paramEffects;
        // False when the analysis that produced this summary stopped early, or used an
        // incomplete summary. A caller then takes it as absent for its effects, and becomes
        // incomplete in turn (#157).
        std::uint64_t complete : 1 = true;
        std::uint64_t reservedFlags : 63 = 0;
    };

    struct UninitializedSummaryIndex
    {
        std::unordered_map<std::string, UninitializedSummaryFunction> functions;
    };

    enum class UninitializedLocalIssueKind : std::uint64_t
    {
        ReadBeforeDefiniteInit,
        ReadBeforeDefiniteInitViaCall,
        ExposedUninitializedBytesViaSink,
        NeverInitialized,
        // The dataflow hit its iteration budget before converging: the issues
        // reported for this function are valid, but some may be missing.
        AnalysisIncomplete
    };

    struct UninitializedLocalReadIssue
    {
        std::string funcName;
        std::string varName;
        const llvm::Instruction* inst = nullptr;
        unsigned line = 0;
        unsigned column = 0;
        std::string calleeName;
        UninitializedLocalIssueKind kind = UninitializedLocalIssueKind::ReadBeforeDefiniteInit;
    };

    // fixpointIterationLimit caps the per-function dataflow iterations; 0 picks
    // the automatic budget. A function that does not converge within it exports
    // no definite write claims (hasUnknownWrite) and, in issue mode, reports an
    // AnalysisIncomplete issue.
    UninitializedSummaryIndex
    buildUninitializedSummaryIndex(llvm::Module& mod,
                                   const std::function<bool(const llvm::Function&)>& shouldAnalyze,
                                   const UninitializedSummaryIndex* externalSummaries = nullptr,
                                   unsigned fixpointIterationLimit = 0);

    PreparedUninitializedExternalSummaries
    prepareUninitializedExternalSummaries(const UninitializedSummaryIndex* externalSummaries);

    PreparedUninitializedModuleContext prepareUninitializedModuleContext(
        llvm::Module& mod, const std::function<bool(const llvm::Function&)>& shouldAnalyze);

    UninitializedSummaryIndex
    buildUninitializedSummaryIndex(llvm::Module& mod,
                                   const std::function<bool(const llvm::Function&)>& shouldAnalyze,
                                   const PreparedUninitializedExternalSummaries* preparedExternal);

    UninitializedSummaryIndex
    buildUninitializedSummaryIndex(llvm::Module& mod,
                                   const PreparedUninitializedModuleContext* preparedModule,
                                   const PreparedUninitializedExternalSummaries* preparedExternal);

    bool mergeUninitializedSummaryIndex(UninitializedSummaryIndex& dst,
                                        const UninitializedSummaryIndex& src);

    bool uninitializedSummaryIndexEquals(const UninitializedSummaryIndex& lhs,
                                         const UninitializedSummaryIndex& rhs);

    std::unordered_set<std::string>
    computeChangedUninitializedFunctionNames(const UninitializedSummaryIndex& prev,
                                             const UninitializedSummaryIndex& next);

    std::unordered_set<std::string>
    getCalleeSymbolNames(const PreparedUninitializedModuleContext& prepared);

    std::vector<UninitializedLocalReadIssue>
    analyzeUninitializedLocalReads(llvm::Module& mod,
                                   const std::function<bool(const llvm::Function&)>& shouldAnalyze,
                                   const UninitializedSummaryIndex* externalSummaries = nullptr,
                                   unsigned fixpointIterationLimit = 0);
} // namespace ctrace::stack::analysis
