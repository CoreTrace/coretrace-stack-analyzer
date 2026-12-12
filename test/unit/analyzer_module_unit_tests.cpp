// SPDX-License-Identifier: Apache-2.0
#include "StackUsageAnalyzer.hpp"
#include "analysis/AnalyzerUtils.hpp"
#include "analysis/CompileCommands.hpp"
#include "app/CrossTUSummaryDriver.hpp"
#include "app/AnalyzerApp.hpp"
#include "cli/ArgParser.hpp"
#include "analysis/DuplicateIfCondition.hpp"
#include "analysis/FunctionFacts.hpp"
#include "analysis/InputPipeline.hpp"
#include "analysis/InputPipelineRevision.hpp"
#include "analysis/IntRanges.hpp"
#include "analysis/IRValueUtils.hpp"
#include "analysis/ParamAccessSummary.hpp"
#include "analysis/PromotedValues.hpp"
#include "analysis/ParameterDebugBinding.hpp"
#include "analysis/Reachability.hpp"
#include "analysis/ResourceLifetimeAnalysis.hpp"
#include "analysis/ResourceModel.hpp"
#include "analysis/ownership/OwnershipEngine.hpp"
#include "analysis/ownership/ResourceFactCollector.hpp"
#include "analysis/StackBufferAnalysis.hpp"
#include "analysis/UninitializedVarAnalysis.hpp"
#include "analysis/smt/SmtEncoding.hpp"
#include "analysis/smt/SmtRefinement.hpp"
#include "analyzer/DiagnosticEmitter.hpp"
#include "analyzer/LocationResolver.hpp"
#include "analyzer/ModulePreparationService.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <llvm/Analysis/MemorySSA.h>
#include <llvm/AsmParser/Parser.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instruction.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Operator.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>

#include <fcntl.h>
#include <unistd.h>

namespace
{
    struct LoadedModule
    {
        llvm::LLVMContext context;
        std::unique_ptr<llvm::Module> module;
    };

    struct TestReport
    {
        int failures = 0;

        void expect(bool condition, const std::string& message)
        {
            if (!condition)
            {
                ++failures;
                std::cerr << "[FAIL] " << message << "\n";
            }
            else
            {
                std::cout << "[PASS] " << message << "\n";
            }
        }
    };

    bool loadModuleFromSource(const std::filesystem::path& sourceFile,
                              const ctrace::stack::AnalysisConfig& config, LoadedModule& out,
                              std::string& errorOut)
    {
        llvm::SMDiagnostic err;
        ctrace::stack::analysis::ModuleLoadResult load =
            ctrace::stack::analysis::loadModuleForAnalysis(sourceFile.string(), config, out.context,
                                                           err);
        if (!load.module)
        {
            errorOut = load.error;
            if (err.getLineNo() != 0 || !err.getFilename().empty())
            {
                std::string diagText;
                llvm::raw_string_ostream os(diagText);
                err.print("stack_usage_analyzer_unit_tests", os);
                os.flush();
                errorOut += diagText;
            }
            return false;
        }

        out.module = std::move(load.module);
        return true;
    }

    bool testLocationResolver(const std::filesystem::path& repoRoot, TestReport& report)
    {
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        const std::filesystem::path source = repoRoot / "test/alloca/oversized-constant.c";
        if (!loadModuleFromSource(source, config, loaded, loadError))
        {
            report.expect(false, "LocationResolver setup: failed to load module: " + loadError);
            return false;
        }

        const llvm::Instruction* instructionWithDebug = nullptr;
        const llvm::AllocaInst* firstAlloca = nullptr;

        for (llvm::Function& F : *loaded.module)
        {
            for (llvm::BasicBlock& BB : F)
            {
                for (llvm::Instruction& I : BB)
                {
                    if (instructionWithDebug == nullptr && I.getDebugLoc())
                        instructionWithDebug = &I;
                    if (firstAlloca == nullptr)
                        firstAlloca = llvm::dyn_cast<llvm::AllocaInst>(&I);
                }
            }
        }

        const ctrace::stack::analyzer::ResolvedLocation nullLoc =
            ctrace::stack::analyzer::resolveFromInstruction(nullptr, true);
        report.expect(!nullLoc.hasLocation,
                      "LocationResolver: null instruction returns no location");

        report.expect(instructionWithDebug != nullptr,
                      "LocationResolver: found an instruction with debug info");
        if (instructionWithDebug != nullptr)
        {
            const ctrace::stack::analyzer::ResolvedLocation loc =
                ctrace::stack::analyzer::resolveFromInstruction(instructionWithDebug, true);
            report.expect(loc.hasLocation, "LocationResolver: resolveFromInstruction has location");
            report.expect(loc.line > 0, "LocationResolver: resolved line > 0");
            report.expect(loc.column > 0, "LocationResolver: resolved column > 0");
            report.expect(loc.startLine == loc.line,
                          "LocationResolver: startLine matches line for single instruction");
            report.expect(loc.endLine == loc.line,
                          "LocationResolver: endLine matches line for single instruction");
        }

        report.expect(firstAlloca != nullptr, "LocationResolver: found alloca instruction");
        if (firstAlloca != nullptr)
        {
            unsigned line = 0;
            unsigned column = 0;
            const bool ok =
                ctrace::stack::analyzer::resolveAllocaSourceLocation(firstAlloca, line, column);
            report.expect(ok, "LocationResolver: resolveAllocaSourceLocation succeeded");
            report.expect(line > 0, "LocationResolver: alloca source line > 0");
            report.expect(column > 0, "LocationResolver: alloca source column > 0");
        }

        return true;
    }

    /// The IntRange map published by computeIntRanges() is consumed by five analyses but is
    /// itself invisible from any diagnostic, so its invariants are pinned here rather than
    /// through a fixture. Notably the multiply-assigned-slot case below cannot be reached by
    /// any detector: they all give up on a rewritten slot before consulting the map, so an
    /// unsound bridge would produce no observable failure end to end.
    bool testIntRangeFacts(const std::filesystem::path& repoRoot, TestReport& report)
    {
        using namespace ctrace::stack::analysis;

        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        const std::filesystem::path source = repoRoot / "test/unit/int_range_facts_input.c";
        if (!loadModuleFromSource(source, config, loaded, loadError))
        {
            report.expect(false, "IntRangeFacts setup: failed to load module: " + loadError);
            return false;
        }

        llvm::Function* function = loaded.module->getFunction("int_range_facts_input");
        report.expect(function != nullptr, "IntRangeFacts: found int_range_facts_input");
        if (function == nullptr)
            return false;

        const FunctionFacts facts(*function);
        const std::map<const llvm::Value*, IntRange> ranges = computeIntRanges(*function, facts);

        const auto rangeOf = [&ranges](const llvm::Value* value) -> const IntRange*
        {
            const auto it = ranges.find(value);
            return it == ranges.end() ? nullptr : &it->second;
        };

        // Locate the two masking operations by their constant, then the slot each is stored
        // into. `and 255` feeds the single-assignment slot, `and 15` the rewritten one.
        const llvm::Value* maskedSlot = nullptr;
        const llvm::Value* rewrittenSlot = nullptr;
        std::vector<const llvm::Instruction*> nswArithmetic;
        std::vector<const llvm::ZExtInst*> widenings;

        for (llvm::BasicBlock& block : *function)
        {
            for (llvm::Instruction& instruction : block)
            {
                if (const auto* zext = llvm::dyn_cast<llvm::ZExtInst>(&instruction))
                {
                    if (zext->getSrcTy()->isIntegerTy(32) && zext->getDestTy()->isIntegerTy(64))
                        widenings.push_back(zext);
                }

                if (const auto* wrapping =
                        llvm::dyn_cast<llvm::OverflowingBinaryOperator>(&instruction))
                {
                    if (wrapping->hasNoSignedWrap() || wrapping->hasNoUnsignedWrap())
                        nswArithmetic.push_back(&instruction);
                }

                const auto* store = llvm::dyn_cast<llvm::StoreInst>(&instruction);
                if (store == nullptr)
                    continue;
                const auto* mask = llvm::dyn_cast<llvm::BinaryOperator>(store->getValueOperand());
                if (mask == nullptr || mask->getOpcode() != llvm::Instruction::And)
                    continue;
                const auto* constant = llvm::dyn_cast<llvm::ConstantInt>(mask->getOperand(1));
                if (constant == nullptr)
                    continue;
                if (constant->getZExtValue() == 255)
                    maskedSlot = store->getPointerOperand();
                else if (constant->getZExtValue() == 15)
                    rewrittenSlot = store->getPointerOperand();
            }
        }

        report.expect(maskedSlot != nullptr, "IntRangeFacts: found the single-assignment slot");
        report.expect(rewrittenSlot != nullptr, "IntRangeFacts: found the rewritten slot");
        report.expect(!nswArithmetic.empty(), "IntRangeFacts: found wrap-flagged arithmetic");
        report.expect(!widenings.empty(), "IntRangeFacts: found an i32 to i64 widening");

        // publishSingleStoreSlots: the mask's bound must reach the slot and its loads.
        if (maskedSlot != nullptr)
        {
            const IntRange* slotRange = rangeOf(maskedSlot);
            report.expect(slotRange != nullptr,
                          "IntRangeFacts: single-assignment slot carries a range");
            if (slotRange != nullptr)
            {
                report.expect(slotRange->hasUpper && slotRange->upper == 255,
                              "IntRangeFacts: single-assignment slot is bounded above by 255");
                report.expect(slotRange->hasLower && slotRange->lower >= 0,
                              "IntRangeFacts: single-assignment slot is bounded below by 0");
            }

            unsigned boundedLoads = 0;
            for (const llvm::User* user : maskedSlot->users())
            {
                const auto* load = llvm::dyn_cast<llvm::LoadInst>(user);
                if (load == nullptr)
                    continue;
                const IntRange* loadRange = rangeOf(load);
                if (loadRange != nullptr && loadRange->hasUpper && loadRange->upper == 255)
                    ++boundedLoads;
            }
            report.expect(boundedLoads > 0,
                          "IntRangeFacts: loads of the single-assignment slot inherit the bound");
        }

        // The soundness guard: a slot written twice holds different values on different paths,
        // so neither it nor its loads may carry a range.
        if (rewrittenSlot != nullptr)
        {
            report.expect(rangeOf(rewrittenSlot) == nullptr,
                          "IntRangeFacts: rewritten slot carries no range");
            bool anyLoadBounded = false;
            for (const llvm::User* user : rewrittenSlot->users())
            {
                const auto* load = llvm::dyn_cast<llvm::LoadInst>(user);
                if (load != nullptr && rangeOf(load) != nullptr)
                    anyLoadBounded = true;
            }
            report.expect(!anyLoadBounded,
                          "IntRangeFacts: loads of the rewritten slot carry no range");
        }

        // restsOnWrapAssumption: no link of a wrap-flagged chain may be published, otherwise
        // the overflow check receives the assumption it exists to verify.
        bool anyWrapFlaggedBounded = false;
        for (const llvm::Instruction* instruction : nswArithmetic)
        {
            if (rangeOf(instruction) != nullptr)
                anyWrapFlaggedBounded = true;
        }
        report.expect(!anyWrapFlaggedBounded,
                      "IntRangeFacts: wrap-flagged arithmetic carries no range");

        // trivialRange: a bound that restates the source width bounds nothing.
        bool anyWideningBounded = false;
        for (const llvm::ZExtInst* zext : widenings)
        {
            const IntRange* range = rangeOf(zext);
            if (range != nullptr && range->hasUpper)
                anyWideningBounded = true;
        }
        report.expect(!anyWideningBounded,
                      "IntRangeFacts: an i32 to i64 widening carries no upper bound");

        return true;
    }

    bool testReachabilityService(const std::filesystem::path& repoRoot, TestReport& report)
    {
        const ctrace::stack::AnalysisConfig config;

        auto verifyFixture = [&](const std::filesystem::path& sourcePath, bool expectUnreachable,
                                 const std::string& fixtureLabel)
        {
            LoadedModule loaded;
            std::string loadError;
            if (!loadModuleFromSource(sourcePath, config, loaded, loadError))
            {
                report.expect(false, "Reachability setup: failed to load module: " + loadError);
                return;
            }

            std::function<bool(const llvm::Function&)> shouldAnalyze = [](const llvm::Function&)
            { return true; };
            const auto issues = ctrace::stack::analysis::analyzeStackBufferOverflows(
                *loaded.module, shouldAnalyze, config);
            report.expect(!issues.empty(), fixtureLabel + " produced at least one buffer issue");

            bool foundExpectedClassification = false;
            for (const auto& issue : issues)
            {
                const bool isUnreachable =
                    ctrace::stack::analysis::isStaticallyUnreachableStackAccess(issue);
                if (isUnreachable == expectUnreachable)
                {
                    foundExpectedClassification = true;
                    break;
                }
            }

            if (expectUnreachable)
            {
                report.expect(foundExpectedClassification,
                              fixtureLabel +
                                  " detects statically unreachable stack access in fixture");
            }
            else
            {
                report.expect(foundExpectedClassification,
                              fixtureLabel + " keeps non-unreachable stack accesses as reachable");
            }
        };

        verifyFixture(repoRoot / "test/bound-storage/unreachable-validation.c", true,
                      "Reachability: unreachable fixture");
        verifyFixture(repoRoot / "test/bound-storage/bound-storage.c", false,
                      "Reachability: baseline fixture");

        return true;
    }

    bool testModulePreparationService(const std::filesystem::path& repoRoot, TestReport& report)
    {
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        const std::filesystem::path source = repoRoot / "test/no-error/basic-main.c";
        if (!loadModuleFromSource(source, config, loaded, loadError))
        {
            report.expect(false,
                          "ModulePreparationService setup: failed to load module: " + loadError);
            return false;
        }

        ctrace::stack::analyzer::ModulePreparationService service;
        ctrace::stack::analyzer::PreparedModule prepared = service.prepare(*loaded.module, config);

        report.expect(!prepared.ctx.allDefinedFunctions.empty(),
                      "ModulePreparationService: has defined functions");
        report.expect(!prepared.ctx.functions.empty(),
                      "ModulePreparationService: has analyzable functions");
        report.expect(prepared.localStack.size() == prepared.ctx.allDefinedFunctions.size(),
                      "ModulePreparationService: localStack covers all defined functions");

        bool graphCoversAll = true;
        for (llvm::Function* F : prepared.ctx.allDefinedFunctions)
        {
            if (prepared.callGraph.find(F) == prepared.callGraph.end())
            {
                graphCoversAll = false;
                break;
            }
        }
        report.expect(graphCoversAll, "ModulePreparationService: call graph covers all functions");

        const llvm::Function* mainFn = loaded.module->getFunction("main");
        report.expect(mainFn != nullptr, "ModulePreparationService: main function exists");
        if (mainFn != nullptr)
        {
            report.expect(prepared.ctx.isDefined(*mainFn),
                          "ModulePreparationService: main is in defined set");
            report.expect(prepared.ctx.shouldAnalyze(*mainFn),
                          "ModulePreparationService: main is analyzable");
        }

        report.expect(prepared.recursionState.InfiniteRecursionFuncs.empty(),
                      "ModulePreparationService: baseline fixture has no infinite recursion");

        return true;
    }
    /// Contract for library consumers (coretrace): the core returns a structured report and
    /// never writes it to stdout; rendering is a separate, pure step.
    bool testAnalysisReportContract(const std::filesystem::path& repoRoot, TestReport& report)
    {
        namespace app = ctrace::stack::app;
        namespace cli = ctrace::stack::cli;
        const std::filesystem::path source = repoRoot / "test/alloca/oversized-constant.c";

        cli::ParsedArguments args;
        args.inputFilenames = {source.string()};

        // Capture fd 1 around the run: any byte written there is a contract violation.
        std::fflush(stdout);
        llvm::outs().flush();
        char captureTemplate[] = "/tmp/ctrace-unit-stdout-XXXXXX";
        const int captureFd = mkstemp(captureTemplate);
        if (captureFd < 0)
        {
            report.expect(false, "AnalysisReport: unable to create stdout capture file");
            return false;
        }
        unlink(captureTemplate);
        const int savedStdout = dup(STDOUT_FILENO);
        dup2(captureFd, STDOUT_FILENO);

        app::ReportResult result = app::runAnalysis(std::move(args));

        std::fflush(stdout);
        llvm::outs().flush();
        dup2(savedStdout, STDOUT_FILENO);
        close(savedStdout);
        const off_t bytesOnStdout = lseek(captureFd, 0, SEEK_END);
        close(captureFd);

        report.expect(result.isOk(),
                      "AnalysisReport: runAnalysis succeeds on oversized-constant.c");
        report.expect(bytesOnStdout == 0, "AnalysisReport: runAnalysis writes nothing to stdout");
        if (!result.isOk())
        {
            std::cerr << "runAnalysis error: " << result.error << "\n";
            return false;
        }

        const app::AnalysisReport& analysis = *result.report;
        report.expect(analysis.contractVersion == 1, "AnalysisReport: contract version is 1");
        report.expect(analysis.files.size() == 1, "AnalysisReport: one file report per input");
        report.expect(analysis.inputFiles.size() == 1 &&
                          analysis.inputFiles.front() == source.string(),
                      "AnalysisReport: input file list is preserved");
        report.expect(analysis.summary.error == 1 && analysis.summary.warning == 0 &&
                          analysis.summary.info == 0,
                      "AnalysisReport: summary counts the single large-alloca error");
        report.expect(!analysis.files.empty() &&
                          analysis.files.front().summary.error == analysis.summary.error,
                      "AnalysisReport: per-file summary matches the total for a single input");
        report.expect(analysis.merged.diagnostics.size() == 1,
                      "AnalysisReport: merged result carries the diagnostic");
        if (!analysis.merged.diagnostics.empty())
        {
            // Read on the Diagnostic itself: consumers do not go through JSON or SARIF.
            const ctrace::stack::Diagnostic& diagnostic = analysis.merged.diagnostics.front();
            report.expect(diagnostic.ruleId == "AllocaTooLarge",
                          "AnalysisReport: the diagnostic names its rule");
            report.expect(diagnostic.cweId == "CWE-770",
                          "AnalysisReport: the diagnostic carries its CWE");
        }

        const std::string json = app::renderReport(analysis, cli::OutputFormat::Json);
        report.expect(json == ctrace::stack::toJson(analysis.merged, source.string()),
                      "renderReport(Json): equals toJson of the merged result");

        const std::string human = app::renderReport(analysis, cli::OutputFormat::Human);
        report.expect(human.rfind("Mode: IR\n", 0) == 0,
                      "renderReport(Human): starts with the mode line");
        report.expect(human.find("Function: big_alloca") != std::string::npos,
                      "renderReport(Human): lists the analyzed function");
        report.expect(human.find("Diagnostics summary: info=0, warning=0, error=1\n") !=
                          std::string::npos,
                      "renderReport(Human): contains the diagnostics summary line");

        const std::string sarif = app::renderReport(analysis, cli::OutputFormat::Sarif);
        report.expect(sarif == ctrace::stack::toSarif(analysis.merged, source.string(),
                                                      "coretrace-stack-analyzer", "0.1.0", ""),
                      "renderReport(Sarif): equals toSarif of the merged result");
        return true;
    }

    bool testUnresolvedCallsMarkStackUnknown(const std::filesystem::path& repoRoot,
                                             TestReport& report)
    {
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        const std::filesystem::path source = repoRoot / "test/unit/unresolved_calls_input.c";
        if (!loadModuleFromSource(source, config, loaded, loadError))
        {
            report.expect(false, "UnresolvedCalls setup: failed to load module: " + loadError);
            return false;
        }

        ctrace::stack::analyzer::ModulePreparationService service;
        ctrace::stack::analyzer::PreparedModule prepared = service.prepare(*loaded.module, config);

        auto estimateOf = [&](const char* name) -> ctrace::stack::analysis::StackEstimate
        {
            const llvm::Function* fn = loaded.module->getFunction(name);
            if (!fn)
                return {};
            auto it = prepared.recursionState.TotalStack.find(fn);
            return it == prepared.recursionState.TotalStack.end()
                       ? ctrace::stack::analysis::StackEstimate{}
                       : it->second;
        };

        report.expect(estimateOf("calls_external").unknown,
                      "UnresolvedCalls: call to external declaration marks max stack unknown");
        report.expect(estimateOf("calls_indirect").unknown,
                      "UnresolvedCalls: indirect call marks max stack unknown");
        report.expect(!estimateOf("calls_defined").unknown,
                      "UnresolvedCalls: call to defined function keeps max stack known");
        report.expect(estimateOf("calls_defined").bytes > estimateOf("leaf").bytes,
                      "UnresolvedCalls: defined callee frame is still accumulated");
        report.expect(!estimateOf("calls_intrinsic_only").unknown,
                      "UnresolvedCalls: LLVM intrinsic call does not mark max stack unknown");
        report.expect(estimateOf("calls_caller_of_external").unknown,
                      "UnresolvedCalls: unknown propagates to callers");
        report.expect(estimateOf("calls_external").bytes > 0,
                      "UnresolvedCalls: lower bound keeps the known local frame");

        return report.failures == 0;
    }

    bool testAssumeExternalFrameReplacesUnknown(const std::filesystem::path& repoRoot,
                                                TestReport& report)
    {
        ctrace::stack::AnalysisConfig config;
        config.assumeExternalFrame = 1;
        config.assumeExternalFrameBytes = 512;
        LoadedModule loaded;
        std::string loadError;
        const std::filesystem::path source = repoRoot / "test/unit/unresolved_calls_input.c";
        if (!loadModuleFromSource(source, config, loaded, loadError))
        {
            report.expect(false, "AssumeExternalFrame setup: failed to load module: " + loadError);
            return false;
        }

        ctrace::stack::analyzer::ModulePreparationService service;
        ctrace::stack::analyzer::PreparedModule prepared = service.prepare(*loaded.module, config);

        auto totalOf = [&](const char* name) -> ctrace::stack::analysis::StackEstimate
        {
            const llvm::Function* fn = loaded.module->getFunction(name);
            auto it = fn ? prepared.recursionState.TotalStack.find(fn)
                         : prepared.recursionState.TotalStack.end();
            return it == prepared.recursionState.TotalStack.end()
                       ? ctrace::stack::analysis::StackEstimate{}
                       : it->second;
        };
        auto localOf = [&](const char* name) -> ctrace::stack::StackSize
        {
            const llvm::Function* fn = loaded.module->getFunction(name);
            auto it = fn ? prepared.localStack.find(fn) : prepared.localStack.end();
            return it == prepared.localStack.end() ? 0 : it->second.bytes;
        };

        report.expect(!totalOf("calls_external").unknown,
                      "AssumeExternalFrame: external call no longer marks max stack unknown");
        report.expect(totalOf("calls_external").bytes == localOf("calls_external") + 512,
                      "AssumeExternalFrame: external call costs the assumed frame");
        report.expect(!totalOf("calls_indirect").unknown,
                      "AssumeExternalFrame: indirect call no longer marks max stack unknown");
        report.expect(totalOf("calls_indirect").bytes == localOf("calls_indirect") + 512,
                      "AssumeExternalFrame: indirect call costs the assumed frame");
        report.expect(totalOf("calls_caller_of_external").bytes ==
                          localOf("calls_caller_of_external") + localOf("calls_external") + 512,
                      "AssumeExternalFrame: assumed frame propagates through callers");
        report.expect(totalOf("calls_intrinsic_only").bytes == localOf("calls_intrinsic_only"),
                      "AssumeExternalFrame: intrinsics are not charged");
        report.expect(totalOf("calls_defined").bytes == localOf("calls_defined") + localOf("leaf"),
                      "AssumeExternalFrame: defined callees keep their real frame");

        return report.failures == 0;
    }
    bool testUninitializedFixpointBudgetIsExplicit(const std::filesystem::path& repoRoot,
                                                   TestReport& report)
    {
        using namespace ctrace::stack::analysis;

        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        const std::filesystem::path source = repoRoot / "test/unit/uninit_fixpoint_budget_input.c";
        if (!loadModuleFromSource(source, config, loaded, loadError))
        {
            report.expect(false, "UninitFixpointBudget setup: failed to load module: " + loadError);
            return false;
        }
        auto analyzeAll = [](const llvm::Function&) { return true; };

        const auto countKind = [](const std::vector<UninitializedLocalReadIssue>& issues,
                                  UninitializedLocalIssueKind kind, const char* func)
        {
            std::size_t count = 0;
            for (const UninitializedLocalReadIssue& issue : issues)
                if (issue.kind == kind && issue.funcName == func)
                    ++count;
            return count;
        };

        // Automatic budget: converges, no incompleteness reported.
        {
            const std::vector<UninitializedLocalReadIssue> issues =
                analyzeUninitializedLocalReads(*loaded.module, analyzeAll, nullptr);
            report.expect(
                countKind(issues, UninitializedLocalIssueKind::AnalysisIncomplete,
                          "reads_uninit") == 0 &&
                    countKind(issues, UninitializedLocalIssueKind::AnalysisIncomplete, "fill") == 0,
                "UninitFixpointBudget: converged analysis reports no incompleteness");
            report.expect(countKind(issues, UninitializedLocalIssueKind::ReadBeforeDefiniteInit,
                                    "reads_uninit") == 1,
                          "UninitFixpointBudget: converged analysis finds the read of x");

            const UninitializedSummaryIndex summaries = buildUninitializedSummaryIndex(
                *loaded.module, analyzeAll, static_cast<const UninitializedSummaryIndex*>(nullptr));
            const auto it =
                summaries.functions.find(linkerSymbolName(*loaded.module->getFunction("fill")));
            const bool claimsWrite = it != summaries.functions.end() &&
                                     !it->second.paramEffects.empty() &&
                                     !it->second.paramEffects[0].writeRanges.empty() &&
                                     !it->second.paramEffects[0].hasUnknownWrite;
            report.expect(
                claimsWrite,
                "UninitFixpointBudget: converged summary of fill claims a definite write");
        }

        // Budget of one iteration: loops cannot converge, and it must be said.
        {
            const std::vector<UninitializedLocalReadIssue> issues =
                analyzeUninitializedLocalReads(*loaded.module, analyzeAll, nullptr,
                                               /*fixpointIterationLimit=*/1);
            report.expect(countKind(issues, UninitializedLocalIssueKind::AnalysisIncomplete,
                                    "reads_uninit") == 1,
                          "UninitFixpointBudget: exhausted budget reports AnalysisIncomplete");
            report.expect(
                countKind(issues, UninitializedLocalIssueKind::AnalysisIncomplete, "fill") == 1,
                "UninitFixpointBudget: every non-converged function is reported once");
            report.expect(countKind(issues, UninitializedLocalIssueKind::ReadBeforeDefiniteInit,
                                    "reads_uninit") == 1,
                          "UninitFixpointBudget: issues found before exhaustion are kept");

            const UninitializedSummaryIndex summaries = buildUninitializedSummaryIndex(
                *loaded.module, analyzeAll, static_cast<const UninitializedSummaryIndex*>(nullptr),
                /*fixpointIterationLimit=*/1);
            const auto it =
                summaries.functions.find(linkerSymbolName(*loaded.module->getFunction("fill")));
            const bool downgraded = it != summaries.functions.end() &&
                                    !it->second.paramEffects.empty() &&
                                    it->second.paramEffects[0].writeRanges.empty() &&
                                    it->second.paramEffects[0].pointerSlotWrites.empty() &&
                                    it->second.paramEffects[0].hasUnknownWrite;
            report.expect(
                downgraded,
                "UninitFixpointBudget: non-converged summary downgrades writes to unknown");

            // The emitter renders it as an Info diagnostic under a rule of its own (an analysis
            // limit, not a finding), so it is visible in JSON/SARIF but hidden by --warnings-only.
            ctrace::stack::AnalysisResult rendered;
            ctrace::stack::analyzer::appendUninitializedLocalReadDiagnostics(rendered, issues);
            std::size_t infoCount = 0;
            bool infoMentionsBudget = false;
            for (const ctrace::stack::Diagnostic& diag : rendered.diagnostics)
            {
                if (diag.severity != ctrace::stack::DiagnosticSeverity::Info)
                    continue;
                ++infoCount;
                infoMentionsBudget = infoMentionsBudget ||
                                     (diag.message.find("did not converge") != std::string::npos &&
                                      diag.ruleId == "UninitializedLocalRead.AnalysisIncomplete");
            }
            report.expect(infoCount == 2 && infoMentionsBudget,
                          "UninitFixpointBudget: AnalysisIncomplete renders as an Info diagnostic");
        }

        return report.failures == 0;
    }
    /// Program-point ranges: a branch constraint must hold only where its edge dominates.
    bool testLinkerSymbolName(TestReport& report)
    {
        using ctrace::stack::analysis::linkerSymbolName;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const auto parse = [&](const std::string& dataLayout)
        {
            return llvm::parseAssemblyString(
                "target datalayout = \"" + dataLayout +
                    "\"\n"
                    "declare void @plain()\n"
                    "declare void @\"\\01verbatim\"()\n"
                    "declare void @_ZN5probe4peekEPNSt3__13tagE()\n"
                    "declare void @_ZN5probe4peekEPNSt7__cxx113tagE()\n",
                error, context);
        };
        const std::unique_ptr<llvm::Module> elf = parse("e-m:e-i64:64-n32:64-S128");
        const std::unique_ptr<llvm::Module> macho = parse("e-m:o-i64:64-n32:64-S128");
        if (!elf || !macho)
        {
            report.expect(false, "LinkerSymbolName setup: the IR does not parse");
            return false;
        }
        report.expect(linkerSymbolName(*elf->getFunction("plain")) == "plain",
                      "LinkerSymbolName: ELF adds no prefix");
        report.expect(linkerSymbolName(*macho->getFunction("plain")) == "_plain",
                      "LinkerSymbolName: Mach-O adds its underscore");
        report.expect(linkerSymbolName(*macho->getFunction("\1verbatim")) == "verbatim",
                      "LinkerSymbolName: an assembler name is taken as written");
        report.expect(linkerSymbolName(*elf->getFunction("_ZN5probe4peekEPNSt3__13tagE")) !=
                          linkerSymbolName(*elf->getFunction("_ZN5probe4peekEPNSt7__cxx113tagE")),
                      "LinkerSymbolName: std::__1 and std::__cxx11 symbols stay distinct");
        return report.failures == 0;
    }

    /// va_start and va_copy write the va_list of the target, or of the calling convention that
    /// the function asks for, as clang declares it and LLVM lowers them: each byte of the
    /// va_list that they write is initialized; the reserved bytes of a 32-bit PowerPC va_list,
    /// which they leave as they are, and the byte after the va_list are not. Without a known
    /// target, the write is one pointer, and the bytes after it stay uninitialized.
    bool testUninitializedVaListBytesFollowTarget(TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        struct Case
        {
            const char* triple;
            const char* dataLayout;
            const char* convention;
            const char* intrinsic;
            unsigned size;
            std::set<unsigned> unwritten;
        };
        const Case cases[] = {
            {"x86_64-unknown-linux-gnu", "e", "", "va_start", 24, {}},
            {"x86_64-unknown-linux-gnu", "e", "", "va_copy", 24, {}},
            {"x86_64-unknown-linux-gnu", "e", "win64cc", "va_start", 8, {}},
            {"x86_64-unknown-linux-gnu", "e", "win64cc", "va_copy", 8, {}},
            {"x86_64-pc-windows-msvc", "e", "", "va_start", 8, {}},
            {"x86_64-pc-windows-msvc", "e", "x86_64_sysvcc", "va_start", 24, {}},
            {"x86_64-unknown-uefi", "e", "", "va_start", 8, {}},
            {"x86_64-unknown-linux-gnux32", "e-p:32:32", "", "va_start", 16, {}},
            {"i686-unknown-linux-gnu", "e-p:32:32", "", "va_start", 4, {}},
            {"aarch64-unknown-linux-gnu", "e", "", "va_start", 32, {}},
            {"aarch64-unknown-linux-gnu", "e", "", "va_copy", 32, {}},
            {"aarch64-unknown-linux-gnu", "e", "win64cc", "va_start", 8, {}},
            {"aarch64-unknown-linux-gnu", "e", "win64cc", "va_copy", 32, {}},
            {"aarch64-pc-windows-msvc", "e", "", "va_start", 8, {}},
            {"arm64-apple-macosx15.0.0", "e", "", "va_start", 8, {}},
            {"arm64_32-apple-watchos", "e-p:32:32", "", "va_start", 4, {}},
            {"powerpc-unknown-linux-gnu", "E-p:32:32", "", "va_start", 12, {2, 3}},
            {"powerpc-unknown-linux-gnu", "E-p:32:32", "", "va_copy", 12, {2, 3}},
            {"powerpcle-unknown-linux-gnu", "e-p:32:32", "", "va_start", 12, {2, 3}},
            {"powerpc-ibm-aix", "E-p:32:32", "", "va_start", 4, {}},
            {"s390x-unknown-linux-gnu", "E", "", "va_start", 32, {}},
            {"s390x-ibm-zos", "E", "", "va_start", 8, {}},
            {"s390x-ibm-zos", "E", "", "va_copy", 8, {}},
            {"s390x-ibm-zos-elf", "E", "", "va_start", 32, {}},
            {"hexagon-unknown-linux-musl", "e-p:32:32", "", "va_start", 12, {}},
            {"hexagon-unknown-elf", "e-p:32:32", "", "va_start", 4, {}},
            {"xtensa-unknown-elf", "e-p:32:32", "", "va_start", 12, {}},
            {"riscv64-unknown-linux-gnu", "e", "", "va_start", 8, {}},
            {"", "e", "", "va_start", 8, {}},
        };
        const auto analyzeAll = [](const llvm::Function&) { return true; };
        for (const Case& c : cases)
        {
            const std::string call = std::string(c.intrinsic) == "va_copy"
                                         ? "call void @llvm.va_copy.p0(ptr %object, ptr %source)"
                                         : "call void @llvm.va_start.p0(ptr %object)";
            const auto readAt = [&](unsigned offset)
            {
                return "define " + std::string(c.convention) + " i8 @read_" +
                       std::to_string(offset) +
                       "(ptr %source, ...) {\n"
                       "  %object = alloca [64 x i8], align 16\n  " +
                       call + "\n  %byte = getelementptr inbounds i8, ptr %object, i64 " +
                       std::to_string(offset) +
                       "\n  %value = load i8, ptr %byte\n  ret i8 %value\n}\n";
            };
            std::string ir = std::string("target datalayout = \"") + c.dataLayout +
                             "\"\ntarget triple = \"" + c.triple +
                             "\"\ndeclare void @llvm.va_start.p0(ptr)\n"
                             "declare void @llvm.va_copy.p0(ptr, ptr)\n";
            std::set<std::string> expected{"read_" + std::to_string(c.size)};
            for (unsigned offset = 0; offset <= c.size; ++offset)
            {
                ir += readAt(offset);
                if (c.unwritten.count(offset))
                    expected.insert("read_" + std::to_string(offset));
            }
            const std::string label = std::string("Uninitialized va_list: ") + c.intrinsic +
                                      " on " + (*c.triple ? c.triple : "no target") +
                                      (*c.convention ? std::string(", ") + c.convention : "") +
                                      " writes " + std::to_string(c.size) + " bytes" +
                                      (c.unwritten.empty() ? "" : " but its reserved bytes");
            llvm::LLVMContext context;
            llvm::SMDiagnostic error;
            const std::unique_ptr<llvm::Module> module =
                llvm::parseAssemblyString(ir, error, context);
            if (!module)
            {
                report.expect(false, label + ": the IR does not parse");
                continue;
            }
            std::set<std::string> reported;
            for (const UninitializedLocalReadIssue& issue :
                 analyzeUninitializedLocalReads(*module, analyzeAll, nullptr))
            {
                reported.insert(issue.funcName);
            }
            report.expect(reported == expected, label);
        }
        return report.failures == 0;
    }

    /// A function that copies a 32-bit PowerPC va_list through a pointer that its parameter holds
    /// writes two fields of the pointee: the counts at its start, and the two pointers four bytes
    /// after it. Its summary keeps where each starts in the pointee, which its callers apply.
    bool testUninitializedSummaryKeepsPointeeOffsets(TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> module = llvm::parseAssemblyString(R"IR(
target datalayout = "E-m:e-p:32:32-Fn32-i64:64-n32"
target triple = "powerpc-unknown-linux-gnu"
declare void @llvm.va_copy.p0(ptr, ptr)

define void @copies_into_holder(ptr %into, ptr %from) {
  %list = load ptr, ptr %into
  call void @llvm.va_copy.p0(ptr %list, ptr %from)
  ret void
}
)IR",
                                                                               error, context);
        if (!module)
        {
            report.expect(false, "Pointee offsets: the IR does not parse");
            return false;
        }
        const UninitializedSummaryIndex index = buildUninitializedSummaryIndex(
            *module, [](const llvm::Function&) { return true; },
            static_cast<const UninitializedSummaryIndex*>(nullptr));
        const auto it =
            index.functions.find(linkerSymbolName(*module->getFunction("copies_into_holder")));
        const bool hasEffect = it != index.functions.end() && !it->second.paramEffects.empty();
        report.expect(hasEffect, "Pointee offsets: copies_into_holder writes through its holder");
        if (!hasEffect)
            return false;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> writes;
        bool throughSlotZero = true;
        for (const UninitializedSummaryPointerSlotWrite& write :
             it->second.paramEffects[0].pointerSlotWrites)
        {
            throughSlotZero = throughSlotZero && write.slotOffset == 0;
            writes.emplace_back(write.pointeeOffset, write.writeSizeBytes);
        }
        std::sort(writes.begin(), writes.end());
        report.expect(throughSlotZero && writes == decltype(writes){{0, 2}, {4, 8}},
                      "Pointee offsets: the counts at 0 and the pointers at 4, through slot 0");
        return report.failures == 0;
    }

    /// The functions of @ir that the uninitialized-variable analysis reports a read in, or
    /// nullopt when @ir does not parse.
    std::optional<std::set<std::string>> uninitializedReadsIn(const std::string& ir)
    {
        using namespace ctrace::stack::analysis;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> module = llvm::parseAssemblyString(ir, error, context);
        if (!module)
            return std::nullopt;
        std::set<std::string> reported;
        for (const UninitializedLocalReadIssue& issue : analyzeUninitializedLocalReads(
                 *module, [](const llvm::Function&) { return true; }, nullptr))
        {
            reported.insert(issue.funcName);
        }
        return reported;
    }

    /// llvm.lifetime.start leaves a local with an uninitialized value, llvm.lifetime.end leaves
    /// it dead, and either, through an address past its first byte, fills the whole object with
    /// poison: what was written before is no longer read as a value.
    bool testUninitializedLifetimeMarkersForgetWrites(TestReport& report)
    {
        const std::string ir = R"IR(
declare void @llvm.lifetime.start.p0(i64, ptr)
declare void @llvm.lifetime.end.p0(i64, ptr)

define i8 @starts_again() {
  %object = alloca [4 x i8]
  store i32 0, ptr %object
  call void @llvm.lifetime.start.p0(i64 4, ptr %object)
  %value = load i8, ptr %object
  ret i8 %value
}

define i8 @ends() {
  %object = alloca [4 x i8]
  call void @llvm.lifetime.start.p0(i64 4, ptr %object)
  store i32 0, ptr %object
  call void @llvm.lifetime.end.p0(i64 4, ptr %object)
  %value = load i8, ptr %object
  ret i8 %value
}

define i8 @marks_a_later_byte() {
  %object = alloca [4 x i8]
  store i32 0, ptr %object
  %later = getelementptr inbounds i8, ptr %object, i64 2
  call void @llvm.lifetime.start.p0(i64 1, ptr %later)
  %value = load i8, ptr %object
  ret i8 %value
}

define i8 @keeps_one_lifetime() {
  %object = alloca [4 x i8]
  call void @llvm.lifetime.start.p0(i64 4, ptr %object)
  store i32 0, ptr %object
  %value = load i8, ptr %object
  call void @llvm.lifetime.end.p0(i64 4, ptr %object)
  ret i8 %value
}
)IR";
        const auto reported = uninitializedReadsIn(ir);
        report.expect(reported.has_value(), "Lifetime markers: the IR parses");
        report.expect(reported && reported->count("starts_again") == 1,
                      "Lifetime markers: a lifetime that starts again forgets what was written");
        report.expect(reported && reported->count("ends") == 1,
                      "Lifetime markers: a lifetime that ends forgets what was written");
        report.expect(reported && reported->count("marks_a_later_byte") == 1,
                      "Lifetime markers: a marker past the first byte forgets the whole object");
        report.expect(reported && reported->count("keeps_one_lifetime") == 0,
                      "Lifetime markers: a write and a read in one lifetime are not reported");
        return report.failures == 0;
    }

    /// A check that snprintf succeeded counts what it wrote, "%f" there: three characters and the
    /// terminator. It holds of the buffer the call wrote, which the branch no longer sees once a
    /// lifetime of it starts or ends after the call: in the block of the call, in a block between
    /// the call and the branch, or before the branch of the call's own block. A lifetime that
    /// starts in each round, before the call, keeps it.
    bool testUninitializedSnprintfCheckKeepsItsLifetime(TestReport& report)
    {
        const std::string ir = R"IR(
@format = private constant [3 x i8] c"%f\00"
declare i32 @snprintf(ptr, i64, ptr, ...)
declare void @llvm.lifetime.start.p0(i64, ptr)
declare void @llvm.lifetime.end.p0(i64, ptr)

define i8 @restarts_before_check(double %number) {
entry:
  %text = alloca [32 x i8]
  call void @llvm.lifetime.start.p0(i64 32, ptr %text)
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %text, i64 32, ptr @format, double %number)
  call void @llvm.lifetime.end.p0(i64 32, ptr %text)
  call void @llvm.lifetime.start.p0(i64 32, ptr %text)
  br label %check
check:
  %failed = icmp slt i32 %call, 0
  br i1 %failed, label %out, label %read
read:
  %byte = getelementptr inbounds i8, ptr %text, i64 2
  %value = load i8, ptr %byte
  ret i8 %value
out:
  ret i8 0
}

define i8 @ends_before_check(double %number) {
entry:
  %text = alloca [32 x i8]
  call void @llvm.lifetime.start.p0(i64 32, ptr %text)
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %text, i64 32, ptr @format, double %number)
  call void @llvm.lifetime.end.p0(i64 32, ptr %text)
  %failed = icmp slt i32 %call, 0
  br i1 %failed, label %out, label %read
read:
  %byte = getelementptr inbounds i8, ptr %text, i64 2
  %value = load i8, ptr %byte
  ret i8 %value
out:
  ret i8 0
}

define i8 @restarts_in_between_block(double %number) {
entry:
  %text = alloca [32 x i8]
  call void @llvm.lifetime.start.p0(i64 32, ptr %text)
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %text, i64 32, ptr @format, double %number)
  br label %between
between:
  call void @llvm.lifetime.end.p0(i64 32, ptr %text)
  call void @llvm.lifetime.start.p0(i64 32, ptr %text)
  br label %check
check:
  %failed = icmp slt i32 %call, 0
  br i1 %failed, label %out, label %read
read:
  %byte = getelementptr inbounds i8, ptr %text, i64 2
  %value = load i8, ptr %byte
  ret i8 %value
out:
  ret i8 0
}

define i8 @checks_each_round(double %number, i32 %rounds) {
entry:
  %text = alloca [32 x i8]
  br label %round
round:
  %done = phi i32 [ 0, %entry ], [ %next, %read ]
  call void @llvm.lifetime.start.p0(i64 32, ptr %text)
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %text, i64 32, ptr @format, double %number)
  br label %check
check:
  %failed = icmp slt i32 %call, 0
  br i1 %failed, label %out, label %read
read:
  %byte = getelementptr inbounds i8, ptr %text, i64 2
  %value = load i8, ptr %byte
  call void @llvm.lifetime.end.p0(i64 32, ptr %text)
  %next = add i32 %done, 1
  %more = icmp slt i32 %next, %rounds
  br i1 %more, label %round, label %last
last:
  ret i8 %value
out:
  ret i8 0
}

define i8 @keeps_one_lifetime(double %number) {
entry:
  %text = alloca [32 x i8]
  call void @llvm.lifetime.start.p0(i64 32, ptr %text)
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %text, i64 32, ptr @format, double %number)
  %failed = icmp slt i32 %call, 0
  br i1 %failed, label %out, label %read
read:
  %byte = getelementptr inbounds i8, ptr %text, i64 2
  %value = load i8, ptr %byte
  call void @llvm.lifetime.end.p0(i64 32, ptr %text)
  ret i8 %value
out:
  ret i8 0
}
)IR";
        const auto reported = uninitializedReadsIn(ir);
        report.expect(reported.has_value(), "Checked snprintf across lifetimes: the IR parses");
        report.expect(reported && reported->count("restarts_before_check") == 1,
                      "Checked snprintf across lifetimes: a lifetime that starts again after the "
                      "call, in its block, leaves the buffer unproven");
        report.expect(reported && reported->count("ends_before_check") == 1,
                      "Checked snprintf across lifetimes: a lifetime that ends before the branch "
                      "leaves the buffer unproven");
        report.expect(reported && reported->count("restarts_in_between_block") == 1,
                      "Checked snprintf across lifetimes: a lifetime that starts again in a block "
                      "between the call and the branch leaves the buffer unproven");
        report.expect(reported && reported->count("checks_each_round") == 0,
                      "Checked snprintf across lifetimes: a lifetime that starts in each round, "
                      "before the call, keeps the proof");
        report.expect(reported && reported->count("keeps_one_lifetime") == 0,
                      "Checked snprintf across lifetimes: one lifetime keeps the proof");
        return report.failures == 0;
    }

    /// A va_copy into the va_list of a caller, directly, through a pointer that a parameter
    /// holds, or through a call, also one given the caller's own va_list inside a structure,
    /// counts for the caller only when every path to the return makes it, in one block or in a
    /// block of each branch. After a copy that a path skips, the read of that va_list is
    /// reported; after copies on both branches, it is not. So in the module of the copy and in
    /// another one given its summaries, also through a function of that other module that calls
    /// an imported copy on one path only.
    bool testUninitializedVaListCopyCountsWhenMadeBeforeEveryReturn(TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const std::string header = "target datalayout = \"e-m:o-i64:64-i128:128-n32:64-S128\"\n"
                                   "target triple = \"arm64-apple-macosx15.0.0\"\n";
        const std::string copiers = R"IR(
declare void @llvm.va_copy.p0(ptr, ptr)

define void @maybe_copies_held(ptr %holder, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %then, label %done
then:
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  br label %done
done:
  ret void
}

define void @always_copies_held(ptr %holder, ptr %from, i1 %copy) {
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}

define void @maybe_copies_into(ptr %into, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %then, label %done
then:
  call void @llvm.va_copy.p0(ptr %into, ptr %from)
  br label %done
done:
  ret void
}

define void @always_copies_into(ptr %into, ptr %from, i1 %copy) {
  call void @llvm.va_copy.p0(ptr %into, ptr %from)
  ret void
}

define void @maybe_calls_copier(ptr %into, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %then, label %done
then:
  call void @always_copies_into(ptr %into, ptr %from, i1 %copy)
  br label %done
done:
  ret void
}

define void @always_calls_copier(ptr %into, ptr %from, i1 %copy) {
  call void @always_copies_into(ptr %into, ptr %from, i1 %copy)
  ret void
}

define void @maybe_calls_held_copier(ptr %holder, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %then, label %done
then:
  call void @always_copies_held(ptr %holder, ptr %from, i1 %copy)
  br label %done
done:
  ret void
}

define void @always_calls_held_copier(ptr %holder, ptr %from, i1 %copy) {
  call void @always_copies_held(ptr %holder, ptr %from, i1 %copy)
  ret void
}

define void @maybe_copies_param_through_holder(ptr %into, ptr %from, i1 %copy) {
entry:
  %holder = alloca ptr
  store ptr %into, ptr %holder
  br i1 %copy, label %then, label %done
then:
  call void @always_copies_held(ptr %holder, ptr %from, i1 %copy)
  br label %done
done:
  ret void
}

define void @always_copies_param_through_holder(ptr %into, ptr %from, i1 %copy) {
  %holder = alloca ptr
  store ptr %into, ptr %holder
  call void @always_copies_held(ptr %holder, ptr %from, i1 %copy)
  ret void
}

define void @both_copy_held(ptr %holder, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %one, label %other
one:
  %target.one = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target.one, ptr %from)
  br label %done
other:
  %target.other = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target.other, ptr %from)
  br label %done
done:
  ret void
}

define void @both_copy_into(ptr %into, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %one, label %other
one:
  call void @llvm.va_copy.p0(ptr %into, ptr %from)
  br label %done
other:
  call void @llvm.va_copy.p0(ptr %into, ptr %from)
  br label %done
done:
  ret void
}

define void @both_call_copier(ptr %into, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %one, label %other
one:
  call void @always_copies_into(ptr %into, ptr %from, i1 %copy)
  br label %done
other:
  call void @always_copies_into(ptr %into, ptr %from, i1 %copy)
  br label %done
done:
  ret void
}

define void @both_call_held_copier(ptr %holder, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %one, label %other
one:
  call void @always_copies_held(ptr %holder, ptr %from, i1 %copy)
  br label %done
other:
  call void @always_copies_held(ptr %holder, ptr %from, i1 %copy)
  br label %done
done:
  ret void
}

define void @mixed_copy_into(ptr %into, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %one, label %other
one:
  call void @llvm.va_copy.p0(ptr %into, ptr %from)
  br label %done
other:
  call void @always_copies_into(ptr %into, ptr %from, i1 %copy)
  br label %done
done:
  ret void
}
)IR";
        const auto heldReader = [](const std::string& reader, const std::string& copier)
        {
            return "define ptr @" + reader +
                   "(ptr %from, i1 %copy) {\n"
                   "  %destination = alloca ptr\n  %holder = alloca ptr\n"
                   "  store ptr %destination, ptr %holder\n  call void @" +
                   copier +
                   "(ptr %holder, ptr %from, i1 %copy)\n"
                   "  %value = load ptr, ptr %destination\n  ret ptr %value\n}\n";
        };
        const auto directReader = [](const std::string& reader, const std::string& copier)
        {
            return "define ptr @" + reader +
                   "(ptr %from, i1 %copy) {\n  %destination = alloca ptr\n  call void @" + copier +
                   "(ptr %destination, ptr %from, i1 %copy)\n"
                   "  %value = load ptr, ptr %destination\n  ret ptr %value\n}\n";
        };
        const std::string readers =
            heldReader("reads_maybe_held", "maybe_copies_held") +
            heldReader("reads_always_held", "always_copies_held") +
            directReader("reads_maybe_into", "maybe_copies_into") +
            directReader("reads_always_into", "always_copies_into") +
            directReader("reads_maybe_through_call", "maybe_calls_copier") +
            directReader("reads_always_through_call", "always_calls_copier") +
            heldReader("reads_maybe_held_through_call", "maybe_calls_held_copier") +
            heldReader("reads_always_held_through_call", "always_calls_held_copier") +
            directReader("reads_maybe_param_through_holder", "maybe_copies_param_through_holder") +
            directReader("reads_always_param_through_holder",
                         "always_copies_param_through_holder") +
            heldReader("reads_both_held", "both_copy_held") +
            directReader("reads_both_into", "both_copy_into") +
            directReader("reads_both_through_call", "both_call_copier") +
            heldReader("reads_both_held_through_call", "both_call_held_copier") +
            directReader("reads_mixed_into", "mixed_copy_into");
        const std::string declarations =
            "declare void @maybe_copies_held(ptr, ptr, i1)\n"
            "declare void @always_copies_held(ptr, ptr, i1)\n"
            "declare void @maybe_copies_into(ptr, ptr, i1)\n"
            "declare void @always_copies_into(ptr, ptr, i1)\n"
            "declare void @maybe_calls_copier(ptr, ptr, i1)\n"
            "declare void @always_calls_copier(ptr, ptr, i1)\n"
            "declare void @maybe_calls_held_copier(ptr, ptr, i1)\n"
            "declare void @always_calls_held_copier(ptr, ptr, i1)\n"
            "declare void @maybe_copies_param_through_holder(ptr, ptr, i1)\n"
            "declare void @always_copies_param_through_holder(ptr, ptr, i1)\n"
            "declare void @both_copy_held(ptr, ptr, i1)\n"
            "declare void @both_copy_into(ptr, ptr, i1)\n"
            "declare void @both_call_copier(ptr, ptr, i1)\n"
            "declare void @both_call_held_copier(ptr, ptr, i1)\n"
            "declare void @mixed_copy_into(ptr, ptr, i1)\n";
        const std::set<std::string> expected{"reads_maybe_held", "reads_maybe_held_through_call",
                                             "reads_maybe_into", "reads_maybe_through_call",
                                             "reads_maybe_param_through_holder"};

        const auto sameModule = uninitializedReadsIn(header + copiers + readers);
        report.expect(sameModule && *sameModule == expected,
                      "Conditional va_copy: in one module, only the reads after a copy that a "
                      "path skips are reported");

        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> definitions =
            llvm::parseAssemblyString(header + copiers, error, context);
        // Functions of the module of the readers that call an imported copy on one path only,
        // or on every path to their return.
        const std::string localCallers = R"IR(
define void @maybe_calls_imported_copier(ptr %into, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %then, label %done
then:
  call void @always_copies_into(ptr %into, ptr %from, i1 %copy)
  br label %done
done:
  ret void
}

define void @always_calls_imported_copier(ptr %into, ptr %from, i1 %copy) {
  call void @always_copies_into(ptr %into, ptr %from, i1 %copy)
  ret void
}

define void @maybe_calls_imported_held_copier(ptr %holder, ptr %from, i1 %copy) {
entry:
  br i1 %copy, label %then, label %done
then:
  call void @always_copies_held(ptr %holder, ptr %from, i1 %copy)
  br label %done
done:
  ret void
}

define void @always_calls_imported_held_copier(ptr %holder, ptr %from, i1 %copy) {
  call void @always_copies_held(ptr %holder, ptr %from, i1 %copy)
  ret void
}
)IR";
        const std::string localReaders =
            directReader("reads_maybe_through_local_call", "maybe_calls_imported_copier") +
            directReader("reads_always_through_local_call", "always_calls_imported_copier") +
            heldReader("reads_maybe_held_through_local_call", "maybe_calls_imported_held_copier") +
            heldReader("reads_always_held_through_local_call", "always_calls_imported_held_copier");
        const std::unique_ptr<llvm::Module> uses = llvm::parseAssemblyString(
            header + declarations + readers + localCallers + localReaders, error, context);
        if (!definitions || !uses)
        {
            report.expect(false, "Conditional va_copy: the IR of the two modules does not parse");
            return false;
        }
        const auto analyzeAll = [](const llvm::Function&) { return true; };
        const UninitializedSummaryIndex index = buildUninitializedSummaryIndex(
            *definitions, analyzeAll, static_cast<const UninitializedSummaryIndex*>(nullptr));
        std::set<std::string> acrossModules;
        for (const UninitializedLocalReadIssue& issue :
             analyzeUninitializedLocalReads(*uses, analyzeAll, &index))
        {
            acrossModules.insert(issue.funcName);
        }
        std::set<std::string> expectedAcross = expected;
        expectedAcross.insert(
            {"reads_maybe_through_local_call", "reads_maybe_held_through_local_call"});
        report.expect(acrossModules == expectedAcross,
                      "Conditional va_copy: across modules, only the reads after a copy that a "
                      "path skips are reported");
        return report.failures == 0;
    }

    /// A va_copy through the pointer that a structure of the caller holds goes to the va_list
    /// that this pointer designates when the copy is made: one that the function stored there
    /// before the copy, also on both branches of a test, or the caller's own when it stores
    /// another one after the copy. Where a path changes the pointer and another does not, where
    /// two branches store different ones, or where a call or a store over part of it may change
    /// it, no va_list is known to be written: the one that the caller gave stays without a
    /// value. In one module and in another one given its summaries.
    bool testUninitializedHeldPointerWriteGoesWhereThePointerPoints(TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const std::string header = "target datalayout = \"e-m:o-i64:64-i128:128-n32:64-S128\"\n"
                                   "target triple = \"arm64-apple-macosx15.0.0\"\n";
        const std::string copiers = R"IR(
declare void @llvm.va_copy.p0(ptr, ptr)

define void @retargets_then_copies(ptr %holder, ptr %fresh, ptr %from, i1 %retarget) {
  store ptr %fresh, ptr %holder
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}

define void @copies_then_retargets(ptr %holder, ptr %fresh, ptr %from, i1 %retarget) {
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  store ptr %fresh, ptr %holder
  ret void
}

define void @maybe_retargets_then_copies(ptr %holder, ptr %fresh, ptr %from, i1 %retarget) {
entry:
  br i1 %retarget, label %store, label %copy
store:
  store ptr %fresh, ptr %holder
  br label %copy
copy:
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}

define void @retargets_on_both_branches(ptr %holder, ptr %fresh, ptr %from, i1 %retarget) {
entry:
  br i1 %retarget, label %one, label %other
one:
  store ptr %fresh, ptr %holder
  br label %copy
other:
  store ptr %fresh, ptr %holder
  br label %copy
copy:
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}

define void @clobbers_target_then_copies(ptr %holder, ptr %fresh, ptr %from, i1 %retarget) {
  store i32 0, ptr %holder
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}

define void @set_target(ptr %holder, ptr %fresh) {
  store ptr %fresh, ptr %holder
  ret void
}

define void @calls_to_retarget_then_copies(ptr %holder, ptr %fresh, ptr %from, i1 %retarget) {
  call void @set_target(ptr %holder, ptr %fresh)
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}

define void @retargets_to_either(ptr %holder, ptr %fresh, ptr %other, ptr %from, i1 %retarget) {
entry:
  br i1 %retarget, label %one, label %two
one:
  store ptr %fresh, ptr %holder
  br label %copy
two:
  store ptr %other, ptr %holder
  br label %copy
copy:
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}
)IR";
        // Each reader reads one of the two va_lists and gives the other one a value first.
        const auto reader = [](const std::string& name, const std::string& copier, bool readsOld)
        {
            const std::string given = readsOld ? "%fresh" : "%untouched";
            const std::string read = readsOld ? "%untouched" : "%fresh";
            return "define ptr @" + name +
                   "(ptr %from, i1 %retarget) {\n"
                   "  %untouched = alloca ptr\n  %fresh = alloca ptr\n  %holder = alloca ptr\n"
                   "  store ptr null, ptr " +
                   given + "\n  store ptr %untouched, ptr %holder\n  call void @" + copier +
                   "(ptr %holder, ptr %fresh, ptr %from, i1 %retarget)\n  %value = load ptr, ptr " +
                   read + "\n  ret ptr %value\n}\n";
        };
        // Each reads one of the two va_lists that either branch stores, and gives the other one a
        // value first.
        const auto eitherReader = [](const std::string& name, const std::string& read)
        {
            const std::string given = read == "%fresh" ? "%other" : "%fresh";
            return "define ptr @" + name +
                   "(ptr %from, i1 %retarget) {\n"
                   "  %untouched = alloca ptr\n  %fresh = alloca ptr\n  %other = alloca ptr\n"
                   "  %holder = alloca ptr\n  store ptr null, ptr %untouched\n  store ptr null, "
                   "ptr " +
                   given +
                   "\n  store ptr %untouched, ptr %holder\n"
                   "  call void @retargets_to_either(ptr %holder, ptr %fresh, ptr %other, ptr "
                   "%from, "
                   "i1 %retarget)\n  %value = load ptr, ptr " +
                   read + "\n  ret ptr %value\n}\n";
        };
        const std::string readers =
            reader("reads_old_after_retarget", "retargets_then_copies", true) +
            reader("reads_new_after_retarget", "retargets_then_copies", false) +
            reader("reads_old_after_copy_then_retarget", "copies_then_retargets", true) +
            reader("reads_new_after_copy_then_retarget", "copies_then_retargets", false) +
            reader("reads_old_after_maybe_retarget", "maybe_retargets_then_copies", true) +
            reader("reads_new_after_maybe_retarget", "maybe_retargets_then_copies", false) +
            reader("reads_old_after_both_branches", "retargets_on_both_branches", true) +
            reader("reads_new_after_both_branches", "retargets_on_both_branches", false) +
            reader("reads_old_after_call_retarget", "calls_to_retarget_then_copies", true) +
            reader("reads_old_after_clobber", "clobbers_target_then_copies", true) +
            eitherReader("reads_fresh_after_either", "%fresh") +
            eitherReader("reads_other_after_either", "%other");
        const std::string declarations =
            "declare void @retargets_then_copies(ptr, ptr, ptr, i1)\n"
            "declare void @copies_then_retargets(ptr, ptr, ptr, i1)\n"
            "declare void @maybe_retargets_then_copies(ptr, ptr, ptr, i1)\n"
            "declare void @retargets_on_both_branches(ptr, ptr, ptr, i1)\n"
            "declare void @calls_to_retarget_then_copies(ptr, ptr, ptr, i1)\n"
            "declare void @clobbers_target_then_copies(ptr, ptr, ptr, i1)\n"
            "declare void @retargets_to_either(ptr, ptr, ptr, ptr, i1)\n";
        const std::set<std::string> expected{
            "reads_old_after_retarget",       "reads_new_after_copy_then_retarget",
            "reads_old_after_maybe_retarget", "reads_new_after_maybe_retarget",
            "reads_old_after_both_branches",  "reads_old_after_call_retarget",
            "reads_fresh_after_either",       "reads_other_after_either",
            "reads_old_after_clobber"};

        const auto sameModule = uninitializedReadsIn(header + copiers + readers);
        report.expect(sameModule && *sameModule == expected,
                      "Retargeted held pointer: in one module, the copy goes where the pointer "
                      "points when it is made");

        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> definitions =
            llvm::parseAssemblyString(header + copiers, error, context);
        const std::unique_ptr<llvm::Module> uses =
            llvm::parseAssemblyString(header + declarations + readers, error, context);
        if (!definitions || !uses)
        {
            report.expect(false,
                          "Retargeted held pointer: the IR of the two modules does not parse");
            return false;
        }
        const auto analyzeAll = [](const llvm::Function&) { return true; };
        const UninitializedSummaryIndex index = buildUninitializedSummaryIndex(
            *definitions, analyzeAll, static_cast<const UninitializedSummaryIndex*>(nullptr));
        std::set<std::string> acrossModules;
        for (const UninitializedLocalReadIssue& issue :
             analyzeUninitializedLocalReads(*uses, analyzeAll, &index))
        {
            acrossModules.insert(issue.funcName);
        }
        report.expect(acrossModules == expected,
                      "Retargeted held pointer: across modules, the copy goes where the pointer "
                      "points when it is made");
        return report.failures == 0;
    }

    /// A function that copies through the pointer that a structure holds writes the va_list
    /// that this pointer designates when it is called. After the caller's last store there, a
    /// call given the structure that may store another pointer there, because its summary writes
    /// these bytes or because no summary describes it, leaves the va_list stored before without a
    /// known value; a call whose summary writes only another field keeps it, and so does a
    /// memset of a known length that writes other bytes, as the padding of the structure. A
    /// function that
    /// stores its own pointer in the structure that its caller gave, then calls the copier,
    /// writes its own va_list, not its caller's. In one module and in another one given its
    /// summaries.
    bool testUninitializedHeldPointerIsTheOneAtTheCall(TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const std::string header = "target datalayout = \"e-m:o-i64:64-i128:128-n32:64-S128\"\n"
                                   "target triple = \"arm64-apple-macosx15.0.0\"\n";
        const std::string callees = R"IR(
declare void @llvm.va_copy.p0(ptr, ptr)
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
declare void @unknown(ptr)

define void @set_target(ptr %holder, ptr %fresh) {
  store ptr %fresh, ptr %holder
  ret void
}

define void @set_flags(ptr %holder) {
  %flags = getelementptr inbounds i8, ptr %holder, i64 8
  store i32 1, ptr %flags
  ret void
}

define void @copies_through_holder(ptr %holder, ptr %from) {
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}

define void @sets_flags_then_copies(ptr %holder, ptr %from) {
  call void @set_flags(ptr %holder)
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}

define void @stores_own_then_copies(ptr %holder, ptr %from) {
  %own = alloca ptr
  store ptr %own, ptr %holder
  call void @copies_through_holder(ptr %holder, ptr %from)
  ret void
}
)IR";
        // Each reader stores %untouched in the structure, makes the calls of @calls, and reads
        // %untouched.
        const auto reader = [](const std::string& name, const std::string& calls)
        {
            return "define ptr @" + name +
                   "(ptr %from) {\n"
                   "  %untouched = alloca ptr\n  %fresh = alloca ptr\n"
                   "  %holder = alloca { ptr, i32 }\n  store ptr null, ptr %fresh\n"
                   "  store ptr %untouched, ptr %holder\n" +
                   calls + "  %value = load ptr, ptr %untouched\n  ret ptr %value\n}\n";
        };
        const std::string copies = "  call void @copies_through_holder(ptr %holder, ptr %from)\n";
        const std::string readers =
            reader("reads_after_copy", copies) +
            reader("reads_after_retarget_then_copy",
                   "  call void @set_target(ptr %holder, ptr %fresh)\n" + copies) +
            reader("reads_after_unknown_then_copy",
                   "  call void @unknown(ptr %holder)\n" + copies) +
            reader("reads_after_flags_then_copy",
                   "  call void @set_flags(ptr %holder)\n" + copies) +
            reader("reads_after_copy_behind_flags",
                   "  call void @sets_flags_then_copies(ptr %holder, ptr %from)\n") +
            reader("reads_after_copy_into_own",
                   "  call void @stores_own_then_copies(ptr %holder, ptr %from)\n") +
            reader("reads_after_padding_set_then_copy",
                   "  %padding = getelementptr inbounds i8, ptr %holder, i64 12\n"
                   "  call void @llvm.memset.p0.i64(ptr %padding, i8 0, i64 4, i1 false)\n" +
                       copies) +
            reader("reads_after_target_set_to_zero_then_copy",
                   "  call void @llvm.memset.p0.i64(ptr %holder, i8 0, i64 8, i1 false)\n" +
                       copies);
        const std::string declarations = "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)\n"
                                         "declare void @unknown(ptr)\n"
                                         "declare void @set_target(ptr, ptr)\n"
                                         "declare void @set_flags(ptr)\n"
                                         "declare void @copies_through_holder(ptr, ptr)\n"
                                         "declare void @sets_flags_then_copies(ptr, ptr)\n"
                                         "declare void @stores_own_then_copies(ptr, ptr)\n";
        const std::set<std::string> expected{
            "reads_after_retarget_then_copy", "reads_after_target_set_to_zero_then_copy",
            "reads_after_unknown_then_copy", "reads_after_copy_into_own"};

        const auto sameModule = uninitializedReadsIn(header + callees + readers);
        report.expect(sameModule && *sameModule == expected,
                      "Held pointer at the call: in one module, the copy goes where the pointer "
                      "points when the copier is called");

        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> definitions =
            llvm::parseAssemblyString(header + callees, error, context);
        const std::unique_ptr<llvm::Module> uses =
            llvm::parseAssemblyString(header + declarations + readers, error, context);
        if (!definitions || !uses)
        {
            report.expect(false, "Held pointer at the call: the IR of the two modules does not "
                                 "parse");
            return false;
        }
        const auto analyzeAll = [](const llvm::Function&) { return true; };
        const UninitializedSummaryIndex index = buildUninitializedSummaryIndex(
            *definitions, analyzeAll, static_cast<const UninitializedSummaryIndex*>(nullptr));
        std::set<std::string> acrossModules;
        for (const UninitializedLocalReadIssue& issue :
             analyzeUninitializedLocalReads(*uses, analyzeAll, &index))
        {
            acrossModules.insert(issue.funcName);
        }
        report.expect(acrossModules == expected,
                      "Held pointer at the call: across modules, the copy goes where the pointer "
                      "points when the copier is called");
        return report.failures == 0;
    }

    /// A function that leaves the value of one of its parameters in a slot of what another one
    /// points to, on every path to its return, keeps it in its summary. After a call to it, or
    /// to a function that calls it, a copy through that slot writes the va_list that the caller
    /// gave it: so when the caller calls the copier next, and when the function itself copies
    /// after it. A function that stores it on one path only, or that stores another pointer,
    /// leaves no known pointer there. In one module and in another one given its summaries.
    bool testUninitializedSummaryKeepsThePointerLeftInASlot(TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const std::string header = "target datalayout = \"e-m:o-i64:64-i128:128-n32:64-S128\"\n"
                                   "target triple = \"arm64-apple-macosx15.0.0\"\n";
        const std::string callees = R"IR(
@other = global ptr null

declare void @llvm.va_copy.p0(ptr, ptr)

define void @set_target(ptr %holder, ptr %fresh, i1 %retarget) {
  store ptr %fresh, ptr %holder
  ret void
}

define void @set_target_through_call(ptr %holder, ptr %fresh, i1 %retarget) {
  call void @set_target(ptr %holder, ptr %fresh, i1 %retarget)
  ret void
}

define void @maybe_set_target(ptr %holder, ptr %fresh, i1 %retarget) {
entry:
  br i1 %retarget, label %store, label %done
store:
  store ptr %fresh, ptr %holder
  br label %done
done:
  ret void
}

define void @set_target_to_global(ptr %holder, ptr %fresh, i1 %retarget) {
  store ptr @other, ptr %holder
  ret void
}

define void @copies_through_holder(ptr %holder, ptr %from) {
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}

define void @sets_target_then_copies(ptr %holder, ptr %fresh, ptr %from) {
  call void @set_target(ptr %holder, ptr %fresh, i1 true)
  %target = load ptr, ptr %holder
  call void @llvm.va_copy.p0(ptr %target, ptr %from)
  ret void
}
)IR";
        // Each reader gives %untouched a value, stores it in the structure, makes the calls of
        // @calls, and reads %fresh.
        const auto reader = [](const std::string& name, const std::string& calls)
        {
            return "define ptr @" + name +
                   "(ptr %from, i1 %retarget) {\n"
                   "  %untouched = alloca ptr\n  %fresh = alloca ptr\n  %holder = alloca ptr\n"
                   "  store ptr null, ptr %untouched\n  store ptr %untouched, ptr %holder\n" +
                   calls + "  %value = load ptr, ptr %fresh\n  ret ptr %value\n}\n";
        };
        const auto setsThenCopies = [](const std::string& setter)
        {
            return "  call void @" + setter +
                   "(ptr %holder, ptr %fresh, i1 %retarget)\n"
                   "  call void @copies_through_holder(ptr %holder, ptr %from)\n";
        };
        const std::string readers =
            reader("reads_fresh_after_set_target", setsThenCopies("set_target")) +
            reader("reads_fresh_after_set_target_through_call",
                   setsThenCopies("set_target_through_call")) +
            reader("reads_fresh_after_maybe_set_target", setsThenCopies("maybe_set_target")) +
            reader("reads_fresh_after_set_target_to_global",
                   setsThenCopies("set_target_to_global")) +
            reader("reads_fresh_after_copy_behind_set_target",
                   "  call void @sets_target_then_copies(ptr %holder, ptr %fresh, ptr %from)\n");
        const std::string declarations = "declare void @set_target(ptr, ptr, i1)\n"
                                         "declare void @set_target_through_call(ptr, ptr, i1)\n"
                                         "declare void @maybe_set_target(ptr, ptr, i1)\n"
                                         "declare void @set_target_to_global(ptr, ptr, i1)\n"
                                         "declare void @copies_through_holder(ptr, ptr)\n"
                                         "declare void @sets_target_then_copies(ptr, ptr, ptr)\n";
        const std::set<std::string> expected{"reads_fresh_after_maybe_set_target",
                                             "reads_fresh_after_set_target_to_global"};

        const auto sameModule = uninitializedReadsIn(header + callees + readers);
        report.expect(sameModule && *sameModule == expected,
                      "Pointer left in a slot: in one module, the copy after the call goes to the "
                      "va_list that the call left there");

        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> definitions =
            llvm::parseAssemblyString(header + callees, error, context);
        const std::unique_ptr<llvm::Module> uses =
            llvm::parseAssemblyString(header + declarations + readers, error, context);
        if (!definitions || !uses)
        {
            report.expect(false, "Pointer left in a slot: the IR of the two modules does not "
                                 "parse");
            return false;
        }
        const auto analyzeAll = [](const llvm::Function&) { return true; };
        const UninitializedSummaryIndex index = buildUninitializedSummaryIndex(
            *definitions, analyzeAll, static_cast<const UninitializedSummaryIndex*>(nullptr));
        std::set<std::string> acrossModules;
        for (const UninitializedLocalReadIssue& issue :
             analyzeUninitializedLocalReads(*uses, analyzeAll, &index))
        {
            acrossModules.insert(issue.funcName);
        }
        report.expect(acrossModules == expected,
                      "Pointer left in a slot: across modules, the copy after the call goes to "
                      "the va_list that the call left there");
        return report.failures == 0;
    }

    /// A function that stores a value through the pointer that a structure of its caller holds
    /// writes, for that caller, the bytes of the stored value where the pointer points when it
    /// is called, also at a constant offset past it: the variable that the caller stored there
    /// has them, the other bytes of the variable do not, and after a call that stores another
    /// pointer in the structure, the variable stored there before does not either. In one
    /// module and in another one given its summaries.
    bool testUninitializedStoreThroughHeldPointerWritesForTheCaller(TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const std::string header = "target datalayout = \"e-m:o-i64:64-i128:128-n32:64-S128\"\n"
                                   "target triple = \"arm64-apple-macosx15.0.0\"\n";
        const std::string callees = R"IR(
define void @fills_target(ptr %holder) {
  %target = load ptr, ptr %holder
  store i32 1, ptr %target
  ret void
}

define void @fills_second(ptr %holder) {
  %target = load ptr, ptr %holder
  %second = getelementptr inbounds i8, ptr %target, i64 4
  store i32 1, ptr %second
  ret void
}

define void @set_target(ptr %holder, ptr %fresh) {
  store ptr %fresh, ptr %holder
  ret void
}
)IR";
        // Each reader stores %untouched in the structure, makes the calls of @calls, and reads
        // the four bytes at @readOffset in %@read; %fresh is given a value first unless it is
        // the one read.
        const auto reader = [](const std::string& name, const std::string& calls,
                               const std::string& read, int readOffset)
        {
            const std::string given =
                read == "fresh" ? "  store i64 0, ptr %untouched\n" : "  store i64 0, ptr %fresh\n";
            return "define i32 @" + name +
                   "() {\n"
                   "  %untouched = alloca [2 x i32]\n  %fresh = alloca [2 x i32]\n"
                   "  %holder = alloca ptr\n" +
                   given + "  store ptr %untouched, ptr %holder\n" + calls +
                   "  %at = getelementptr inbounds i8, ptr %" + read + ", i64 " +
                   std::to_string(readOffset) +
                   "\n  %value = load i32, ptr %at\n  ret i32 %value\n}\n";
        };
        const std::string retarget = "  call void @set_target(ptr %holder, ptr %fresh)\n";
        const std::string readers =
            reader("reads_filled", "  call void @fills_target(ptr %holder)\n", "untouched", 0) +
            reader("reads_past_filled", "  call void @fills_target(ptr %holder)\n", "untouched",
                   4) +
            reader("reads_second_filled", "  call void @fills_second(ptr %holder)\n", "untouched",
                   4) +
            reader("reads_old_after_retarget",
                   retarget + "  call void @fills_target(ptr %holder)\n", "untouched", 0) +
            reader("reads_new_after_retarget",
                   retarget + "  call void @fills_target(ptr %holder)\n", "fresh", 0);
        const std::string declarations = "declare void @fills_target(ptr)\n"
                                         "declare void @fills_second(ptr)\n"
                                         "declare void @set_target(ptr, ptr)\n";
        const std::set<std::string> expected{"reads_past_filled", "reads_old_after_retarget"};

        const auto sameModule = uninitializedReadsIn(header + callees + readers);
        report.expect(sameModule && *sameModule == expected,
                      "Store through a held pointer: in one module, the caller's variable has the "
                      "stored bytes");

        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> definitions =
            llvm::parseAssemblyString(header + callees, error, context);
        const std::unique_ptr<llvm::Module> uses =
            llvm::parseAssemblyString(header + declarations + readers, error, context);
        if (!definitions || !uses)
        {
            report.expect(false, "Store through a held pointer: the IR of the two modules does "
                                 "not parse");
            return false;
        }
        const auto analyzeAll = [](const llvm::Function&) { return true; };
        const UninitializedSummaryIndex index = buildUninitializedSummaryIndex(
            *definitions, analyzeAll, static_cast<const UninitializedSummaryIndex*>(nullptr));
        std::set<std::string> acrossModules;
        for (const UninitializedLocalReadIssue& issue :
             analyzeUninitializedLocalReads(*uses, analyzeAll, &index))
        {
            acrossModules.insert(issue.funcName);
        }
        report.expect(acrossModules == expected,
                      "Store through a held pointer: across modules, the caller's variable has "
                      "the stored bytes");
        return report.failures == 0;
    }

    /// A read written once in the source may be several loads at one place: va_arg on x86_64
    /// Linux loads the offset of the next register, then the register save area or the area of
    /// the arguments on the stack. A va_list that nothing started is reported once there, not
    /// once per load. Two reads at two places, two variables read at one place, and two reads at
    /// the same line and column of two headers or of two inlined calls are each reported.
    bool testUninitializedReadIsReportedOncePerPlace(TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> module = llvm::parseAssemblyString(R"IR(
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.__va_list_tag = type { i32, i32, ptr, ptr }

define i32 @reads_never_started() !dbg !4 {
entry:
  %list = alloca [1 x %struct.__va_list_tag], align 16
  %tag = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %list, i64 0, i64 0
  %gp_offset_p = getelementptr inbounds %struct.__va_list_tag, ptr %tag, i32 0, i32 0
  %gp_offset = load i32, ptr %gp_offset_p, align 16, !dbg !7
  %fits_in_gp = icmp ule i32 %gp_offset, 40
  br i1 %fits_in_gp, label %in_reg, label %in_mem

in_reg:
  %reg_save_area_p = getelementptr inbounds %struct.__va_list_tag, ptr %tag, i32 0, i32 3
  %reg_save_area = load ptr, ptr %reg_save_area_p, align 16, !dbg !7
  %in_reg_address = getelementptr i8, ptr %reg_save_area, i32 %gp_offset
  br label %end

in_mem:
  %overflow_arg_area_p = getelementptr inbounds %struct.__va_list_tag, ptr %tag, i32 0, i32 2
  %overflow_arg_area = load ptr, ptr %overflow_arg_area_p, align 8, !dbg !7
  br label %end

end:
  %address = phi ptr [ %in_reg_address, %in_reg ], [ %overflow_arg_area, %in_mem ]
  %value = load i32, ptr %address, align 4
  ret i32 %value
}

define i32 @reads_at_two_places() !dbg !8 {
  %count = alloca i32
  %first = load i32, ptr %count, !dbg !9
  %second = load i32, ptr %count, !dbg !10
  %sum = add i32 %first, %second
  ret i32 %sum
}

define i32 @reads_two_variables_at_one_place() !dbg !11 {
  %left = alloca i32
  %right = alloca i32
  %first = load i32, ptr %left, !dbg !12
  %second = load i32, ptr %right, !dbg !12
  %sum = add i32 %first, %second
  ret i32 %sum
}

define i32 @reads_in_two_headers(i32 %choice) !dbg !13 {
entry:
  %value = alloca i32
  %is_left = icmp eq i32 %choice, 0
  br i1 %is_left, label %left, label %right

left:
  %from_left = load i32, ptr %value, !dbg !16
  ret i32 %from_left

right:
  %from_right = load i32, ptr %value, !dbg !19
  ret i32 %from_right
}

define i32 @reads_in_two_inlined_calls() !dbg !20 {
  %count = alloca i32
  %first = load i32, ptr %count, !dbg !23
  %second = load i32, ptr %count, !dbg !25
  %sum = add i32 %first, %second
  ret i32 %sum
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}
!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "places.c", directory: "/")
!2 = !{i32 7, !"Dwarf Version", i32 5}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = distinct !DISubprogram(name: "reads_never_started", scope: !1, file: !1, line: 1, type: !5, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0)
!5 = !DISubroutineType(types: !6)
!6 = !{}
!7 = !DILocation(line: 4, column: 12, scope: !4)
!8 = distinct !DISubprogram(name: "reads_at_two_places", scope: !1, file: !1, line: 7, type: !5, scopeLine: 7, spFlags: DISPFlagDefinition, unit: !0)
!9 = !DILocation(line: 10, column: 12, scope: !8)
!10 = !DILocation(line: 11, column: 12, scope: !8)
!11 = distinct !DISubprogram(name: "reads_two_variables_at_one_place", scope: !1, file: !1, line: 14, type: !5, scopeLine: 14, spFlags: DISPFlagDefinition, unit: !0)
!12 = !DILocation(line: 17, column: 12, scope: !11)
!13 = distinct !DISubprogram(name: "reads_in_two_headers", scope: !1, file: !1, line: 20, type: !5, scopeLine: 20, spFlags: DISPFlagDefinition, unit: !0)
!14 = !DIFile(filename: "left.h", directory: "/")
!15 = !DILexicalBlockFile(scope: !13, file: !14, discriminator: 0)
!16 = !DILocation(line: 1, column: 25, scope: !15)
!17 = !DIFile(filename: "right.h", directory: "/")
!18 = !DILexicalBlockFile(scope: !13, file: !17, discriminator: 0)
!19 = !DILocation(line: 1, column: 25, scope: !18)
!20 = distinct !DISubprogram(name: "reads_in_two_inlined_calls", scope: !1, file: !1, line: 30, type: !5, scopeLine: 30, spFlags: DISPFlagDefinition, unit: !0)
!21 = distinct !DISubprogram(name: "get", scope: !1, file: !1, line: 26, type: !5, scopeLine: 26, spFlags: DISPFlagDefinition, unit: !0)
!22 = !DILocation(line: 32, column: 12, scope: !20)
!23 = !DILocation(line: 27, column: 12, scope: !21, inlinedAt: !22)
!24 = !DILocation(line: 32, column: 25, scope: !20)
!25 = !DILocation(line: 27, column: 12, scope: !21, inlinedAt: !24)
)IR",
                                                                               error, context);
        if (!module)
        {
            report.expect(false, "Reads once per place: the IR does not parse");
            return false;
        }
        std::map<std::string, std::vector<std::string>> reported;
        for (const UninitializedLocalReadIssue& issue : analyzeUninitializedLocalReads(
                 *module, [](const llvm::Function&) { return true; }, nullptr))
        {
            reported[issue.funcName].push_back(issue.varName);
        }
        for (auto& entry : reported)
            std::sort(entry.second.begin(), entry.second.end());
        const std::map<std::string, std::vector<std::string>> expected{
            {"reads_never_started", {"list"}},
            {"reads_at_two_places", {"count", "count"}},
            {"reads_two_variables_at_one_place", {"left", "right"}},
            {"reads_in_two_headers", {"value", "value"}},
            {"reads_in_two_inlined_calls", {"count", "count"}},
        };
        report.expect(reported == expected,
                      "Reads once per place: the loads of one va_arg give one report; two places, "
                      "two variables, two headers or two inlined calls give two");
        return report.failures == 0;
    }

    bool testUninitializedSummaryKeysAreLinkerSymbols(const std::filesystem::path& repoRoot,
                                                      TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        if (!loadModuleFromSource(repoRoot / "test/unit/uninit_fixpoint_budget_input.c", config,
                                  loaded, loadError))
        {
            report.expect(false, "UninitSummaryKeys setup: failed to load module: " + loadError);
            return false;
        }
        const UninitializedSummaryIndex index = buildUninitializedSummaryIndex(
            *loaded.module, [](const llvm::Function&) { return true; },
            static_cast<const UninitializedSummaryIndex*>(nullptr));
        const std::string key = linkerSymbolName(*loaded.module->getFunction("fill"));
        report.expect(index.functions.count(key) == 1,
                      "UninitSummaryKeys: the summary of fill is keyed by its linker symbol");
        return report.failures == 0;
    }

    // Three modules (#157): A is built with a one-iteration limit, at which none of its analyses
    // converges; B and C with the normal budget, B with the index of A, C with those of A and B.
    bool testUninitializedIncompleteSummaries(const std::filesystem::path& repoRoot,
                                              TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const ctrace::stack::AnalysisConfig config;
        LoadedModule a;
        LoadedModule b;
        LoadedModule c;
        std::string loadError;
        const std::pair<LoadedModule*, const char*> inputs[] = {{&a, "a"}, {&b, "b"}, {&c, "c"}};
        for (const auto& [module, file] : inputs)
        {
            const std::filesystem::path source =
                repoRoot / "test/unit" / (std::string("uninit_incomplete_") + file + ".c");
            if (!loadModuleFromSource(source, config, *module, loadError))
            {
                report.expect(false, "UninitIncomplete setup: failed to load module: " + loadError);
                return false;
            }
        }

        auto analyzeAll = [](const llvm::Function&) { return true; };
        // Looked up by linker symbol, which is portable: "f" on Linux, "_f" on macOS.
        const auto entry = [](const UninitializedSummaryIndex& index, const llvm::Module& module,
                              const char* name) -> const UninitializedSummaryFunction*
        {
            const auto it = index.functions.find(linkerSymbolName(*module.getFunction(name)));
            return it == index.functions.end() ? nullptr : &it->second;
        };
        const auto reads = [](const std::vector<UninitializedLocalReadIssue>& issues)
        {
            std::set<std::string> names;
            for (const UninitializedLocalReadIssue& issue : issues)
                if (issue.kind == UninitializedLocalIssueKind::ReadBeforeDefiniteInit)
                    names.insert(issue.funcName);
            return names;
        };

        const UninitializedSummaryIndex indexA = buildUninitializedSummaryIndex(
            *a.module, analyzeAll, static_cast<const UninitializedSummaryIndex*>(nullptr),
            /*fixpointIterationLimit=*/1);
        for (const char* name : {"f", "fi"})
        {
            const UninitializedSummaryFunction* summary = entry(indexA, *a.module, name);
            report.expect(summary && !summary->complete,
                          std::string("UninitIncomplete: ") + name + " is exported, incomplete");
        }

        const UninitializedSummaryIndex indexB =
            buildUninitializedSummaryIndex(*b.module, analyzeAll, &indexA);
        for (const char* name : {"gv", "gv2"})
        {
            const UninitializedSummaryFunction* summary = entry(indexB, *b.module, name);
            report.expect(summary && !summary->complete,
                          std::string("UninitIncomplete: ") + name +
                              " is incomplete through an intermediate function");
        }
        const UninitializedSummaryFunction* h = entry(indexB, *b.module, "h");
        report.expect(h && h->complete, "UninitIncomplete: h is complete, its empty summary kept");

        const std::set<std::string> readsB =
            reads(analyzeUninitializedLocalReads(*b.module, analyzeAll, &indexA));
        report.expect(readsB ==
                          reads(analyzeUninitializedLocalReads(*b.module, analyzeAll, nullptr)),
                      "UninitIncomplete: B reports as if no summary were imported");
        report.expect(readsB.count("use_fi") == 1 && readsB.count("use_f") == 0,
                      "UninitIncomplete: int fi() keeps the report of an unknown declaration");

        UninitializedSummaryIndex indexAB = indexA;
        (void)mergeUninitializedSummaryIndex(indexAB, indexB);
        const std::set<std::string> readsC =
            reads(analyzeUninitializedLocalReads(*c.module, analyzeAll, &indexAB));
        report.expect(readsC ==
                          reads(analyzeUninitializedLocalReads(*c.module, analyzeAll, nullptr)),
                      "UninitIncomplete: C reports as if no summary were imported");
        report.expect(readsC.count("use_gv2") == 0,
                      "UninitIncomplete: no caller reads the empty summary of gv2 as no write");
        return report.failures == 0;
    }

    // #168: in one file too, the summary of a dataflow stopped before its fixpoint is absent
    // for its effects (spec §4.1): a call to it reports what a call to a declaration reports.
    bool testUninitializedIncompleteSummariesInOneFile(const std::filesystem::path& repoRoot,
                                                       TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        const std::filesystem::path source = repoRoot / "test/unit/uninit_incomplete_same_file.c";
        if (!loadModuleFromSource(source, config, loaded, loadError))
        {
            report.expect(false,
                          "UninitIncompleteOneFile setup: failed to load module: " + loadError);
            return false;
        }

        auto analyzeAll = [](const llvm::Function&) { return true; };
        using Kind = UninitializedLocalIssueKind;
        // The issues of one function, as (kind, variable) pairs.
        const auto issuesOf =
            [](const std::vector<UninitializedLocalReadIssue>& issues, const char* func)
        {
            std::multiset<std::pair<Kind, std::string>> out;
            for (const UninitializedLocalReadIssue& issue : issues)
                if (issue.funcName == func)
                    out.emplace(issue.kind, issue.varName);
            return out;
        };
        const auto has = [](const std::multiset<std::pair<Kind, std::string>>& issues, Kind kind)
        {
            return std::any_of(issues.begin(), issues.end(),
                               [kind](const auto& issue) { return issue.first == kind; });
        };

        // Automatic budget: both callees converge, and their summaries are exact.
        const std::vector<UninitializedLocalReadIssue> converged =
            analyzeUninitializedLocalReads(*loaded.module, analyzeAll, nullptr);
        report.expect(issuesOf(converged, "write_then_read").empty(),
                      "UninitIncompleteOneFile: converged produce initializes x");
        report.expect(issuesOf(converged, "pass_to_reader")
                              .count({Kind::ReadBeforeDefiniteInitViaCall, "x"}) == 1,
                      "UninitIncompleteOneFile: converged consume reads x");

        // Budget of two iterations: the callees stop before their fixpoint, their callers do not.
        const std::vector<UninitializedLocalReadIssue> stopped =
            analyzeUninitializedLocalReads(*loaded.module, analyzeAll, nullptr,
                                           /*fixpointIterationLimit=*/2);
        report.expect(has(issuesOf(stopped, "produce"), Kind::AnalysisIncomplete) &&
                          has(issuesOf(stopped, "consume"), Kind::AnalysisIncomplete),
                      "UninitIncompleteOneFile: the budget stops produce and consume");
        report.expect(issuesOf(stopped, "write_then_read") ==
                          issuesOf(stopped, "write_then_read_decl"),
                      "UninitIncompleteOneFile: a call to stopped produce reports as a call to a "
                      "declaration");
        report.expect(issuesOf(stopped, "pass_to_reader") ==
                          issuesOf(stopped, "pass_to_reader_decl"),
                      "UninitIncompleteOneFile: a call to stopped consume reports as a call to a "
                      "declaration");

        // Looked up by linker symbol, which is portable: "f" on Linux, "_f" on macOS.
        const UninitializedSummaryIndex index = buildUninitializedSummaryIndex(
            *loaded.module, analyzeAll, static_cast<const UninitializedSummaryIndex*>(nullptr),
            /*fixpointIterationLimit=*/2);
        const auto complete = [&](const char* name) -> std::optional<bool>
        {
            const auto it =
                index.functions.find(linkerSymbolName(*loaded.module->getFunction(name)));
            if (it == index.functions.end())
                return std::nullopt;
            return static_cast<bool>(it->second.complete);
        };
        report.expect(complete("write_then_read") == false && complete("pass_to_reader") == false,
                      "UninitIncompleteOneFile: a caller of a stopped callee is incomplete");
        report.expect(complete("write_then_read_decl") == true &&
                          complete("pass_to_reader_decl") == true,
                      "UninitIncompleteOneFile: a caller of a declaration stays complete");
        return report.failures == 0;
    }

    // A cyclic group stopped at its iteration cap (#157): the driver must mark its summaries
    // incomplete, and must not when the group converges.
    bool testCrossTUDriverMarksUnconvergedCycles(TestReport& report)
    {
        using ctrace::stack::app::detail::CrossTUSummaryPlan;
        using ctrace::stack::app::detail::runCrossTUSummaryPass;

        struct Entry
        {
            int value = 0;
            bool complete = true;
        };
        struct Operations
        {
            using Index = std::map<std::string, Entry>;
            using External = int;
            bool converges = false;
            mutable int round = 0;
            int marked = 0;
            External prepareLevel(const Index&) const
            {
                return 0;
            }
            External prepareCycle(const Index&) const
            {
                return 0;
            }
            Index build(std::size_t module, const Index&, const External&) const
            {
                return {{module == 0 ? "a" : "b", {converges ? 1 : ++round, true}}};
            }
            bool tryCache(std::size_t, const External&, const Index&) const
            {
                return false;
            }
            void cache(std::size_t, const External&, const Index&) const {}
            static void merge(Index& into, const Index& from)
            {
                for (const auto& [name, value] : from)
                {
                    auto [it, inserted] = into.emplace(name, value);
                    if (!inserted)
                        it->second = {value.value, it->second.complete && value.complete};
                }
            }
            static bool equals(const Index& lhs, const Index& rhs)
            {
                return lhs.size() == rhs.size() &&
                       std::equal(lhs.begin(), lhs.end(), rhs.begin(),
                                  [](const auto& x, const auto& y)
                                  {
                                      return x.first == y.first &&
                                             x.second.value == y.second.value &&
                                             x.second.complete == y.second.complete;
                                  });
            }
            static std::unordered_set<std::string> changedNames(const Index&, const Index& next)
            {
                std::unordered_set<std::string> names;
                for (const auto& item : next)
                    names.insert(item.first);
                return names;
            }
            void markIncomplete(Index& index)
            {
                ++marked;
                for (auto& item : index)
                    item.second.complete = false;
            }
            void reportIteration(std::size_t, unsigned, bool, std::size_t) const {}
            void reportLimit(std::size_t, unsigned) const {}
            void reportLevel(std::size_t, const CrossTUSummaryPlan::Level&, std::int64_t) const {}
        };

        // Two modules that call each other: one cyclic group.
        const std::vector<std::unordered_set<std::string>> callees = {{"b"}, {"a"}};
        const std::unordered_map<std::string, std::vector<std::size_t>> definitions = {{"a", {0}},
                                                                                       {"b", {1}}};
        const CrossTUSummaryPlan plan(callees, definitions);
        const auto serial = [](const std::vector<std::size_t>& modules, const auto& build)
        {
            for (std::size_t module : modules)
                build(module);
        };
        for (const bool converges : {false, true})
        {
            Operations operations;
            operations.converges = converges;
            Operations::Index global;
            std::vector<Operations::Index> moduleSummaries(2);
            (void)runCrossTUSummaryPass(plan, global, moduleSummaries, operations, serial);
            const bool both = global.size() == 2;
            if (converges)
                report.expect(operations.marked == 0 && both && global.at("a").complete &&
                                  global.at("b").complete,
                              "CrossTUDriver: a converged cycle keeps its summaries complete");
            else
                report.expect(operations.marked == 2 && both && !global.at("a").complete &&
                                  !global.at("b").complete,
                              "CrossTUDriver: a cycle stopped at its cap marks its summaries "
                              "incomplete");
        }
        return report.failures == 0;
    }

    bool testProgramPointRanges(const std::filesystem::path& repoRoot, TestReport& report)
    {
        using namespace ctrace::stack::analysis;

        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        const std::filesystem::path source = repoRoot / "test/unit/int_range_point_input.c";
        if (!loadModuleFromSource(source, config, loaded, loadError))
        {
            report.expect(false, "ProgramPointRanges setup: failed to load module: " + loadError);
            return false;
        }

        // The array accesses are the GEPs; the index key is the slot the index was loaded
        // from (-O0 keeps `i` in an alloca and reloads it before every use).
        struct Access
        {
            const llvm::Instruction* inst = nullptr;
            const llvm::Value* key = nullptr;
        };
        const auto accessesOf = [&](const char* name) -> std::vector<Access>
        {
            std::vector<Access> out;
            llvm::Function* fn = loaded.module->getFunction(name);
            if (!fn)
                return out;
            for (llvm::BasicBlock& block : *fn)
            {
                for (llvm::Instruction& instruction : block)
                {
                    const auto* gep = llvm::dyn_cast<llvm::GetElementPtrInst>(&instruction);
                    if (!gep || gep->getNumIndices() == 0)
                        continue;
                    const llvm::Value* index = gep->getOperand(gep->getNumOperands() - 1);
                    if (const auto* cast = llvm::dyn_cast<llvm::CastInst>(index))
                        index = cast->getOperand(0);
                    const auto* load = llvm::dyn_cast<llvm::LoadInst>(index);
                    if (!load)
                        continue;
                    out.push_back({gep, load->getPointerOperand()});
                }
            }
            return out;
        };

        {
            llvm::Function* fn = loaded.module->getFunction("early_return_guard");
            const std::vector<Access> accesses = accessesOf("early_return_guard");
            report.expect(fn != nullptr && accesses.size() == 1,
                          "ProgramPointRanges: early_return_guard has one array access");
            if (fn && accesses.size() == 1)
            {
                const FunctionFacts facts(*fn);
                const ProgramPointRanges ranges(*fn, facts);
                const std::optional<IntRange> r = ranges.at(accesses[0].key, *accesses[0].inst);
                report.expect(r && r->hasUpper && r->upper == 199,
                              "ProgramPointRanges: false edge of `i >= 200` gives i <= 199");
                report.expect(!(r && r->hasLower && r->lower >= 200),
                              "ProgramPointRanges: true edge of `i >= 200` does not leak past "
                              "the return");
            }
        }

        {
            llvm::Function* fn = loaded.module->getFunction("else_branch");
            const std::vector<Access> accesses = accessesOf("else_branch");
            report.expect(fn != nullptr && accesses.size() == 2,
                          "ProgramPointRanges: else_branch has two array accesses");
            if (fn && accesses.size() == 2)
            {
                const FunctionFacts facts(*fn);
                const ProgramPointRanges ranges(*fn, facts);
                const std::optional<IntRange> thenRange =
                    ranges.at(accesses[0].key, *accesses[0].inst);
                const std::optional<IntRange> elseRange =
                    ranges.at(accesses[1].key, *accesses[1].inst);
                report.expect(thenRange && thenRange->hasUpper && thenRange->upper == 9,
                              "ProgramPointRanges: then-block of `i <= 9` knows i <= 9");
                report.expect(elseRange && elseRange->hasLower && elseRange->lower == 10,
                              "ProgramPointRanges: else-block of `i <= 9` knows i >= 10");
                report.expect(!(elseRange && elseRange->hasUpper),
                              "ProgramPointRanges: then-constraint does not leak into the else");
            }
        }

        {
            llvm::Function* fn = loaded.module->getFunction("merge_after_guard");
            const std::vector<Access> accesses = accessesOf("merge_after_guard");
            report.expect(fn != nullptr && accesses.size() == 1,
                          "ProgramPointRanges: merge_after_guard has one array access");
            if (fn && accesses.size() == 1)
            {
                const FunctionFacts facts(*fn);
                const ProgramPointRanges ranges(*fn, facts);
                const std::optional<IntRange> r = ranges.at(accesses[0].key, *accesses[0].inst);
                report.expect(!(r && (r->hasUpper || r->hasLower)),
                              "ProgramPointRanges: a non-dominating guard bounds nothing at the "
                              "merge");

                // The whole-map view used by the SMT encoder agrees with the point query.
                const std::map<const llvm::Value*, IntRange> snapshot =
                    ranges.at(*accesses[0].inst);
                report.expect(snapshot.count(accesses[0].key) == 0,
                              "ProgramPointRanges: snapshot at the merge carries no bound for i");
            }
        }

        {
            llvm::Function* fn = loaded.module->getFunction("reused_loop_variable");
            const std::vector<Access> accesses = accessesOf("reused_loop_variable");
            // a[i] in loop 1, b[i] and a[i] in loop 2, b[3] is a constant index (no load).
            report.expect(fn != nullptr && accesses.size() == 3,
                          "ProgramPointRanges: reused_loop_variable has three indexed accesses");
            if (fn && accesses.size() == 3)
            {
                const FunctionFacts facts(*fn);
                const ProgramPointRanges ranges(*fn, facts);
                const std::optional<IntRange> first = ranges.at(accesses[0].key, *accesses[0].inst);
                const std::optional<IntRange> second =
                    ranges.at(accesses[1].key, *accesses[1].inst);
                report.expect(first && first->hasUpper && first->upper == 16,
                              "ProgramPointRanges: a loop guard bounds its own body despite the "
                              "increment");
                report.expect(second && second->hasUpper && second->upper == 15,
                              "ProgramPointRanges: the second loop's guard bounds its body");
                report.expect(!(second && second->hasLower && second->lower >= 17),
                              "ProgramPointRanges: the first loop's exit edge is killed by the "
                              "rewrite of the slot");
            }
        }

        return report.failures == 0;
    }
    bool testResourceModelConditions(TestReport& report)
    {
        using namespace ctrace::stack::analysis;

        const auto parseText = [](const std::string& text, ResourceModel& model, std::string& error)
        {
            char path[] = "/tmp/ctrace-model-XXXXXX";
            const int fd = mkstemp(path);
            if (fd < 0)
                return false;
            (void)write(fd, text.data(), text.size());
            close(fd);
            const bool ok = parseResourceModel(path, model, error);
            unlink(path);
            return ok;
        };

        ResourceModel model;
        std::string error;
        const bool ok = parseText("acquire_out f 0 K if_ret==0\n"
                                  "acquire_ret g K if_ret!=null\n"
                                  "release_arg h 0 K\n"
                                  "release_arg i 1 K if_ret>=0\n",
                                  model, error);
        report.expect(ok && model.rules.size() == 4,
                      "ResourceModel: qualified and unqualified rules parse: " + error);
        if (ok && model.rules.size() == 4)
        {
            report.expect(model.rules[0].condition == RuleCondition::RetEqZero,
                          "ResourceModel: if_ret==0");
            report.expect(model.rules[1].condition == RuleCondition::RetNeNull,
                          "ResourceModel: if_ret!=null");
            report.expect(model.rules[2].condition == RuleCondition::Always,
                          "ResourceModel: no qualifier means Always");
            report.expect(model.rules[3].condition == RuleCondition::RetGeZero &&
                              model.rules[3].argIndex == 1,
                          "ResourceModel: if_ret>=0 keeps the argument index");
        }

        ResourceModel bad;
        std::string badError;
        const bool badOk = parseText("acquire_out f 0 K if_ret=0\n", bad, badError);
        report.expect(!badOk && badError.find("line 1") != std::string::npos,
                      "ResourceModel: an unknown qualifier is an error naming the line");
        return report.failures == 0;
    }
    // Pins which names a rule's pattern is compared with: the mangled name, the
    // demangled name and the demangled name up to its first '(', exactly or as a glob.
    bool testResourceRuleMatchesFunction(TestReport& report)
    {
        using namespace ctrace::stack::analysis;

        struct Case
        {
            const char* pattern;
            const char* function;
            bool expected;
        };
        // _ZN2ns6Handle4openEPKc  -> ns::Handle::open(char const*)
        // _ZN2ns6Handle5closeEv   -> ns::Handle::close()
        // _Z11acquire_bufPPv      -> acquire_buf(void**)
        // fopen, _Zbogus          -> left unchanged by the demangler
        // f                       -> float (the demangler reads it as a type)
        const Case cases[] = {
            // A C name the demangler leaves unchanged.
            {"fopen", "fopen", true},
            {"fope", "fopen", false},
            {"FOPEN", "fopen", false},
            {"fop*", "fopen", true},
            {"f?pen", "fopen", true},
            {"*open", "fopen", true},
            {"fopen*", "fopen", true},
            {"?open", "fopen", true},
            {"??open", "fopen", false},
            {"_Zbogus", "_Zbogus", true},
            {"_Zbog*", "_Zbogus", true},
            // Exact patterns against each of the three names.
            {"_ZN2ns6Handle4openEPKc", "_ZN2ns6Handle4openEPKc", true},
            {"ns::Handle::open(char const*)", "_ZN2ns6Handle4openEPKc", true},
            {"ns::Handle::open", "_ZN2ns6Handle4openEPKc", true},
            {"ns::Handle::open", "_ZN2ns6Handle5closeEv", false},
            {"open", "_ZN2ns6Handle4openEPKc", false},
            {"Handle::open", "_ZN2ns6Handle4openEPKc", false},
            {"ns::Handle::open(", "_ZN2ns6Handle4openEPKc", false},
            {"acquire_buf", "_Z11acquire_bufPPv", true},
            {"acquire_buf(void**)", "_Z11acquire_bufPPv", true},
            {"ns::Handle::close()", "_ZN2ns6Handle5closeEv", true},
            {"float", "f", true},
            {"f", "f", true},
            // Globs against each of the three names.
            {"_ZN2ns*", "_ZN2ns6Handle4openEPKc", true},
            {"*4openEPKc", "_ZN2ns6Handle4openEPKc", true},
            {"ns::Handle::*", "_ZN2ns6Handle4openEPKc", true},
            {"ns::Handle::*", "_ZN2ns6Handle5closeEv", true},
            {"*(char const*)", "_ZN2ns6Handle4openEPKc", true},
            {"*(char const*)", "_ZN2ns6Handle5closeEv", false},
            {"ns::*::open", "_ZN2ns6Handle4openEPKc", true},
            {"ns::*::open", "_ZN2ns6Handle5closeEv", false},
            {"*open", "_ZN2ns6Handle4openEPKc", true},
            {"*::clos?", "_ZN2ns6Handle5closeEv", true},
            {"acquire_*", "_Z11acquire_bufPPv", true},
            {"release_*", "_Z11acquire_bufPPv", false},
            {"flo*", "f", true},
            // '[' selects glob matching but is compared literally.
            {"a[b", "a[b", true},
            {"a[b", "ab", false},
            {"a[b*", "a[bc", true},
        };

        const auto check = [&](const char* round)
        {
            llvm::LLVMContext context;
            llvm::Module module("rule-match", context);
            llvm::FunctionType* type =
                llvm::FunctionType::get(llvm::Type::getVoidTy(context), false);
            for (const Case& c : cases)
            {
                llvm::Function* callee = module.getFunction(c.function);
                if (callee == nullptr)
                {
                    callee = llvm::Function::Create(type, llvm::Function::ExternalLinkage,
                                                    c.function, &module);
                }
                ResourceRule rule;
                rule.functionPattern = c.pattern;
                report.expect(ruleMatchesFunction(rule, *callee) == c.expected,
                              std::string("ResourceModel: ") + round + " pattern '" + c.pattern +
                                  (c.expected ? "' matches '" : "' does not match '") + c.function +
                                  "'");
            }
        };
        // Twice, each time in a fresh module: results do not depend on what was matched
        // before nor on which llvm::Function carries the name.
        check("first round,");
        check("second round,");
        return report.failures == 0;
    }
    bool testOwnershipFactCollector(const std::filesystem::path& repoRoot, TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        using namespace ctrace::stack::analysis::ownership;
        using Kind = Event::Kind;

        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        const std::filesystem::path source = repoRoot / "test/unit/ownership_collector_input.c";
        if (!loadModuleFromSource(source, config, loaded, loadError))
        {
            report.expect(false, "OwnershipCollector setup: failed to load module: " + loadError);
            return false;
        }
        ResourceModel model;
        std::string modelError;
        if (!parseResourceModel((repoRoot / "test/unit/ownership_collector_model.txt").string(),
                                model, modelError))
        {
            report.expect(false, "OwnershipCollector setup: model: " + modelError);
            return false;
        }
        const SummaryLookup noSummaries{[](const llvm::Function&) { return nullptr; }};

        // Kinds of all block events in block order, then edge events, as a flat list.
        const auto kindsOf = [&](const char* name, std::vector<Kind>& blockKinds,
                                 std::vector<Kind>& edgeKinds) -> bool
        {
            llvm::Function* fn = loaded.module->getFunction(name);
            if (!fn)
                return false;
            const CollectedFunction c =
                collectOwnershipFacts(*fn, model, noSummaries, loaded.module->getDataLayout());
            for (const Block& b : c.facts.blocks)
                for (const Event& e : b.events)
                    blockKinds.push_back(e.kind);
            for (const Edge& e : c.facts.edges)
                for (const Event& ev : e.events)
                {
                    blockKinds.push_back(ev.kind);
                    edgeKinds.push_back(ev.kind);
                }
            return true;
        };
        const auto count = [](const std::vector<Kind>& v, Kind k)
        { return std::count(v.begin(), v.end(), k); };

        {
            std::vector<Kind> blocks, edges;
            report.expect(kindsOf("early_return", blocks, edges),
                          "OwnershipCollector: early_return collected");
            report.expect(count(blocks, Kind::Acquire) == 1 && count(blocks, Kind::Release) == 1,
                          "OwnershipCollector: early_return has one acquire and one release");
            report.expect(count(blocks, Kind::Exit) == 2 && count(blocks, Kind::Return) == 0,
                          "OwnershipCollector: the merged int ret is split into one exit per "
                          "incoming path, with no handle return");
            report.expect(
                count(blocks, Kind::UnknownCall) == 0 && count(blocks, Kind::AddressEscape) == 0,
                "OwnershipCollector: check() without pointer args is not an unknown call");
        }
        {
            std::vector<Kind> blocks, edges;
            report.expect(kindsOf("alias_keep", blocks, edges),
                          "OwnershipCollector: alias_keep collected");
            report.expect(count(blocks, Kind::Acquire) == 2 && count(blocks, Kind::Release) == 2,
                          "OwnershipCollector: alias_keep has two acquires and two releases");
            report.expect(count(blocks, Kind::Copy) >= 1,
                          "OwnershipCollector: saved = h is a copy between locations");
        }
        {
            llvm::Function* fn = loaded.module->getFunction("select_return");
            report.expect(fn != nullptr, "OwnershipCollector: select_return exists");
            if (fn)
            {
                const CollectedFunction c =
                    collectOwnershipFacts(*fn, model, noSummaries, loaded.module->getDataLayout());
                // `c ? h : 0` is a phi at -O0: one incoming edge copies h, the other
                // writes null; both target the phi's location so the join keeps both.
                std::optional<LocationId> copyDst;
                std::optional<LocationId> nullDst;
                for (const Edge& e : c.facts.edges)
                    for (const Event& ev : e.events)
                    {
                        if (ev.kind == Event::Kind::Copy)
                            copyDst = ev.dst;
                        if (ev.kind == Event::Kind::Overwrite && !ev.unknownValue)
                            nullDst = ev.dst;
                    }
                report.expect(copyDst && nullDst && *copyDst == *nullDst,
                              "OwnershipCollector: phi keeps both alternatives on its edges");
                report.expect(c.facts.siteCount == 1 && c.siteInstructions.size() == 1,
                              "OwnershipCollector: acquire_ret is one acquisition site");
            }
        }
        {
            std::vector<Kind> blocks, edges;
            report.expect(kindsOf("unknown_call", blocks, edges),
                          "OwnershipCollector: unknown_call collected");
            report.expect(count(blocks, Kind::UnknownCall) == 1,
                          "OwnershipCollector: passing a handle to an unmodelled callee");
            report.expect(count(blocks, Kind::AddressEscape) == 1,
                          "OwnershipCollector: passing &h to an unmodelled callee");
        }
        // The Use events of a function, by the name of the slot each one is read from.
        const auto usesOf = [&](const char* name, const SummaryLookup& summaries)
        {
            std::vector<std::string> names;
            llvm::Function* fn = loaded.module->getFunction(name);
            if (!fn)
                return names;
            const CollectedFunction c =
                collectOwnershipFacts(*fn, model, summaries, loaded.module->getDataLayout());
            const auto add = [&](const Event& e)
            {
                if (e.kind == Kind::Use)
                    names.push_back(c.locationIsSlot[e.dst] ? c.locationNames[e.dst]
                                                            : std::string("<value>"));
            };
            for (const Block& b : c.facts.blocks)
                for (const Event& e : b.events)
                    add(e);
            for (const Edge& edge : c.facts.edges)
                for (const Event& e : edge.events)
                    add(e);
            return names;
        };
        report.expect(usesOf("use_kinds", noSummaries) == std::vector<std::string>{"p", "q", "p"},
                      "OwnershipCollector: a store through the pointer, a memset and an external "
                      "callee are uses; a copy, a comparison, the released argument and a "
                      "reassignment are not");
        report.expect(usesOf("use_return", noSummaries) == std::vector<std::string>{"<value>"},
                      "OwnershipCollector: returning the pointer is a use, named by its resource");

        // A call to a defined function is a use of the arguments its summary uses; without a
        // summary, or through a pointer, the callee is unknown and the call is a use.
        FunctionOwnershipSummary usesFirst;
        usesFirst.usedArgs = {0};
        FunctionOwnershipSummary keepsOnly;
        const SummaryLookup bodies{[&](const llvm::Function& fn) -> const FunctionOwnershipSummary*
                                   {
                                       if (fn.getName() == "callee_uses")
                                           return &usesFirst;
                                       if (fn.getName() == "callee_keeps")
                                           return &keepsOnly;
                                       return nullptr;
                                   }};
        report.expect(usesOf("use_callees", bodies) == std::vector<std::string>{"p", "p"},
                      "OwnershipCollector: a defined callee that uses the argument and an "
                      "indirect call are uses; a callee that only keeps the pointer is not");
        report.expect(usesOf("use_callees", noSummaries) == std::vector<std::string>{"p", "p", "p"},
                      "OwnershipCollector: a defined callee without a summary is a use");
        keepsOnly.incomplete = true;
        report.expect(usesOf("use_callees", bodies) == std::vector<std::string>{"p", "p", "p"},
                      "OwnershipCollector: a defined callee with an incomplete summary is a use");
        const auto usedArgsOf = [&](const char* name)
        {
            const llvm::Function* fn = loaded.module->getFunction(name);
            if (!fn)
                return std::vector<unsigned>{99};
            return computeSummary(collectOwnershipFacts(*fn, model, noSummaries,
                                                        loaded.module->getDataLayout())
                                      .facts)
                .usedArgs;
        };
        report.expect(usedArgsOf("callee_uses") == std::vector<unsigned>{0},
                      "OwnershipSummary: a store through the parameter uses it");
        report.expect(usedArgsOf("callee_keeps").empty(),
                      "OwnershipSummary: storing the parameter somewhere does not use it");
        if (const llvm::Function* fn = loaded.module->getFunction("callee_forwards"))
        {
            const FunctionOwnershipSummary forwards = computeSummary(
                collectOwnershipFacts(*fn, model, noSummaries, loaded.module->getDataLayout())
                    .facts);
            const SummaryLookup forwarding{
                [&](const llvm::Function& callee) -> const FunctionOwnershipSummary*
                { return callee.getName() == "callee_forwards" ? &forwards : nullptr; }};
            report.expect(usesOf("use_wrapped", forwarding) == std::vector<std::string>{"p"},
                          "OwnershipCollector: an argument a callee hands to unknown code is a "
                          "use, though that callee may release it");
        }
        else
        {
            report.expect(false, "OwnershipCollector: callee_forwards collected");
        }

        // p = p + 1 keeps the resource in p: releasing p then releases it.
        if (const llvm::Function* fn = loaded.module->getFunction("offset_reassign"))
        {
            const CollectedFunction c =
                collectOwnershipFacts(*fn, model, noSummaries, loaded.module->getDataLayout());
            const OwnershipResult res = solve(
                c.facts, AbstractState::entry(2u * c.facts.siteCount, c.facts.locations.size()));
            report.expect(
                res.exits.size() == 1 &&
                    res.exits[0].state.resources[newInstanceOf(0)].isOnly(OwnState::Released),
                "OwnershipCollector: an address computed from the handle carries its "
                "resource");
        }
        else
        {
            report.expect(false, "OwnershipCollector: offset_reassign collected");
        }

        // Releasing an argument does not hide a use of it in the same callee.
        const auto summaryOf = [&](const char* name)
        {
            const llvm::Function* fn = loaded.module->getFunction(name);
            return fn ? computeSummary(collectOwnershipFacts(*fn, model, noSummaries,
                                                             loaded.module->getDataLayout())
                                           .facts)
                      : FunctionOwnershipSummary{};
        };
        const FunctionOwnershipSummary usesThenReleases = summaryOf("callee_uses_then_releases");
        const FunctionOwnershipSummary releasesOnly = summaryOf("callee_releases");
        const auto releasesFirstArg = [](const FunctionOwnershipSummary& s)
        {
            const auto it = s.normal.params.find(0);
            return it != s.normal.params.end() &&
                   it->second[static_cast<std::size_t>(OwnState::Owned)].has(OwnState::Released);
        };
        report.expect(releasesFirstArg(usesThenReleases) && releasesFirstArg(releasesOnly) &&
                          usesThenReleases.usedArgs == std::vector<unsigned>{0} &&
                          releasesOnly.usedArgs.empty(),
                      "OwnershipSummary: both callees release the argument, one also uses it");
        const SummaryLookup releasing{
            [&](const llvm::Function& fn) -> const FunctionOwnershipSummary*
            {
                if (fn.getName() == "callee_uses_then_releases")
                    return &usesThenReleases;
                if (fn.getName() == "callee_releases")
                    return &releasesOnly;
                return nullptr;
            }};
        report.expect(usesOf("use_releasing_callees", releasing) == std::vector<std::string>{"p"},
                      "OwnershipCollector: a callee that uses the argument it releases is a use; "
                      "one that only releases it is not");
        return report.failures == 0;
    }
    bool testOwnershipCollectorExceptions(const std::filesystem::path& repoRoot, TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        using namespace ctrace::stack::analysis::ownership;
        using Kind = Event::Kind;

        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        const std::filesystem::path source = repoRoot / "test/unit/ownership_collector_input.cpp";
        if (!loadModuleFromSource(source, config, loaded, loadError))
        {
            report.expect(false, "OwnershipCollectorExceptions setup: failed to load module: " +
                                     loadError);
            return false;
        }
        ResourceModel model;
        std::string modelError;
        (void)parseResourceModel((repoRoot / "test/unit/ownership_collector_model.txt").string(),
                                 model, modelError);
        const SummaryLookup noSummaries{[](const llvm::Function&) { return nullptr; }};

        const auto collect = [&](const char* mangledPrefix) -> std::optional<CollectedFunction>
        {
            for (llvm::Function& fn : *loaded.module)
            {
                if (fn.isDeclaration() || !fn.getName().starts_with(mangledPrefix))
                    continue;
                return collectOwnershipFacts(fn, model, noSummaries,
                                             loaded.module->getDataLayout());
            }
            return std::nullopt;
        };
        // Position of the first event of `kind`, blocks then edges, or -1.
        const auto firstIndex = [](const CollectedFunction& c, Kind kind, bool exceptional)
        {
            int index = 0;
            const auto scan = [&](const std::vector<Event>& events)
            {
                for (const Event& e : events)
                {
                    if (e.kind == kind && (kind != Kind::Exit || e.exceptional == exceptional))
                        return true;
                    ++index;
                }
                return false;
            };
            for (const Block& b : c.facts.blocks)
                if (scan(b.events))
                    return index;
            for (const Edge& e : c.facts.edges)
                if (scan(e.events))
                    return index;
            return -1;
        };

        {
            const auto c = collect("_Z14call_may_throwv");
            report.expect(c.has_value(), "OwnershipCollectorExceptions: call_may_throw collected");
            if (c)
            {
                const int exceptionalExit = firstIndex(*c, Kind::Exit, true);
                const int release = firstIndex(*c, Kind::Release, false);
                report.expect(exceptionalExit >= 0 && release >= 0 && exceptionalExit < release,
                              "OwnershipCollectorExceptions: a may-throw call is an exceptional "
                              "exit before the release");
            }
        }
        {
            const auto c = collect("_Z12call_nothrowv");
            report.expect(c.has_value(), "OwnershipCollectorExceptions: call_nothrow collected");
            if (c)
                report.expect(firstIndex(*c, Kind::Exit, true) < 0,
                              "OwnershipCollectorExceptions: a noexcept function has no "
                              "exceptional exit");
        }
        {
            const auto c = collect("_Z17invoke_with_catchv");
            report.expect(c.has_value(),
                          "OwnershipCollectorExceptions: invoke_with_catch collected");
            if (c)
            {
                // The caught invoke's unwind edge lands in this function: it carries the
                // callee's weakened effects, never an exit of this function.
                const llvm::BasicBlock* unwindFrom = nullptr;
                const llvm::BasicBlock* unwindTo = nullptr;
                for (const llvm::BasicBlock* bb : c->blockOf)
                    for (const llvm::Instruction& I : *bb)
                        if (const auto* inv = llvm::dyn_cast<llvm::InvokeInst>(&I))
                        {
                            unwindFrom = inv->getParent();
                            unwindTo = inv->getUnwindDest();
                        }
                bool exitOnUnwindEdge = false;
                for (const Edge& edge : c->facts.edges)
                {
                    if (c->blockOf[edge.from] != unwindFrom || c->blockOf[edge.to] != unwindTo)
                        continue;
                    for (const Event& ev : edge.events)
                        exitOnUnwindEdge = exitOnUnwindEdge || ev.kind == Kind::Exit;
                }
                report.expect(unwindFrom != nullptr && !exitOnUnwindEdge,
                              "OwnershipCollectorExceptions: the invoke's unwind edge is not "
                              "an exit of this function");
                report.expect(firstIndex(*c, Kind::Release, false) >= 0,
                              "OwnershipCollectorExceptions: the release after the catch is seen");
            }
        }
        return report.failures == 0;
    }
    bool testOwnershipSummaryIndex(const std::filesystem::path& repoRoot, TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        using namespace ctrace::stack::analysis::ownership;

        const ctrace::stack::AnalysisConfig config;
        const auto owned = static_cast<std::size_t>(OwnState::Owned);
        const std::string model = (repoRoot / "models/resource-lifetime/generic.txt").string();
        const auto all = [](const llvm::Function&) { return true; };

        {
            LoadedModule loaded;
            std::string loadError;
            const std::filesystem::path source =
                repoRoot / "test/resource-lifetime/cross-tu-release-sometimes-def.c";
            if (!loadModuleFromSource(source, config, loaded, loadError))
            {
                report.expect(false, "OwnershipSummaryIndex setup: " + loadError);
                return false;
            }
            const ResourceSummaryIndex index =
                buildResourceLifetimeSummaryIndex(*loaded.module, all, model, nullptr);
            const auto it = index.functions.find("release_sometimes_cross_tu");
            const bool ok = it != index.functions.end() && it->second.ownership.normal.present &&
                            it->second.ownership.normal.params.count(0) == 1;
            report.expect(ok, "OwnershipSummaryIndex: the exported index carries a transformer");
            if (ok)
            {
                const StateSet img = it->second.ownership.normal.params.at(0)[owned];
                report.expect(img.has(OwnState::Owned) && img.has(OwnState::Released),
                              "OwnershipSummaryIndex: release-sometimes maps Owned to "
                              "{Owned, Released}");
            }
        }
        {
            LoadedModule loaded;
            std::string loadError;
            const std::filesystem::path source =
                repoRoot / "test/resource-lifetime/cross-tu-release-always-def.c";
            if (!loadModuleFromSource(source, config, loaded, loadError))
            {
                report.expect(false, "OwnershipSummaryIndex setup: " + loadError);
                return false;
            }
            const ResourceSummaryIndex index =
                buildResourceLifetimeSummaryIndex(*loaded.module, all, model, nullptr);
            const auto it = index.functions.find("release_always_cross_tu");
            report.expect(
                it != index.functions.end() && it->second.ownership.normal.params.count(0) == 1 &&
                    it->second.ownership.normal.params.at(0)[owned].isOnly(OwnState::Released),
                "OwnershipSummaryIndex: release-always maps Owned to {Released}");
        }
        {
            // The legacy out-param wrapper (props->out) is exported as a viaPointerSlot path.
            LoadedModule loaded;
            std::string loadError;
            const std::filesystem::path source =
                repoRoot / "test/resource-lifetime/cross-tu-wrapper-def.c";
            if (!loadModuleFromSource(source, config, loaded, loadError))
            {
                report.expect(false, "OwnershipSummaryIndex setup: " + loadError);
                return false;
            }
            const ResourceSummaryIndex index =
                buildResourceLifetimeSummaryIndex(*loaded.module, all, model, nullptr);
            const auto it = index.functions.find("create_wrapper_cross_tu");
            bool viaSlot = false;
            if (it != index.functions.end())
                for (const auto& [path, fresh] : it->second.ownership.normal.outArgs)
                    viaSlot = viaSlot || (path.argIndex == 0 && path.viaPointerSlot &&
                                          fresh.certainty == Certainty::Guaranteed &&
                                          fresh.kind == "GenericHandle");
            report.expect(viaSlot, "OwnershipSummaryIndex: acquisition through props->out is a "
                                   "guaranteed viaPointerSlot out-arg");
        }
        return report.failures == 0;
    }

    /// Loads of @p fn whose pointer operand is named @p slot, in instruction order.
    std::vector<const llvm::LoadInst*> loadsFrom(const llvm::Function* fn, llvm::StringRef slot)
    {
        std::vector<const llvm::LoadInst*> out;
        if (!fn)
            return out;
        for (const llvm::Instruction& inst : llvm::instructions(*fn))
        {
            const auto* load = llvm::dyn_cast<llvm::LoadInst>(&inst);
            if (load && load->getPointerOperand()->getName() == slot)
                out.push_back(load);
        }
        return out;
    }

    /// FunctionFacts::clobberingAccess: MemorySSA clobbers of -O0 slot reads.
    bool testFunctionFactsClobberingAccess(const std::filesystem::path& repoRoot,
                                           TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        if (!loadModuleFromSource(repoRoot / "test/unit/smt_path_input.c", config, loaded,
                                  loadError))
        {
            report.expect(false, "clobberingAccess setup: failed to load module: " + loadError);
            return false;
        }

        {
            llvm::Function* fn = loaded.module->getFunction("reads_param_twice");
            const std::vector<const llvm::LoadInst*> loads = loadsFrom(fn, "x.addr");
            report.expect(loads.size() == 2, "clobberingAccess: reads_param_twice reads x twice");
            if (loads.size() == 2)
            {
                const FunctionFacts facts(*fn);
                const llvm::MemoryAccess* first = facts.clobberingAccess(*loads[0]);
                report.expect(first != nullptr && first == facts.clobberingAccess(*loads[1]),
                              "clobberingAccess: two reads with no write between share it");
                const auto* def = llvm::dyn_cast_or_null<llvm::MemoryDef>(first);
                const auto* store =
                    def ? llvm::dyn_cast_or_null<llvm::StoreInst>(def->getMemoryInst()) : nullptr;
                report.expect(store && llvm::isa<llvm::Argument>(store->getValueOperand()),
                              "clobberingAccess: it is the store of the parameter");
            }
        }

        {
            llvm::Function* fn = loaded.module->getFunction("reads_across_calls");
            const std::vector<const llvm::LoadInst*> loads = loadsFrom(fn, "x");
            report.expect(loads.size() == 2, "clobberingAccess: reads_across_calls reads x twice");
            if (loads.size() == 2)
            {
                const FunctionFacts facts(*fn);
                const auto* first =
                    llvm::dyn_cast_or_null<llvm::MemoryDef>(facts.clobberingAccess(*loads[0]));
                const auto* second =
                    llvm::dyn_cast_or_null<llvm::MemoryDef>(facts.clobberingAccess(*loads[1]));
                report.expect(first && second && first != second &&
                                  llvm::isa_and_nonnull<llvm::CallBase>(first->getMemoryInst()) &&
                                  llvm::isa_and_nonnull<llvm::CallBase>(second->getMemoryInst()),
                              "clobberingAccess: a call that may write the slot separates reads");
            }
        }
        return report.failures == 0;
    }

    /// tryGetConstFromValue: a load is constant only when its clobber stored exactly what it reads.
    bool testTryGetConstFromValue(TestReport& report)
    {
        using ctrace::stack::analysis::FunctionFacts;
        using ctrace::stack::analysis::tryGetConstFromValue;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> module = llvm::parseAssemblyString(R"(
@g = global i32 0
define i32 @exact() {
  %p = alloca i32
  store i32 7, ptr %p
  %v = load i32, ptr %p
  ret i32 %v
}
define i8 @truncated() {
  %p = alloca i32
  store i32 300, ptr %p
  %v = load i32, ptr %p
  %t = trunc i32 %v to i8
  ret i8 %t
}
define i64 @sign_extended() {
  %p = alloca i8
  store i8 -1, ptr %p
  %v = load i8, ptr %p
  %s = sext i8 %v to i64
  ret i64 %s
}
define i32 @later_store() {
  %p = alloca i32
  store i32 5, ptr %p
  %v = load i32, ptr %p
  store i32 11, ptr %p
  ret i32 %v
}
define i8 @narrower_load() {
  %p = alloca i32
  store i32 300, ptr %p
  %v = load i8, ptr %p
  ret i8 %v
}
define i32 @merged(i1 %c) {
entry:
  %p = alloca i32
  store i32 0, ptr %p
  br i1 %c, label %then, label %join
then:
  store i32 11, ptr %p
  br label %join
join:
  %v = load i32, ptr %p
  ret i32 %v
}
define i32 @may_alias(ptr %q) {
  store i32 7, ptr @g
  store i32 9, ptr %q
  %v = load i32, ptr @g
  ret i32 %v
}
define i32 @volatile_load() {
  %p = alloca i32
  store i32 7, ptr %p
  %v = load volatile i32, ptr %p
  ret i32 %v
}
define i32 @entry_value(ptr %q) {
  %v = load i32, ptr %q
  ret i32 %v
}
)",
                                                                               error, context);
        if (!module)
        {
            report.expect(false, "tryGetConstFromValue setup: the IR does not parse");
            return false;
        }

        // The constant the function returns, as tryGetConstFromValue sees it.
        const auto resolve = [&](const char* name) -> const llvm::ConstantInt*
        {
            llvm::Function* fn = module->getFunction(name);
            const auto* ret = llvm::cast<llvm::ReturnInst>(fn->back().getTerminator());
            const FunctionFacts facts(*fn);
            return tryGetConstFromValue(ret->getReturnValue(), facts);
        };
        const auto holds = [&](const char* name, std::int64_t expected, unsigned width)
        {
            const llvm::ConstantInt* constant = resolve(name);
            return constant && constant->getBitWidth() == width &&
                   constant->getSExtValue() == expected;
        };

        report.expect(holds("exact", 7, 32), "tryGetConstFromValue: a store read back unchanged");
        report.expect(holds("truncated", 44, 8), "tryGetConstFromValue: trunc of 300 to i8 is 44");
        report.expect(holds("sign_extended", -1, 64), "tryGetConstFromValue: sext of i8 -1 is -1");
        report.expect(holds("later_store", 5, 32),
                      "tryGetConstFromValue: a store after the load is not what it reads");
        report.expect(!resolve("narrower_load"),
                      "tryGetConstFromValue: a load narrower than the store is unknown");
        report.expect(!resolve("merged"),
                      "tryGetConstFromValue: stores merged from two paths are unknown");
        report.expect(!resolve("may_alias"),
                      "tryGetConstFromValue: a store that may overlap the slot is unknown");
        report.expect(!resolve("volatile_load"),
                      "tryGetConstFromValue: a volatile load is unknown");
        report.expect(!resolve("entry_value"),
                      "tryGetConstFromValue: memory as it was on entry is unknown");
        return report.failures == 0;
    }

    /// PromotedValues::parameterThatZeroes: the parameter that leaves a value at zero.
    bool testPromotedValuesParameterThatZeroes(TestReport& report)
    {
        using ctrace::stack::analysis::PromotedValues;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        // `sink(size)` with the size unchanged, lowered by `if (size > 64) size = 64;`, and
        // replaced by `if (size == 0) size = 64;`, as -O0 writes them.
        const std::unique_ptr<llvm::Module> module = llvm::parseAssemblyString(R"(
declare void @sink(i64)
define void @unchanged(i64 %size) {
entry:
  %size.addr = alloca i64
  store i64 %size, ptr %size.addr
  %v = load i64, ptr %size.addr
  call void @sink(i64 %v)
  ret void
}
define void @lowered(i64 %size) {
entry:
  %size.addr = alloca i64
  store i64 %size, ptr %size.addr
  %first = load i64, ptr %size.addr
  %big = icmp ugt i64 %first, 64
  br i1 %big, label %lower, label %call
lower:
  store i64 64, ptr %size.addr
  br label %call
call:
  %v = load i64, ptr %size.addr
  call void @sink(i64 %v)
  ret void
}
define void @replaced(i64 %size) {
entry:
  %size.addr = alloca i64
  store i64 %size, ptr %size.addr
  %first = load i64, ptr %size.addr
  %none = icmp eq i64 %first, 0
  br i1 %none, label %set, label %call
set:
  store i64 64, ptr %size.addr
  br label %call
call:
  %v = load i64, ptr %size.addr
  call void @sink(i64 %v)
  ret void
}
)",
                                                                               error, context);
        report.expect(module != nullptr, "parameterThatZeroes setup: the IR parses");
        if (!module)
            return false;

        PromotedValues values(*module, [](const llvm::Function&) { return true; });
        const auto zeroing = [&](const char* name) -> const llvm::Argument*
        {
            for (const llvm::Instruction& inst : llvm::instructions(*module->getFunction(name)))
            {
                if (const auto* call = llvm::dyn_cast<llvm::CallBase>(&inst))
                    return values.parameterThatZeroes(*call, *call->getArgOperand(0));
            }
            return nullptr;
        };
        report.expect(zeroing("unchanged") == module->getFunction("unchanged")->getArg(0),
                      "parameterThatZeroes: a parameter passed on unchanged is the one");
        report.expect(zeroing("lowered") == module->getFunction("lowered")->getArg(0),
                      "parameterThatZeroes: a parameter that is only lowered stays the one");
        report.expect(zeroing("replaced") == nullptr,
                      "parameterThatZeroes: a zero that is replaced leaves none");
        return report.failures == 0;
    }

    /// PromotedValues::SameReads::Merged: two reads that no write separates are one value.
    bool testPromotedValuesMergedReads(TestReport& report)
    {
        using ctrace::stack::analysis::PromotedValues;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        // `if (request->size != 0) return; sink(request->size);`, without and with a call
        // that may write the field between the two reads.
        const std::unique_ptr<llvm::Module> module = llvm::parseAssemblyString(R"(
declare void @sink(i64)
declare void @refills(ptr)
define void @twice(ptr %request) {
entry:
  %first = load i64, ptr %request
  %some = icmp ne i64 %first, 0
  br i1 %some, label %out, label %call
call:
  %second = load i64, ptr %request
  call void @sink(i64 %second)
  br label %out
out:
  ret void
}
define void @written_between(ptr %request) {
entry:
  %first = load i64, ptr %request
  %some = icmp ne i64 %first, 0
  br i1 %some, label %out, label %call
call:
  call void @refills(ptr %request)
  %second = load i64, ptr %request
  call void @sink(i64 %second)
  br label %out
out:
  ret void
}
)",
                                                                               error, context);
        report.expect(module != nullptr, "merged reads setup: the IR parses");
        if (!module)
            return false;

        // Whether @p values proves that what @p name gives to sink is zero.
        const auto givesZero = [&](PromotedValues& values, const char* name)
        {
            for (const llvm::Instruction& inst : llvm::instructions(*module->getFunction(name)))
            {
                const auto* call = llvm::dyn_cast<llvm::CallBase>(&inst);
                if (call && call->getCalledFunction() &&
                    call->getCalledFunction()->getName() == "sink")
                {
                    return values.provesWithin(*call, *call->getArgOperand(0), 0, 1);
                }
            }
            return false;
        };
        const auto all = [](const llvm::Function&) { return true; };
        PromotedValues merged(*module, all, PromotedValues::SameReads::Merged);
        PromotedValues separate(*module, all);
        report.expect(givesZero(merged, "twice"),
                      "merged reads: a comparison of the first read bounds the second");
        report.expect(!givesZero(separate, "twice"),
                      "merged reads: without merging, the second read is a value of its own");
        report.expect(!givesZero(merged, "written_between"),
                      "merged reads: a call that may write the memory separates the reads");
        return report.failures == 0;
    }

    /// FunctionFacts::constantReadBy: the constant that the last write gives a load.
    bool testFunctionFactsConstantReadBy(TestReport& report)
    {
        using ctrace::stack::analysis::FunctionFacts;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> module = llvm::parseAssemblyString(R"(
%struct.request = type { i64, ptr }
@never_set = internal global i64 0
@set_elsewhere = internal global i64 0
@shared = global i64 0
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
define void @sets(i64 %given) {
entry:
  store i64 %given, ptr @set_elsewhere
  ret void
}
define i64 @reads_never_set() {
entry:
  %v = load i64, ptr @never_set
  ret i64 %v
}
define i64 @reads_set_elsewhere() {
entry:
  %v = load i64, ptr @set_elsewhere
  ret i64 %v
}
define i64 @reads_shared() {
entry:
  %v = load i64, ptr @shared
  ret i64 %v
}
define i64 @zeroed_field() {
entry:
  %request = alloca %struct.request
  call void @llvm.memset.p0.i64(ptr %request, i8 0, i64 16, i1 false)
  %user = getelementptr %struct.request, ptr %request, i32 0, i32 1
  store ptr null, ptr %user
  %size = getelementptr %struct.request, ptr %request, i32 0, i32 0
  %v = load i64, ptr %size
  ret i64 %v
}
define i64 @stored_whole() {
entry:
  %size = alloca i64
  store i64 64, ptr %size
  %v = load i64, ptr %size
  ret i64 %v
}
define i64 @stored_in_part() {
entry:
  %size = alloca i64
  store i64 256, ptr %size
  store i8 0, ptr %size
  %v = load i64, ptr %size
  ret i64 %v
}
define i64 @merged(i1 %c) {
entry:
  %size = alloca i64
  store i64 0, ptr %size
  br i1 %c, label %set, label %read
set:
  store i64 64, ptr %size
  br label %read
read:
  %v = load i64, ptr %size
  ret i64 %v
}
)",
                                                                               error, context);
        report.expect(module != nullptr, "constantReadBy setup: the IR parses");
        if (!module)
            return false;

        // What the load named %v of @p name reads: the constant, or nothing known.
        const auto read = [&](const char* name) -> std::optional<std::uint64_t>
        {
            llvm::Function* function = module->getFunction(name);
            const FunctionFacts facts(*function);
            for (const llvm::Instruction& inst : llvm::instructions(*function))
            {
                const auto* load = llvm::dyn_cast<llvm::LoadInst>(&inst);
                if (!load || load->getName() != "v")
                    continue;
                if (const auto* constant =
                        llvm::dyn_cast_or_null<llvm::ConstantInt>(facts.constantReadBy(*load)))
                {
                    return constant->getZExtValue();
                }
            }
            return std::nullopt;
        };
        report.expect(read("zeroed_field") == std::optional<std::uint64_t>(0),
                      "constantReadBy: a field reads the zero of the memset that covers it, "
                      "past a store to another field");
        report.expect(read("stored_whole") == std::optional<std::uint64_t>(64),
                      "constantReadBy: a load reads the constant last stored to its address");
        report.expect(!read("stored_in_part"),
                      "constantReadBy: a store that covers a part of the value gives nothing");
        report.expect(!read("merged"), "constantReadBy: a merge of two writes gives nothing");
        report.expect(read("reads_never_set") == std::optional<std::uint64_t>(0),
                      "constantReadBy: a global of the module that nothing stores to reads "
                      "the value it starts with");
        report.expect(!read("reads_set_elsewhere"),
                      "constantReadBy: a global that a function stores to gives nothing");
        report.expect(!read("reads_shared"),
                      "constantReadBy: a global that other modules may store to gives nothing");
        return report.failures == 0;
    }

    bool testPromotedValues(TestReport& report)
    {
        using ctrace::stack::analysis::IndexValues;
        using ctrace::stack::analysis::PromotedValues;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        // The same -O0 loop, `for (i = 0; i < 11; i++) buf[i] = 'a';`, without and with
        // lifetime markers.
        const std::unique_ptr<llvm::Module> module = llvm::parseAssemblyString(R"(
define void @counted() {
entry:
  %buf = alloca [10 x i8]
  %i = alloca i32
  store i32 0, ptr %i
  br label %cond
cond:
  %v = load i32, ptr %i
  %c = icmp slt i32 %v, 11
  br i1 %c, label %body, label %end
body:
  %w = load i32, ptr %i
  %idx = sext i32 %w to i64
  %p = getelementptr [10 x i8], ptr %buf, i64 0, i64 %idx
  store i8 97, ptr %p
  %n = add nsw i32 %w, 1
  store i32 %n, ptr %i
  br label %cond
end:
  ret void
}
define void @with_lifetime_markers() {
entry:
  %buf = alloca [10 x i8]
  %i = alloca i32
  call void @llvm.lifetime.start.p0(i64 10, ptr %buf)
  store i32 0, ptr %i
  br label %cond
cond:
  %v = load i32, ptr %i
  %c = icmp slt i32 %v, 11
  br i1 %c, label %body, label %end
body:
  %w = load i32, ptr %i
  %idx = sext i32 %w to i64
  %p = getelementptr [10 x i8], ptr %buf, i64 0, i64 %idx
  store i8 97, ptr %p
  %n = add nsw i32 %w, 1
  store i32 %n, ptr %i
  br label %cond
end:
  call void @llvm.lifetime.end.p0(i64 10, ptr %buf)
  ret void
}
declare void @llvm.lifetime.start.p0(i64, ptr)
declare void @llvm.lifetime.end.p0(i64, ptr)
)",
                                                                               error, context);
        if (!module)
        {
            report.expect(false, "PromotedValues setup: the IR does not parse");
            return false;
        }

        const auto gepOf = [&](const char* name)
        {
            for (const llvm::Instruction& inst : llvm::instructions(*module->getFunction(name)))
            {
                if (const auto* gep = llvm::dyn_cast<llvm::GetElementPtrInst>(&inst))
                    return gep;
            }
            return static_cast<const llvm::GetElementPtrInst*>(nullptr);
        };
        const llvm::Function& counted = *module->getFunction("counted");
        const std::size_t instructionsBefore = counted.getInstructionCount();

        PromotedValues values(*module, [](const llvm::Function&) { return true; });
        const llvm::GetElementPtrInst* access = gepOf("counted");
        const IndexValues range = values.indexValuesAt(*access, *access->getOperand(2));
        report.expect(range.kind == IndexValues::Kind::Range && range.min == 0 && range.max == 10,
                      "PromotedValues: the counter of an 11-iteration loop takes 0..10");
        report.expect(range.minOnEveryRun && range.maxOnEveryRun,
                      "PromotedValues: an unconditional constant-count loop takes both endpoints");
        report.expect(values.provesWithin(*access, *access->getOperand(2), 0, 11) &&
                          !values.provesWithin(*access, *access->getOperand(2), 0, 10),
                      "PromotedValues: the counter is proven below 11, not below 10");

        const llvm::GetElementPtrInst* marked = gepOf("with_lifetime_markers");
        report.expect(values.indexValuesAt(*marked, *marked->getOperand(2)).kind ==
                          IndexValues::Kind::Unknown,
                      "PromotedValues: a function with lifetime markers is left out");

        const bool keepsFlags = llvm::any_of(llvm::instructions(counted),
                                             [](const llvm::Instruction& inst)
                                             {
                                                 const auto* add =
                                                     llvm::dyn_cast<llvm::BinaryOperator>(&inst);
                                                 return add && add->hasNoSignedWrap();
                                             });
        report.expect(counted.getInstructionCount() == instructionsBefore &&
                          llvm::isa<llvm::AllocaInst>(counted.getEntryBlock().front()) &&
                          keepsFlags,
                      "PromotedValues: the original function keeps its slots, loads and flags");
        return report.failures == 0;
    }

    bool testParamAccessSummary(TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        const std::unique_ptr<llvm::Module> module = llvm::parseAssemblyString(R"(
declare void @clobber(ptr)

; The slot of p has one store, but a call gets its address and may rewrite it.
define void @slot_escapes(ptr %p) {
entry:
  %slot = alloca ptr
  store ptr %p, ptr %slot
  call void @clobber(ptr %slot)
  %q = load ptr, ptr %slot
  store i8 1, ptr %q
  ret void
}

; The slot of p is rewritten through an alias of its address.
define void @slot_aliased(ptr %p, ptr %other) {
entry:
  %slot = alloca ptr
  %alias = alloca ptr
  store ptr %p, ptr %slot
  store ptr %slot, ptr %alias
  %a = load ptr, ptr %alias
  store ptr %other, ptr %a
  %q = load ptr, ptr %slot
  store i8 1, ptr %q
  ret void
}

; The load runs before p is stored in the slot.
define void @read_before_store(ptr %p) {
entry:
  %slot = alloca ptr
  %early = load ptr, ptr %slot
  store ptr %p, ptr %slot
  store i8 1, ptr %early
  ret void
}

; One store, then loads only: the loads read p.
define void @plain_slot(ptr %p) {
entry:
  %slot = alloca ptr
  store ptr %p, ptr %slot
  %q = load ptr, ptr %slot
  %at = getelementptr i8, ptr %q, i64 3
  store i16 1, ptr %at
  ret void
}

; A write at a variable offset, and one on some runs only.
define void @conditional_and_variable(ptr %p, i1 %c, i64 %i) {
entry:
  %at = getelementptr i8, ptr %p, i64 %i
  store i8 1, ptr %at
  br i1 %c, label %write, label %done
write:
  store i8 1, ptr %p
  br label %done
done:
  ret void
}

; Each call writes one byte further on: the rounds stop at their budget.
define void @walk(ptr %p) {
entry:
  store i8 0, ptr %p
  %next = getelementptr i8, ptr %p, i64 1
  call void @walk(ptr %next)
  ret void
}

define void @calls_walk(ptr %p) {
entry:
  call void @walk(ptr %p)
  ret void
}

; An offset past the budget.
define void @far(ptr %p) {
entry:
  %at = getelementptr i8, ptr %p, i64 8589934592
  store i8 1, ptr %at
  ret void
}

; A byval parameter points to the callee's own copy.
define void @by_value(ptr byval([4 x i8]) %p) {
entry:
  %at = getelementptr i8, ptr %p, i64 3
  store i8 1, ptr %at
  ret void
}
)",
                                                                               error, context);
        if (!module)
        {
            report.expect(false, "ParamAccessSummary setup: the IR does not parse");
            return false;
        }

        const ParamAccessSummaries summaries = computeParamAccessSummaries(*module, nullptr);
        const auto of = [&](const char* name) -> const ParamAccessSummary*
        {
            const auto it = summaries.find(module->getFunction(name));
            return it == summaries.end() ? nullptr : &it->second;
        };
        const auto writesNothing = [&](const char* name, unsigned param)
        {
            const ParamAccessSummary* summary = of(name);
            return summary && param < summary->params.size() &&
                   !summary->params[param].lowestWrite && !summary->params[param].highestWrite;
        };

        report.expect(writesNothing("slot_escapes", 0),
                      "ParamAccessSummary: a slot whose address goes to a call is not read as p "
                      "after the call");
        report.expect(writesNothing("slot_aliased", 0),
                      "ParamAccessSummary: a slot rewritten through an alias of its address is "
                      "not read as p");
        report.expect(writesNothing("read_before_store", 0),
                      "ParamAccessSummary: a load before the store of p does not read p");

        const ParamAccessSummary* plain = of("plain_slot");
        report.expect(plain && plain->complete && plain->params.size() == 1 &&
                          plain->params[0].highestWrite &&
                          plain->params[0].highestWrite->offset == 3 &&
                          plain->params[0].highestWrite->size == 2 && !plain->params[0].highestRead,
                      "ParamAccessSummary: a slot written once and only loaded reads p: a 2-byte "
                      "write at offset 3");

        const ParamAccessSummary* partial = of("conditional_and_variable");
        report.expect(partial && partial->complete && writesNothing("conditional_and_variable", 0),
                      "ParamAccessSummary: a write at a variable offset or on some runs only is "
                      "left out, and the summary stays complete");

        const ParamAccessSummary* walk = of("walk");
        report.expect(walk && !walk->complete && walk->params[0].lowestWrite &&
                          walk->params[0].lowestWrite->offset == 0,
                      "ParamAccessSummary: rounds stopped by their budget leave the summary "
                      "incomplete, with the accesses found");
        const ParamAccessSummary* callsWalk = of("calls_walk");
        report.expect(callsWalk && !callsWalk->complete && callsWalk->params[0].lowestWrite,
                      "ParamAccessSummary: a summary that uses an incomplete one is incomplete");
        const ParamAccessSummary* far = of("far");
        report.expect(far && !far->complete && writesNothing("far", 0),
                      "ParamAccessSummary: an offset past the budget is left out, and the summary "
                      "is incomplete");
        report.expect(writesNothing("by_value", 0),
                      "ParamAccessSummary: a write through a byval parameter is in the callee's "
                      "copy, not in the caller's object");

        // Across modules: a chain through a declaration, a weak and a twice-defined function,
        // and a cycle that grows until the budget of rounds.
        const auto parse = [&](const char* text)
        { return llvm::parseAssemblyString(text, error, context); };
        const std::unique_ptr<llvm::Module> callers = parse(R"(
declare void @leaf(ptr)
define void @mid(ptr %p) {
entry:
  %q = getelementptr i8, ptr %p, i64 2
  call void @leaf(ptr %q)
  ret void
}
define void @twice(ptr %p) {
entry:
  store i8 0, ptr %p
  ret void
}
)");
        const std::unique_ptr<llvm::Module> callees = parse(R"(
define void @leaf(ptr %p) {
entry:
  store i32 0, ptr %p
  ret void
}
define weak void @weak_leaf(ptr %p) {
entry:
  store i8 0, ptr %p
  ret void
}
define void @twice(ptr %p) {
entry:
  store i8 0, ptr %p
  ret void
}
)");
        const std::unique_ptr<llvm::Module> pingModule = parse(R"(
declare void @pong(ptr)
define void @ping(ptr %p) {
entry:
  %q = getelementptr i8, ptr %p, i64 1
  call void @pong(ptr %q)
  ret void
}
)");
        const std::unique_ptr<llvm::Module> pongModule = parse(R"(
declare void @ping(ptr)
define void @pong(ptr %p) {
entry:
  store i8 0, ptr %p
  call void @ping(ptr %p)
  ret void
}
)");
        if (!callers || !callees || !pingModule || !pongModule)
        {
            report.expect(false, "ParamAccessSummary setup: the modules do not parse");
            return false;
        }

        const ParamAccessIndex chain = paramAccessesAcrossModules({callers.get(), callees.get()});
        const auto published = [](const ParamAccessIndex& index, const llvm::Module& mod,
                                  const char* name) -> const ParamAccessSummary*
        {
            const llvm::Function* F = mod.getFunction(name);
            const auto it = F ? index.functions.find(linkerSymbolName(*F)) : index.functions.end();
            return it == index.functions.end() ? nullptr : &it->second;
        };
        const ParamAccessSummary* mid = published(chain, *callers, "mid");
        report.expect(mid && mid->complete && mid->params[0].highestWrite &&
                          mid->params[0].highestWrite->offset == 2 &&
                          mid->params[0].highestWrite->size == 4 &&
                          mid->params[0].highestWrite->function == "leaf",
                      "ParamAccessSummary: across modules, mid writes 4 bytes at offset 2 "
                      "through leaf, which makes the write");
        report.expect(!published(chain, *callees, "weak_leaf") &&
                          !published(chain, *callers, "twice"),
                      "ParamAccessSummary: a weak or twice-defined function publishes no summary");

        const ParamAccessIndex cycle =
            paramAccessesAcrossModules({pingModule.get(), pongModule.get()});
        const ParamAccessSummary* ping = published(cycle, *pingModule, "ping");
        report.expect(ping && !ping->complete && ping->params[0].lowestWrite &&
                          ping->params[0].lowestWrite->offset == 1,
                      "ParamAccessSummary: a cycle across modules that grows to the budget of "
                      "rounds leaves its summaries incomplete, with the accesses found");
        return report.failures == 0;
    }

    bool testIndexBoundsPerAccess(TestReport& report)
    {
        using ctrace::stack::analysis::StackBufferOverflowIssue;
        llvm::LLVMContext context;
        llvm::SMDiagnostic error;
        // One address &buf[i], i in 0..10, used by accesses that run on different conditions.
        const std::unique_ptr<llvm::Module> module = llvm::parseAssemblyString(R"(
define void @shared_address() {
entry:
  %buf = alloca [10 x i8]
  br label %header
header:
  %i = phi i64 [0, %entry], [%next, %latch]
  %more = icmp slt i64 %i, 11
  br i1 %more, label %body, label %exit
body:
  %p = getelementptr [10 x i8], ptr %buf, i64 0, i64 %i
  %every = load i8, ptr %p
  %low = icmp slt i64 %i, 10
  br i1 %low, label %write, label %check
write:
  store i8 42, ptr %p
  br label %check
check:
  %high = icmp sgt i64 %i, 4
  br i1 %high, label %read, label %latch
read:
  %late = load i8, ptr %p
  br label %latch
latch:
  %next = add i64 %i, 1
  br label %header
exit:
  ret void
}
define void @guarded_write_only() {
entry:
  %buf = alloca [10 x i8]
  br label %header
header:
  %i = phi i64 [0, %entry], [%next, %latch]
  %more = icmp slt i64 %i, 11
  br i1 %more, label %body, label %exit
body:
  %p = getelementptr [10 x i8], ptr %buf, i64 0, i64 %i
  %low = icmp slt i64 %i, 10
  br i1 %low, label %write, label %latch
write:
  store i8 42, ptr %p
  br label %latch
latch:
  %next = add i64 %i, 1
  br label %header
exit:
  ret void
}
define void @stored_address() {
entry:
  %buf = alloca [10 x i8]
  %slot = alloca ptr
  br label %header
header:
  %i = phi i64 [0, %entry], [%next, %header]
  %p = getelementptr [10 x i8], ptr %buf, i64 0, i64 %i
  store ptr %p, ptr %slot
  %next = add i64 %i, 1
  %more = icmp slt i64 %next, 11
  br i1 %more, label %header, label %exit
exit:
  ret void
}
define i8 @step_back() {
entry:
  %buf = alloca [10 x i8]
  %end = alloca ptr
  %past = getelementptr [10 x i8], ptr %buf, i64 0, i64 10
  store ptr %past, ptr %end
  %e0 = load ptr, ptr %end
  %last = getelementptr i8, ptr %e0, i64 -1
  store ptr %last, ptr %end
  %e1 = load ptr, ptr %end
  %v = load i8, ptr %e1
  ret i8 %v
}
)",
                                                                               error, context);
        if (!module)
        {
            report.expect(false, "IndexBoundsPerAccess setup: the IR does not parse");
            return false;
        }

        const ctrace::stack::AnalysisConfig config;
        const auto issuesOf = [&](const char* name)
        {
            return ctrace::stack::analysis::analyzeStackBufferOverflows(
                *module, [&](const llvm::Function& F) { return F.getName() == name; }, config);
        };
        const auto at = [](const std::vector<StackBufferOverflowIssue>& issues, const char* name)
        {
            return std::find_if(issues.begin(), issues.end(),
                                [&](const StackBufferOverflowIssue& issue)
                                { return issue.inst && issue.inst->getName() == name; });
        };

        const std::vector<StackBufferOverflowIssue> shared = issuesOf("shared_address");
        const auto every = at(shared, "every");
        const auto late = at(shared, "late");
        report.expect(shared.size() == 2 && every != shared.end() && late != shared.end(),
                      "IndexBoundsPerAccess: of three accesses through one address, the two that "
                      "may run with i == 10 are reported, the one guarded by i < 10 is not");
        report.expect(every != shared.end() && every->reachedOnEveryRun &&
                          every->indexOrUpperBound == 10 && !every->isLowerBoundViolation,
                      "IndexBoundsPerAccess: the unconditional access reaches 10 on every run");
        report.expect(late != shared.end() && !late->reachedOnEveryRun &&
                          late->indexOrUpperBound == 10,
                      "IndexBoundsPerAccess: the access guarded by i > 4 may reach 10");
        report.expect(issuesOf("guarded_write_only").empty(),
                      "IndexBoundsPerAccess: an address formed up to &buf[10] and written only "
                      "below 10 is not reported");
        report.expect(issuesOf("stored_address").empty(),
                      "IndexBoundsPerAccess: storing the address &buf[10] does not access buf");
        report.expect(issuesOf("step_back").empty(),
                      "IndexBoundsPerAccess: --end from &buf[10] reads buf[9]; the step from a "
                      "pointer variable is not an index of buf");
        return report.failures == 0;
    }

    using ctrace::stack::analysis::smt::ConstraintIR;
    using ctrace::stack::analysis::smt::ExprId;
    using ctrace::stack::analysis::smt::ExprKind;
    using ctrace::stack::analysis::smt::ExprNode;
    using ctrace::stack::analysis::smt::QueryPoint;

    /// First binary operator of @p fn with @p opcode, or nullptr.
    const llvm::BinaryOperator* firstBinary(const llvm::Function* fn, unsigned opcode)
    {
        if (!fn)
            return nullptr;
        for (const llvm::Instruction& inst : llvm::instructions(*fn))
        {
            const auto* binary = llvm::dyn_cast<llvm::BinaryOperator>(&inst);
            if (binary && binary->getOpcode() == opcode)
                return binary;
        }
        return nullptr;
    }

    /// Last binary operator of @p fn with @p opcode, or nullptr.
    const llvm::BinaryOperator* lastBinary(const llvm::Function* fn, unsigned opcode)
    {
        const llvm::BinaryOperator* last = nullptr;
        if (!fn)
            return last;
        for (const llvm::Instruction& inst : llvm::instructions(*fn))
        {
            const auto* binary = llvm::dyn_cast<llvm::BinaryOperator>(&inst);
            if (binary && binary->getOpcode() == opcode)
                last = binary;
        }
        return last;
    }

    /// First node of @p ir with @p kind, or nullptr.
    const ExprNode* firstNode(const ConstraintIR& ir, ExprKind kind)
    {
        const auto it = std::find_if(ir.nodes.begin(), ir.nodes.end(),
                                     [&](const ExprNode& node) { return node.kind == kind; });
        return it == ir.nodes.end() ? nullptr : &*it;
    }

    /// Left operand of the first @p kind node whose right operand is the constant @p value.
    std::optional<ExprId> lhsAgainstConstant(const ConstraintIR& ir, ExprKind kind,
                                             std::int64_t value)
    {
        for (const ExprNode& node : ir.nodes)
        {
            if (node.kind != kind)
                continue;
            const ExprNode& rhs = ir.nodes.at(node.rhs);
            if (rhs.kind == ExprKind::Constant && rhs.constant == value)
                return node.lhs;
        }
        return std::nullopt;
    }

    /// Whether @p ir negates a @p kind comparison against the constant @p value.
    bool hasNegatedComparison(const ConstraintIR& ir, ExprKind kind, std::int64_t value)
    {
        return std::any_of(ir.nodes.begin(), ir.nodes.end(),
                           [&](const ExprNode& node)
                           {
                               if (node.kind != ExprKind::Not)
                                   return false;
                               const ExprNode& operand = ir.nodes.at(node.lhs);
                               if (operand.kind != kind)
                                   return false;
                               const ExprNode& rhs = ir.nodes.at(operand.rhs);
                               return rhs.kind == ExprKind::Constant && rhs.constant == value;
                           });
    }

    /// SMT encoder: loads are encoded through their MemorySSA clobber.
    bool testSmtEncoderMemoryModel(const std::filesystem::path& repoRoot, TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        if (!loadModuleFromSource(repoRoot / "test/unit/smt_path_input.c", config, loaded,
                                  loadError))
        {
            report.expect(false, "SMT memory model setup: failed to load module: " + loadError);
            return false;
        }

        // The query on `lhs - rhs` rebuilds the `sub` from its encoded operands, so the first
        // Sub node of the IR says how each operand was encoded.
        const auto subOperands = [&](const char* name,
                                     bool withFacts) -> std::optional<std::pair<ExprId, ExprId>>
        {
            llvm::Function* fn = loaded.module->getFunction(name);
            const llvm::BinaryOperator* sub = firstBinary(fn, llvm::Instruction::Sub);
            if (!sub)
                return std::nullopt;
            const FunctionFacts facts(*fn);
            const ConstraintIR ir = smt::encodeSignedOverflowFeasibility(
                {}, *sub, QueryPoint{.inst = sub, .facts = withFacts ? &facts : nullptr});
            const ExprNode* node = firstNode(ir, ExprKind::Sub);
            if (!node)
                return std::nullopt;
            return std::make_pair(node->lhs, node->rhs);
        };

        {
            const auto with = subOperands("global_read_twice", true);
            const auto without = subOperands("global_read_twice", false);
            report.expect(with && with->first == with->second,
                          "SMT memory model: two reads with no write between are one symbol");
            report.expect(without && without->first != without->second,
                          "SMT memory model: without facts every load stays its own symbol");
        }
        {
            const auto with = subOperands("global_read_across_call", true);
            report.expect(with && with->first != with->second,
                          "SMT memory model: a call that may write the global separates reads");
        }
        {
            llvm::Function* fn = loaded.module->getFunction("forwarded_local");
            const llvm::BinaryOperator* sub = firstBinary(fn, llvm::Instruction::Sub);
            const auto with = subOperands("forwarded_local", true);
            report.expect(with && with->first == with->second,
                          "SMT memory model: a load after a store reads the stored value");
            if (fn && sub)
            {
                const FunctionFacts facts(*fn);
                const ConstraintIR ir = smt::encodeSignedOverflowFeasibility(
                    {}, *sub, QueryPoint{.inst = sub, .facts = &facts});
                const ExprNode* node = firstNode(ir, ExprKind::Sub);
                const ExprNode* operand = node ? &ir.nodes.at(node->lhs) : nullptr;
                const bool isParameter =
                    operand && operand->kind == ExprKind::Symbol &&
                    std::any_of(
                        ir.symbols.begin(), ir.symbols.end(), [&](const auto& symbol)
                        { return symbol.id == operand->symbol && symbol.debugName == "x"; });
                report.expect(isParameter,
                              "SMT memory model: forwarding reaches the parameter itself");

                // Ranges must bound the very expression the violation uses.
                const std::vector<const llvm::LoadInst*> loads = loadsFrom(fn, "y");
                if (!loads.empty())
                {
                    std::map<const llvm::Value*, IntRange> ranges;
                    ranges[loads[0]] =
                        IntRange{.lower = 0, .upper = 3, .hasLower = true, .hasUpper = true};
                    const ConstraintIR ranged = smt::encodeSignedComparisonFeasibility(
                        ranges, *loads[0], 15, true, QueryPoint{.inst = sub, .facts = &facts});
                    const std::optional<ExprId> bounded =
                        lhsAgainstConstant(ranged, ExprKind::Sle, 3);
                    const std::optional<ExprId> violated =
                        lhsAgainstConstant(ranged, ExprKind::Sgt, 15);
                    report.expect(bounded && violated && *bounded == *violated,
                                  "SMT memory model: a range on a load bounds its encoding");
                }
            }
        }
        {
            // Review focus 1: an i8 store does not define the i32 read that follows it.
            llvm::Function* fn = loaded.module->getFunction("punned_store");
            const llvm::BinaryOperator* sub = firstBinary(fn, llvm::Instruction::Sub);
            if (fn && sub)
            {
                const FunctionFacts facts(*fn);
                const ConstraintIR ir = smt::encodeSignedOverflowFeasibility(
                    {}, *sub, QueryPoint{.inst = sub, .facts = &facts});
                const ExprNode* node = firstNode(ir, ExprKind::Sub);
                report.expect(node && ir.nodes.at(node->lhs).kind == ExprKind::Symbol &&
                                  !lhsAgainstConstant(ir, ExprKind::Eq, 5),
                              "SMT memory model: a narrower store is not forwarded");
            }
            else
            {
                report.expect(false, "SMT memory model: punned_store has a sub");
            }
        }
        {
            // Review focus 2: volatile reads never share a symbol.
            const auto with = subOperands("volatile_read_twice", true);
            report.expect(with && with->first != with->second,
                          "SMT memory model: volatile reads stay distinct");
        }
        return report.failures == 0;
    }

    /// SMT encoder: queries carry the reachability condition of their instruction.
    bool testSmtEncoderPathCondition(const std::filesystem::path& repoRoot, TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        if (!loadModuleFromSource(repoRoot / "test/unit/smt_path_input.c", config, loaded,
                                  loadError))
        {
            report.expect(false, "SMT path condition setup: failed to load module: " + loadError);
            return false;
        }

        // Overflow query on @p add, with or without the function's facts.
        const auto query = [&](const char* name, bool last, bool withFacts,
                               std::uint64_t budget) -> std::optional<ConstraintIR>
        {
            llvm::Function* fn = loaded.module->getFunction(name);
            const llvm::BinaryOperator* add = last ? lastBinary(fn, llvm::Instruction::Add)
                                                   : firstBinary(fn, llvm::Instruction::Add);
            if (!add)
                return std::nullopt;
            const FunctionFacts facts(*fn);
            return smt::encodeSignedOverflowFeasibility(
                {}, *add,
                QueryPoint{
                    .inst = add, .facts = withFacts ? &facts : nullptr, .budgetNodes = budget});
        };

        {
            const auto with = query("guarded_increment", false, true, 0);
            const auto without = query("guarded_increment", false, false, 0);
            report.expect(with && hasNegatedComparison(*with, ExprKind::Sgt, 5),
                          "SMT path condition: the false edge of `i > 5` guards the add");
            report.expect(without && !hasNegatedComparison(*without, ExprKind::Sgt, 5),
                          "SMT path condition: without facts the query has no path condition");
            const auto tight = query("guarded_increment", false, true, 1);
            report.expect(tight && !hasNegatedComparison(*tight, ExprKind::Sgt, 5),
                          "SMT path condition: a region over budget falls back to no condition");
        }
        {
            const auto with = query("either_positive", false, true, 0);
            report.expect(with && firstNode(*with, ExprKind::Or) != nullptr,
                          "SMT path condition: a block with two predecessors gives a disjunction");
        }
        {
            const auto with = query("irreducible_loop", true, true, 0);
            report.expect(with && !lhsAgainstConstant(*with, ExprKind::Slt, 10) &&
                              !lhsAgainstConstant(*with, ExprKind::Sgt, 0) &&
                              firstNode(*with, ExprKind::Not) == nullptr,
                          "SMT path condition: an irreducible function gets no path condition");
        }
        {
            // Review focus 3: two cases reach the block; the default edge does not.
            const auto with = query("switch_case", false, true, 0);
            report.expect(with && lhsAgainstConstant(*with, ExprKind::Eq, 1) &&
                              lhsAgainstConstant(*with, ExprKind::Eq, 2) &&
                              firstNode(*with, ExprKind::Or) != nullptr,
                          "SMT path condition: switch cases reaching a block are a disjunction");
        }
        {
            // Review focus 4: an instruction of the entry block has no dominator.
            const auto with = query("entry_block_add", false, true, 0);
            report.expect(with && !with->assertions.empty() &&
                              firstNode(*with, ExprKind::Not) == nullptr &&
                              firstNode(*with, ExprKind::Or) == nullptr,
                          "SMT path condition: an entry-block query has no path condition");
        }
        return report.failures == 0;
    }

    /// SMT refinement: an evaluator whose rule has SMT off never builds its query.
    bool testSmtEvaluatorEncodesLazily(TestReport& report)
    {
        struct ProbeEvaluator final : ctrace::stack::analysis::smt::SmtConstraintEvaluator
        {
            using SmtConstraintEvaluator::SmtConstraintEvaluator;

            bool encodes() const
            {
                bool called = false;
                (void)evaluateQuery(
                    [&]
                    {
                        called = true;
                        return ctrace::stack::analysis::smt::ConstraintIR{};
                    });
                return called;
            }
        };

        const ctrace::stack::AnalysisConfig off;
        report.expect(!ProbeEvaluator(off, "stack-buffer").encodes(),
                      "SMT evaluator: SMT off builds no query");

        ctrace::stack::AnalysisConfig otherRule;
        otherRule.smtEnabled = 1;
        otherRule.smtRules = {"recursion"};
        report.expect(!ProbeEvaluator(otherRule, "stack-buffer").encodes(),
                      "SMT evaluator: a rule outside --smt-rules builds no query");

        ctrace::stack::AnalysisConfig on;
        on.smtEnabled = 1;
        report.expect(ProbeEvaluator(on, "stack-buffer").encodes(),
                      "SMT evaluator: SMT on builds the query");
        return report.failures == 0;
    }

#ifdef CTRACE_STACK_ENABLE_Z3_BACKEND
    /// Z3 backend: a negative constant wider than 64 bits keeps its sign.
    bool testZ3WideNegativeConstant(TestReport& report)
    {
        using namespace ctrace::stack::analysis::smt;
        ConstraintIR ir;
        ir.symbols.push_back(SymbolInfo{.id = 1, .debugName = "x", .sourceToken = 0});
        const auto add = [&](ExprNode node)
        {
            ir.nodes.push_back(node);
            return static_cast<ExprId>(ir.nodes.size() - 1);
        };
        const ExprId x = add({.kind = ExprKind::Symbol, .symbol = 1, .bitWidth = 128});
        const ExprId minusOne = add({.kind = ExprKind::Constant, .constant = -1, .bitWidth = 128});
        const ExprId zero = add({.kind = ExprKind::Constant, .constant = 0, .bitWidth = 128});
        ir.assertions.push_back(
            add({.kind = ExprKind::Eq, .bitWidth = 1, .lhs = x, .rhs = minusOne}));
        ir.assertions.push_back(add({.kind = ExprKind::Sgt, .bitWidth = 1, .lhs = x, .rhs = zero}));

        SmtQuery query;
        query.ir = std::move(ir);
        query.timeoutMs = 1000;
        const SmtDecision decision =
            SolverOrchestrator(SolverOrchestratorConfig{.primaryBackend = "z3"}).solve(query);
        report.expect(decision.status == SmtStatus::Unsat,
                      "Z3 backend: -1 at 128 bits is negative (x == -1 && x > 0 is unsat)");
        return report.failures == 0;
    }

    /// Z3 backend: two symbols are two solver variables, even when they print the same. The
    /// memory model names every symbol of a variable `<name>@mem`, whatever its clobber.
    bool testZ3SymbolsWithOneNameStayApart(TestReport& report)
    {
        using namespace ctrace::stack::analysis::smt;
        ConstraintIR ir;
        ir.symbols.push_back(SymbolInfo{.id = 1, .debugName = "x@mem", .sourceToken = 0});
        ir.symbols.push_back(SymbolInfo{.id = 2, .debugName = "x@mem", .sourceToken = 0});
        const auto add = [&](ExprNode node)
        {
            ir.nodes.push_back(node);
            return static_cast<ExprId>(ir.nodes.size() - 1);
        };
        const ExprId before = add({.kind = ExprKind::Symbol, .symbol = 1, .bitWidth = 32});
        const ExprId after = add({.kind = ExprKind::Symbol, .symbol = 2, .bitWidth = 32});
        const ExprId zero = add({.kind = ExprKind::Constant, .constant = 0, .bitWidth = 32});
        const ExprId five = add({.kind = ExprKind::Constant, .constant = 5, .bitWidth = 32});
        ir.assertions.push_back(
            add({.kind = ExprKind::Eq, .bitWidth = 1, .lhs = before, .rhs = zero}));
        ir.assertions.push_back(
            add({.kind = ExprKind::Eq, .bitWidth = 1, .lhs = after, .rhs = five}));

        SmtQuery query;
        query.ir = std::move(ir);
        query.timeoutMs = 1000;
        const SmtDecision decision =
            SolverOrchestrator(SolverOrchestratorConfig{.primaryBackend = "z3"}).solve(query);
        report.expect(decision.status == SmtStatus::Sat,
                      "Z3 backend: two symbols with one name are two variables (x == 0, x' == 5)");
        return report.failures == 0;
    }
#endif

    /// Duplicate-if: GEP indices are compared as signed values, whatever their width. A C
    /// frontend uses one width per element type; IR from elsewhere may not.
    bool testDuplicateIfIndexWidths(const std::filesystem::path& repoRoot, TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        if (!loadModuleFromSource(repoRoot / "test/unit/duplicate_if_input.c", config, loaded,
                                  loadError))
        {
            report.expect(false,
                          "duplicate-if index widths setup: failed to load module: " + loadError);
            return false;
        }

        const auto analyzeAll = [&loaded]
        {
            return analyzeDuplicateIfConditions(*loaded.module,
                                                [](const llvm::Function&) { return true; });
        };
        report.expect(analyzeAll().size() == 1,
                      "duplicate-if: p[-1] tested twice is a duplicate condition");

        std::vector<llvm::GetElementPtrInst*> geps;
        for (llvm::Instruction& inst :
             llvm::instructions(*loaded.module->getFunction("same_element_twice")))
        {
            if (auto* gep = llvm::dyn_cast<llvm::GetElementPtrInst>(&inst))
                geps.push_back(gep);
        }
        report.expect(geps.size() == 2, "duplicate-if: each condition indexes p once");
        if (geps.size() != 2)
            return false;

        // i64 -1 becomes i32 -1: the same element, but not the same APInt word.
        geps[1]->setOperand(1, llvm::ConstantInt::getSigned(
                                   llvm::Type::getInt32Ty(loaded.module->getContext()), -1));
        report.expect(analyzeAll().size() == 1,
                      "duplicate-if: the same index as i64 and as i32 is the same element");
        return report.failures == 0;
    }

    /// ProgramPointRanges: an unsigned comparison bounds the unsigned reading of a value. The
    /// signed reading keeps that bound only where the two readings agree.
    bool testProgramPointRangesUnsignedReadings(const std::filesystem::path& repoRoot,
                                                TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        if (!loadModuleFromSource(repoRoot / "test/unit/int_range_unsigned_input.c", config, loaded,
                                  loadError))
        {
            report.expect(false, "unsigned readings setup: failed to load module: " + loadError);
            return false;
        }

        // The range of the index at the function's array access. The index is a cast of a
        // load, and the loaded slot is the key.
        const auto rangeAtAccess = [&loaded](const char* name,
                                             IntReading reading) -> std::optional<IntRange>
        {
            llvm::Function* fn = loaded.module->getFunction(name);
            if (!fn)
                return std::nullopt;
            for (llvm::Instruction& inst : llvm::instructions(*fn))
            {
                const auto* gep = llvm::dyn_cast<llvm::GetElementPtrInst>(&inst);
                const auto* cast =
                    gep ? llvm::dyn_cast<llvm::CastInst>(gep->getOperand(gep->getNumOperands() - 1))
                        : nullptr;
                const auto* load =
                    cast ? llvm::dyn_cast<llvm::LoadInst>(cast->getOperand(0)) : nullptr;
                if (!load)
                    continue;
                const FunctionFacts facts(*fn);
                const ProgramPointRanges ranges(*fn, facts);
                return ranges.at(load->getPointerOperand(), *gep, reading);
            }
            return std::nullopt;
        };
        const auto is = [](const std::optional<IntRange>& r, std::optional<long long> lower,
                           std::optional<long long> upper)
        {
            return r && r->hasLower == lower.has_value() && r->hasUpper == upper.has_value() &&
                   (!lower || r->lower == *lower) && (!upper || r->upper == *upper);
        };
        const auto unbounded = [](const std::optional<IntRange>& r)
        { return !r || (!r->hasLower && !r->hasUpper); };

        report.expect(is(rangeAtAccess("ugt_guard", IntReading::Signed), -9, 15),
                      "ProgramPointRanges: under (unsigned)i > 10u, i > -10 && i < 16 give "
                      "i in [-9, 15]");
        report.expect(is(rangeAtAccess("ult_guard", IntReading::Signed), 0, 15),
                      "ProgramPointRanges: (unsigned)i < 16u puts i in [0, 15]");
        report.expect(unbounded(rangeAtAccess("wide_ule_guard", IntReading::Signed)),
                      "ProgramPointRanges: (unsigned)i <= 0x80000000u gives no signed bound");
        report.expect(is(rangeAtAccess("unsigned_index", IntReading::Unsigned), 21, std::nullopt),
                      "ProgramPointRanges: u > 20u puts the unsigned reading of u at 21 or more");
        report.expect(unbounded(rangeAtAccess("unsigned_index", IntReading::Signed)),
                      "ProgramPointRanges: u > 20u gives no bound on the signed reading of u");
        report.expect(is(rangeAtAccess("signed_guard_unsigned_index", IntReading::Unsigned), 21,
                         std::nullopt),
                      "ProgramPointRanges: (int)u > 20 also bounds the unsigned reading of u");
        report.expect(is(rangeAtAccess("unsigned_read_of_signed_guard", IntReading::Unsigned), 0,
                         4294967295LL),
                      "ProgramPointRanges: under i <= 20, (unsigned)i may be any 32-bit value");
        return report.failures == 0;
    }

    /// Tags of rule @p rule in the SARIF log @p sarif, or std::nullopt when the rule is absent.
    std::optional<std::vector<std::string>> sarifRuleTags(const std::string& sarif,
                                                          llvm::StringRef rule)
    {
        llvm::Expected<llvm::json::Value> parsed = llvm::json::parse(sarif);
        if (!parsed)
        {
            llvm::consumeError(parsed.takeError());
            return std::nullopt;
        }
        const llvm::json::Object* root = parsed->getAsObject();
        const llvm::json::Array* runs = root ? root->getArray("runs") : nullptr;
        const llvm::json::Object* run = runs && !runs->empty() ? (*runs)[0].getAsObject() : nullptr;
        const llvm::json::Object* tool = run ? run->getObject("tool") : nullptr;
        const llvm::json::Object* driver = tool ? tool->getObject("driver") : nullptr;
        const llvm::json::Array* rules = driver ? driver->getArray("rules") : nullptr;
        if (!rules)
            return std::nullopt;
        for (const llvm::json::Value& entry : *rules)
        {
            const llvm::json::Object* object = entry.getAsObject();
            if (!object || object->getString("id") != rule)
                continue;
            std::vector<std::string> tags;
            if (const llvm::json::Object* properties = object->getObject("properties"))
            {
                if (const llvm::json::Array* list = properties->getArray("tags"))
                {
                    for (const llvm::json::Value& tag : *list)
                    {
                        if (const std::optional<llvm::StringRef> text = tag.getAsString())
                            tags.push_back(text->str());
                    }
                }
            }
            return tags;
        }
        return std::nullopt;
    }

    /// SARIF: a rule lists every CWE of its diagnostics in the run, whatever their order.
    bool testSarifRuleCweTags(TestReport& report)
    {
        const auto diagnostic = [](const char* rule, const char* cwe)
        {
            ctrace::stack::Diagnostic d;
            d.ruleId = rule;
            d.cweId = cwe;
            d.filePath = "demo.c";
            d.line = 1;
            d.column = 1;
            d.message = rule;
            return d;
        };

        ctrace::stack::AnalysisResult readFirst;
        readFirst.diagnostics = {diagnostic("StackBufferOverflow", "CWE-125"),
                                 diagnostic("StackBufferOverflow", "CWE-121"),
                                 diagnostic("StackBufferOverflow", "CWE-125"),
                                 diagnostic("CommandInjection.NonLiteralCommand", "CWE-78")};
        ctrace::stack::AnalysisResult writeFirst;
        writeFirst.diagnostics = {diagnostic("StackBufferOverflow", "CWE-121"),
                                  diagnostic("StackBufferOverflow", "CWE-125"),
                                  diagnostic("CommandInjection.NonLiteralCommand", "CWE-78")};

        // Only the CWE tags: a rule may carry others (the security tag).
        const auto cweTags = [](const ctrace::stack::AnalysisResult& result, llvm::StringRef rule)
        {
            std::optional<std::vector<std::string>> tags =
                sarifRuleTags(ctrace::stack::toSarif(result, "demo.c"), rule);
            if (tags)
                std::erase_if(*tags, [](const std::string& tag)
                              { return !llvm::StringRef(tag).starts_with("external/cwe/"); });
            return tags;
        };

        const std::vector<std::string> both{"external/cwe/cwe-121", "external/cwe/cwe-125"};
        report.expect(cweTags(readFirst, "StackBufferOverflow") == both,
                      "SARIF: a rule lists every CWE of its diagnostics, sorted, once each");
        report.expect(cweTags(writeFirst, "StackBufferOverflow") == both,
                      "SARIF: the CWE tags of a rule do not depend on diagnostic order");
        report.expect(cweTags(readFirst, "CommandInjection.NonLiteralCommand") ==
                          std::vector<std::string>{"external/cwe/cwe-078"},
                      "SARIF: CWE tags are zero-padded to three digits");
        return report.failures == 0;
    }

    /// Properties of rule @p rule in the SARIF log @p sarif (empty when it has none), or
    /// std::nullopt when the rule is absent.
    std::optional<llvm::json::Object> sarifRuleProperties(const std::string& sarif,
                                                          llvm::StringRef rule)
    {
        llvm::Expected<llvm::json::Value> parsed = llvm::json::parse(sarif);
        if (!parsed)
        {
            llvm::consumeError(parsed.takeError());
            return std::nullopt;
        }
        const llvm::json::Object* root = parsed->getAsObject();
        const llvm::json::Array* runs = root ? root->getArray("runs") : nullptr;
        const llvm::json::Object* run = runs && !runs->empty() ? (*runs)[0].getAsObject() : nullptr;
        const llvm::json::Object* tool = run ? run->getObject("tool") : nullptr;
        const llvm::json::Object* driver = tool ? tool->getObject("driver") : nullptr;
        const llvm::json::Array* rules = driver ? driver->getArray("rules") : nullptr;
        if (!rules)
            return std::nullopt;
        for (const llvm::json::Value& entry : *rules)
        {
            const llvm::json::Object* object = entry.getAsObject();
            if (!object || object->getString("id") != rule)
                continue;
            const llvm::json::Object* properties = object->getObject("properties");
            return properties ? *properties : llvm::json::Object{};
        }
        return std::nullopt;
    }

    /// Every rule id the emitters can give a diagnostic, read from their sources so that a new
    /// rule cannot go undescribed unnoticed: the explicit ids, the const-parameter variants, the
    /// clang classifications, and the error code names, which a diagnostic without an explicit
    /// id takes.
    std::set<std::string> emittableRuleIds(const std::filesystem::path& repoRoot)
    {
        std::set<std::string> ids;
        const auto read = [&](const char* source) -> std::string
        {
            llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer =
                llvm::MemoryBuffer::getFile((repoRoot / source).string());
            return buffer ? (*buffer)->getBuffer().str() : std::string();
        };
        // The literal after each occurrence of `marker`, up to its closing quote.
        const auto literalsAfter =
            [&ids](const std::string& text, llvm::StringRef marker, const std::string& prefix = {})
        {
            for (std::size_t at = text.find(marker.str()); at != std::string::npos;
                 at = text.find(marker.str(), at + 1))
            {
                const std::size_t start = at + marker.size();
                const std::size_t end = text.find('"', start);
                if (end != std::string::npos)
                    ids.insert(prefix + text.substr(start, end - start));
            }
        };
        const std::string emitter = read("src/analyzer/DiagnosticEmitter.cpp");
        literalsAfter(emitter, "ruleId(\"");
        literalsAfter(emitter, "ruleId = \"");
        // `subLabel = "Pointer"`, and both arms of `subLabel = cond ? "A" : "B"`.
        for (std::size_t at = emitter.find("subLabel ="); at != std::string::npos;
             at = emitter.find("subLabel =", at + 1))
        {
            const std::string statement = emitter.substr(at, emitter.find(';', at) - at);
            literalsAfter(statement, "\"", "ConstParameterNotModified.");
        }
        literalsAfter(read("src/analysis/FrontendDiagnostics.cpp"), "Classification{\"");
        for (const std::string_view name :
             ctrace::stack::EnumTraits<ctrace::stack::DescriptiveErrorCode>::names)
        {
            if (name != "None")
                ids.insert(std::string(name));
        }
        // literalsAfter("\"") also collects the closing quote of each literal as an opening
        // one: keep the ids, which are the literals, not what lies between them.
        std::erase_if(ids,
                      [](const std::string& id)
                      {
                          return id.empty() || id.find_first_of(" ?:;") != std::string::npos ||
                                 id == "ConstParameterNotModified.";
                      });
        return ids;
    }

    /// The rule @p rule of the SARIF log @p sarif, or std::nullopt when it is absent.
    std::optional<llvm::json::Object> sarifRule(const std::string& sarif, llvm::StringRef rule)
    {
        llvm::Expected<llvm::json::Value> parsed = llvm::json::parse(sarif);
        if (!parsed)
        {
            llvm::consumeError(parsed.takeError());
            return std::nullopt;
        }
        const llvm::json::Object* root = parsed->getAsObject();
        const llvm::json::Array* runs = root ? root->getArray("runs") : nullptr;
        const llvm::json::Object* run = runs && !runs->empty() ? (*runs)[0].getAsObject() : nullptr;
        const llvm::json::Object* tool = run ? run->getObject("tool") : nullptr;
        const llvm::json::Object* driver = tool ? tool->getObject("driver") : nullptr;
        const llvm::json::Array* rules = driver ? driver->getArray("rules") : nullptr;
        for (const llvm::json::Value& entry : rules ? *rules : llvm::json::Array{})
        {
            const llvm::json::Object* object = entry.getAsObject();
            if (object && object->getString("id") == rule)
                return *object;
        }
        return std::nullopt;
    }

    /// SARIF: a consumer such as GitHub code scanning explains a finding from its rule, so every
    /// rule the analyzer can report carries a title other than its id and a description.
    bool testEveryRuleIsDescribed(const std::filesystem::path& repoRoot, TestReport& report)
    {
        const std::set<std::string> ids = emittableRuleIds(repoRoot);
        report.expect(ids.count("StackBufferOverflow") && ids.count("Recursion.Unconditional") &&
                          ids.count("ConstParameterNotModified.ReferenceRvaluePreferValue") &&
                          ids.count("FormatString.NonLiteral"),
                      "SARIF: the rule ids are read from the emitters' sources");
        for (const std::string& id : ids)
        {
            ctrace::stack::Diagnostic d;
            d.ruleId = id;
            d.filePath = "demo.c";
            d.line = 1;
            d.column = 1;
            d.message = "m";
            ctrace::stack::AnalysisResult result;
            result.diagnostics = {d};
            const std::optional<llvm::json::Object> rule =
                sarifRule(ctrace::stack::toSarif(result, "demo.c"), id);
            const auto text = [&rule](llvm::StringRef key) -> llvm::StringRef
            {
                const llvm::json::Object* message = rule ? rule->getObject(key) : nullptr;
                return message ? message->getString("text").value_or("") : "";
            };
            report.expect(rule && !text("shortDescription").empty() &&
                              text("shortDescription") != id && !text("fullDescription").empty(),
                          "SARIF: rule " + id + " has a title and a description");
        }
        return report.failures == 0;
    }

    /// SARIF: every CWE the diagnostics report has a security severity, so the rules that report
    /// it are security rules; dead code (CWE-561), a quality issue for CodeQL, is the exception.
    /// The CWEs are read from the emitters' sources, so a new one cannot be left unscored
    /// unnoticed.
    bool testEveryReportedCweIsScored(const std::filesystem::path& repoRoot, TestReport& report)
    {
        std::set<std::string> cwes;
        for (const char* source :
             {"src/analyzer/DiagnosticEmitter.cpp", "src/analysis/FrontendDiagnostics.cpp"})
        {
            llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer =
                llvm::MemoryBuffer::getFile((repoRoot / source).string());
            if (!buffer)
                continue;
            const llvm::StringRef text = (*buffer)->getBuffer();
            for (std::size_t at = text.find("\"CWE-"); at != llvm::StringRef::npos;
                 at = text.find("\"CWE-", at + 1))
            {
                cwes.insert(text.substr(at + 1).take_until([](char c) { return c == '"'; }).str());
            }
        }
        report.expect(cwes.count("CWE-121") && cwes.count("CWE-134"),
                      "SARIF: the CWEs of both emitters are read from their sources");

        const auto severity = [](const std::string& rule, const std::string& cwe)
        {
            ctrace::stack::Diagnostic d;
            d.ruleId = rule;
            d.cweId = cwe;
            d.filePath = "demo.c";
            d.line = 1;
            d.column = 1;
            d.message = rule;
            ctrace::stack::AnalysisResult result;
            result.diagnostics = {d};
            const std::optional<llvm::json::Object> properties =
                sarifRuleProperties(ctrace::stack::toSarif(result, "demo.c"), rule);
            const std::optional<llvm::StringRef> score =
                properties ? properties->getString("security-severity") : std::nullopt;
            return score ? score->str() : std::string();
        };

        std::string wrong;
        for (const std::string& cwe : cwes)
        {
            if (severity("Rule", cwe).empty() != (cwe == "CWE-561"))
                wrong += " " + cwe;
        }
        report.expect(wrong.empty(),
                      "SARIF: every reported CWE but dead code (CWE-561) has a security severity" +
                          (wrong.empty() ? std::string() : " (wrong:" + wrong + ")"));
        report.expect(
            severity("Recursion.Unconditional", "CWE-674") == "7.5",
            "SARIF: an unconditional recursion (CWE-674) scores 7.5, as an infinite loop");
        return report.failures == 0;
    }

    /// SARIF: GitHub code scanning ranks the alerts of a rule by its security-severity when the
    /// rule has the security tag. A rule gets both from its scored CWEs, and a hint gets neither.
    bool testSarifSecuritySeverity(TestReport& report)
    {
        const auto diagnostic = [](const char* rule, const char* cwe)
        {
            ctrace::stack::Diagnostic d;
            d.ruleId = rule;
            d.cweId = cwe;
            d.filePath = "demo.c";
            d.line = 1;
            d.column = 1;
            d.message = rule;
            return d;
        };

        ctrace::stack::AnalysisResult result;
        result.diagnostics = {
            diagnostic("StackBufferOverflow", "CWE-121"),
            diagnostic("ConstParameterNotModified.Pointer", ""),
            // The highest score (CWE-457, 7.8) is neither the first CWE nor
            // the last: CWE-200 scores 6.5 and CWE-685 5.0.
            diagnostic("MixedCwes", "CWE-685"), diagnostic("MixedCwes", "CWE-457"),
            diagnostic("MixedCwes", "CWE-200"), diagnostic("DuplicateIfCondition", "CWE-561")};
        const std::string sarif = ctrace::stack::toSarif(result, "demo.c");

        const auto hasSecurityTag = [](const llvm::json::Object& properties)
        {
            const llvm::json::Array* tags = properties.getArray("tags");
            return tags &&
                   llvm::any_of(*tags, [](const llvm::json::Value& tag)
                                { return tag.getAsString() == llvm::StringRef("security"); });
        };
        const auto isSecurityRule = [&](llvm::StringRef rule, llvm::StringRef score)
        {
            const std::optional<llvm::json::Object> properties = sarifRuleProperties(sarif, rule);
            return properties && hasSecurityTag(*properties) &&
                   properties->getString("security-severity") == score;
        };
        const auto isPlainRule = [&](llvm::StringRef rule)
        {
            const std::optional<llvm::json::Object> properties = sarifRuleProperties(sarif, rule);
            return properties && !hasSecurityTag(*properties) &&
                   !properties->get("security-severity");
        };

        report.expect(isSecurityRule("StackBufferOverflow", "9.3"),
                      "SARIF: a rule with a scored CWE has the security tag and its score");
        report.expect(isPlainRule("ConstParameterNotModified.Pointer"),
                      "SARIF: a hint rule has neither the security tag nor a score");
        report.expect(isSecurityRule("MixedCwes", "7.8"),
                      "SARIF: a rule takes the highest score of its CWEs");
        report.expect(isPlainRule("DuplicateIfCondition"),
                      "SARIF: a CWE without a score (dead code) does not make a security rule");
        return report.failures == 0;
    }
} // namespace

namespace
{
    /// An analysis that exhausts its budget reports an Info note under a rule of its own, with
    /// no CWE. Under the rule of the findings, code scanning would show the note as a security
    /// alert with the findings' severity.
    bool testAnalysisIncompleteNotesHaveTheirOwnRules(TestReport& report)
    {
        using namespace ctrace::stack::analysis;

        UninitializedLocalReadIssue read;
        read.funcName = "reads";
        read.varName = "v";
        read.line = 3;
        read.column = 5;
        UninitializedLocalReadIssue readBudget = read;
        readBudget.kind = UninitializedLocalIssueKind::AnalysisIncomplete;
        readBudget.calleeName = "8/4"; // "<iterations>/<blocks>" for this kind

        ResourceLifetimeIssue leak;
        leak.funcName = "leaks";
        leak.resourceKind = "FILE";
        leak.handleName = "fp";
        ResourceLifetimeIssue leakBudget = leak;
        leakBudget.kind = ResourceLifetimeIssueKind::AnalysisIncomplete;

        ctrace::stack::AnalysisResult result;
        ctrace::stack::analyzer::appendUninitializedLocalReadDiagnostics(result,
                                                                         {read, readBudget});
        ctrace::stack::analyzer::appendResourceLifetimeDiagnostics(result, {leak, leakBudget});

        std::set<std::string> noteRules;
        for (const ctrace::stack::Diagnostic& diag : result.diagnostics)
        {
            if (diag.message.find("did not converge") != std::string::npos)
                noteRules.insert(diag.ruleId);
        }
        report.expect(noteRules ==
                          std::set<std::string>{"UninitializedLocalRead.AnalysisIncomplete",
                                                "ResourceLifetime.AnalysisIncomplete"},
                      "AnalysisIncomplete: each note has its own rule");

        // Whether the SARIF rule has the security tag, or std::nullopt when the rule is absent.
        const std::string sarif = ctrace::stack::toSarif(result, "demo.c");
        const auto securityTag = [&sarif](llvm::StringRef rule) -> std::optional<bool>
        {
            const std::optional<llvm::json::Object> properties = sarifRuleProperties(sarif, rule);
            if (!properties)
                return std::nullopt;
            const llvm::json::Array* tags = properties->getArray("tags");
            return tags &&
                   llvm::any_of(*tags, [](const llvm::json::Value& tag)
                                { return tag.getAsString() == llvm::StringRef("security"); });
        };
        report.expect(securityTag("UninitializedLocalRead") == true &&
                          securityTag("ResourceLifetime.MissingRelease") == true,
                      "AnalysisIncomplete: the findings' rules stay security rules");
        report.expect(securityTag("UninitializedLocalRead.AnalysisIncomplete") == false &&
                          securityTag("ResourceLifetime.AnalysisIncomplete") == false,
                      "AnalysisIncomplete: the notes' rules are not security rules");
        return report.failures == 0;
    }

    std::optional<long long> returnedConstant(const llvm::Module& module, llvm::StringRef function)
    {
        const llvm::Function* defined = module.getFunction(function);
        if (defined == nullptr)
            return std::nullopt;
        for (const llvm::BasicBlock& block : *defined)
        {
            const auto* ret = llvm::dyn_cast<llvm::ReturnInst>(block.getTerminator());
            if (ret == nullptr)
                continue;
            if (const auto* value =
                    llvm::dyn_cast_or_null<llvm::ConstantInt>(ret->getReturnValue()))
                return value->getSExtValue();
        }
        return std::nullopt;
    }

    /// A `.ll` given as input is parsed from its text by the run that fills the compile IR
    /// cache, and from the bitcode of its cache entry by the next run. Analyses walk the uses of
    /// a value, and can keep the first match, stop on a budget or report in the order of the
    /// walk: the module read from the cache must list each value's uses in the order the module
    /// parsed from the text does.
    ///
    /// `callee` is declared after its two callers, as Clang prints declarations. The text parser
    /// meets its uses before its declaration; a bitcode reader knows every function before it
    /// reads a body, and lists the callers another way unless it is told the order. The last
    /// load checks it, on the entry written again without that order: it also shows that a load
    /// reads the entry.
    ///
    /// An entry without the order is what a build of the cache schema v4 wrote. Recorded under
    /// that schema, it must not be reused: the load parses the text and writes the entry again.
    bool testCompileIRCacheKeepsUseOrderOfIRInput(TestReport& report)
    {
        char rootTemplate[] = "/tmp/ctrace-ir-use-order-XXXXXX";
        if (mkdtemp(rootTemplate) == nullptr)
        {
            report.expect(false, "Compile IR cache of a .ll input: no temporary directory");
            return false;
        }
        const std::filesystem::path root(rootTemplate);
        const std::filesystem::path source = root / "callers.ll";
        std::ofstream(source) << "define i32 @first(i32 %x) {\n"
                                 "  %r = call i32 @callee(i32 %x)\n"
                                 "  ret i32 %r\n"
                                 "}\n"
                                 "\n"
                                 "define i32 @second(i32 %x) {\n"
                                 "  %r = call i32 @callee(i32 %x)\n"
                                 "  ret i32 %r\n"
                                 "}\n"
                                 "\n"
                                 "declare i32 @callee(i32)\n";

        ctrace::stack::AnalysisConfig config;
        config.compileIRCacheDir = (root / "cache").string();
        const auto load = [&](LoadedModule& out)
        {
            llvm::SMDiagnostic err;
            out.module = ctrace::stack::analysis::detail::loadModuleForAnalysis(
                             source.string(), config, out.context, err, "known")
                             .module;
            return out.module != nullptr;
        };
        // The functions that call `callee`, in the order of its use list.
        const auto callers = [](const llvm::Module& module)
        {
            std::vector<std::string> names;
            if (const llvm::Function* callee = module.getFunction("callee"))
            {
                for (const llvm::User* user : callee->users())
                {
                    if (const auto* call = llvm::dyn_cast<llvm::CallBase>(user))
                        names.push_back(call->getFunction()->getName().str());
                }
            }
            return names;
        };

        LoadedModule parsed;
        std::filesystem::path entry;
        if (load(parsed))
        {
            std::error_code ec;
            for (const auto& file : std::filesystem::directory_iterator(root / "cache", ec))
            {
                if (file.path().extension() == ".bc")
                    entry = file.path();
            }
        }
        report.expect(
            !entry.empty(),
            "Compile IR cache of a .ll input: the first load writes the module's bitcode");
        LoadedModule cached;
        if (entry.empty() || !load(cached))
        {
            report.expect(false, "Compile IR cache of a .ll input: the second load gives a module");
            std::filesystem::remove_all(root);
            return false;
        }

        const std::vector<std::string> expected = callers(*parsed.module);
        report.expect(expected.size() == 2,
                      "Compile IR cache of a .ll input: the parsed text lists the two callers");
        report.expect(callers(*cached.module) == expected,
                      "Compile IR cache of a .ll input: the module read from the cache lists the "
                      "callers of a function as the parsed text does");

        {
            std::error_code ec;
            llvm::raw_fd_ostream bitcode(entry.string(), ec);
            if (!ec)
                llvm::WriteBitcodeToFile(*parsed.module, bitcode);
        }
        LoadedModule unordered;
        report.expect(load(unordered) && callers(*unordered.module) != expected,
                      "Compile IR cache of a .ll input: an entry written without the order of "
                      "uses lists the callers another way");

        // The schema the entry records, which becomes `replacement` when one is given.
        const std::filesystem::path meta = std::filesystem::path(entry).replace_extension(".json");
        const auto schema = [&](const char* replacement) -> std::string
        {
            std::ostringstream text;
            text << std::ifstream(meta).rdbuf();
            llvm::Expected<llvm::json::Value> record = llvm::json::parse(text.str());
            if (!record)
            {
                llvm::consumeError(record.takeError());
                return {};
            }
            llvm::json::Object* object = record->getAsObject();
            if (object == nullptr)
                return {};
            const std::string recorded = object->getString("schema").value_or("").str();
            if (replacement != nullptr)
            {
                (*object)["schema"] = replacement;
                std::string written;
                llvm::raw_string_ostream out(written);
                out << *record;
                out.flush();
                std::ofstream(meta, std::ios::trunc) << written;
            }
            return recorded;
        };
        const std::string current = schema("compile-ir-cache-v4");
        LoadedModule rebuilt;
        report.expect(load(rebuilt) && callers(*rebuilt.module) == expected,
                      "Compile IR cache of a .ll input: an entry of the schema that held no "
                      "order is not reused");
        report.expect(!current.empty() && schema(nullptr) == current,
                      "Compile IR cache of a .ll input: the load writes that entry again, under "
                      "the current schema");

        std::filesystem::remove_all(root);
        return report.failures == 0;
    }

    /// The compile IR cache records the coretrace-compiler revision of the build. A build that
    /// does not know it (coretrace-compiler.cmake) must neither read the cache, whose entries
    /// could come from any compiler, nor write it, with entries no build could check.
    ///
    /// An entry is written by a build of revision "known", then changed to return 7 where the
    /// source returns 42. Recorded as revision "other", it is reused by a build of "other": it
    /// is otherwise valid. Recorded with no revision, a build without one must still compile
    /// the source, and leave the cache as it was. Over an empty cache, it must write nothing.
    bool testCompileIRCacheWithoutCompilerRevision(TestReport& report)
    {
        char rootTemplate[] = "/tmp/ctrace-compile-ir-XXXXXX";
        if (mkdtemp(rootTemplate) == nullptr)
        {
            report.expect(false, "Compile IR cache without revision: no temporary directory");
            return false;
        }
        const std::filesystem::path root(rootTemplate);
        const std::filesystem::path source = root / "value.c";
        std::ofstream(source) << "int value(void) { return 42; }\n";

        ctrace::stack::AnalysisConfig config;
        config.compileIRFormat = ctrace::stack::CompileIRFormat::LL;
        const auto load = [&](const std::filesystem::path& cache,
                              llvm::StringRef revision) -> std::optional<long long>
        {
            config.compileIRCacheDir = cache.string();
            llvm::LLVMContext context;
            llvm::SMDiagnostic err;
            const ctrace::stack::analysis::ModuleLoadResult loaded =
                ctrace::stack::analysis::detail::loadModuleForAnalysis(source.string(), config,
                                                                       context, err, revision);
            if (!loaded.module)
                return std::nullopt;
            return returnedConstant(*loaded.module, "value");
        };
        // Every file of the cache, with its contents.
        const auto contents = [](const std::filesystem::path& cache)
        {
            std::map<std::string, std::string> files;
            std::error_code ec;
            for (const auto& entry : std::filesystem::directory_iterator(cache, ec))
            {
                std::ostringstream text;
                text << std::ifstream(entry.path(), std::ios::binary).rdbuf();
                files[entry.path().filename().string()] = text.str();
            }
            return files;
        };
        const auto record = [](const std::filesystem::path& meta, llvm::StringRef revision)
        {
            std::ostringstream text;
            text << std::ifstream(meta).rdbuf();
            llvm::Expected<llvm::json::Value> parsed = llvm::json::parse(text.str());
            if (!parsed)
            {
                llvm::consumeError(parsed.takeError());
                return false;
            }
            llvm::json::Object* object = parsed->getAsObject();
            if (object == nullptr)
                return false;
            (*object)["coretraceCompiler"] = revision.str();
            std::string written;
            llvm::raw_string_ostream out(written);
            out << *parsed;
            out.flush();
            std::ofstream(meta, std::ios::trunc) << written;
            return true;
        };

        const std::filesystem::path cache = root / "cache";
        report.expect(load(cache, "known") == 42,
                      "Compile IR cache: a build of a known revision compiles the source");
        std::filesystem::path meta;
        std::string recordedRevision = "<none>";
        for (const auto& [name, text] : contents(cache))
        {
            if (!llvm::StringRef(name).ends_with(".json"))
                continue;
            meta = cache / name;
            llvm::Expected<llvm::json::Value> parsed = llvm::json::parse(text);
            if (!parsed)
            {
                llvm::consumeError(parsed.takeError());
                continue;
            }
            if (const llvm::json::Object* object = parsed->getAsObject())
                if (const auto revision = object->getString("coretraceCompiler"))
                    recordedRevision = revision->str();
        }
        report.expect(recordedRevision == "known",
                      "Compile IR cache: the entry records the build's revision (" +
                          recordedRevision + ")");
        report.expect(!meta.empty(),
                      "Compile IR cache: a build of a known revision writes an entry");
        if (meta.empty())
        {
            std::filesystem::remove_all(root);
            return false;
        }

        const std::filesystem::path ir = std::filesystem::path(meta).replace_extension(".ll");
        std::string irText = contents(cache)[ir.filename().string()];
        const std::size_t at = irText.find("ret i32 42");
        if (at != std::string::npos)
            irText.replace(at, std::string("ret i32 42").size(), "ret i32 7");
        std::ofstream(ir, std::ios::trunc) << irText;
        report.expect(record(meta, "other") && load(cache, "other") == 7,
                      "Compile IR cache: the changed entry is reused by a build of its revision");

        report.expect(record(meta, ""), "Compile IR cache: the entry now records no revision");
        const std::map<std::string, std::string> before = contents(cache);
        report.expect(load(cache, "") == 42,
                      "Compile IR cache: a build without revision does not read the cache");
        report.expect(contents(cache) == before,
                      "Compile IR cache: a build without revision leaves the cache as it was");

        const std::filesystem::path empty = root / "empty-cache";
        report.expect(load(empty, "") == 42 && contents(empty).empty(),
                      "Compile IR cache: a build without revision writes no entry");

        std::filesystem::remove_all(root);
        return report.failures == 0;
    }

    /// resolveParameterDebugBinding: each parameter gets its own type, and its position among the
    /// parameters the source declares. The others are artificial: `this`, the vtt that the
    /// base-object constructor (C2) of a class with a virtual base takes, is_most_derived under the
    /// Microsoft ABI, a block's descriptor.
    bool testParameterDebugBinding(const std::filesystem::path& repoRoot, TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const auto describe = [](const llvm::Function& F)
        {
            std::vector<std::string> parameters;
            for (const llvm::Argument& Arg : F.args())
            {
                const ParameterDebugBinding binding = resolveParameterDebugBinding(F, Arg);
                std::string text = binding.name + ": ";
                if (binding.isArtificial)
                {
                    text += "artificial";
                }
                else if (!binding.type)
                {
                    text += "no type";
                }
                else if (const auto* pointer = llvm::dyn_cast<llvm::DIDerivedType>(binding.type))
                {
                    const llvm::DIType* pointee = pointer->getBaseType();
                    text += (pointee ? pointee->getName().str() : "?") + " *";
                }
                else
                {
                    text += binding.type->getName().str();
                }
                text += ", source " +
                        (binding.sourceIndex ? std::to_string(*binding.sourceIndex) : "none");
                parameters.push_back(text);
            }
            return parameters;
        };
        const auto check = [&](const LoadedModule& loaded, const char* symbol,
                               const std::vector<std::string>& expected)
        {
            const llvm::Function* F = loaded.module->getFunction(symbol);
            const std::vector<std::string> actual = F ? describe(*F) : std::vector<std::string>{};
            std::string text;
            for (const std::string& parameter : actual)
                text += " [" + parameter + "]";
            report.expect(actual == expected,
                          std::string("ParameterDebugBinding: ") + symbol + text);
        };
        const auto load =
            [&](const char* input, std::vector<std::string> compileArgs, LoadedModule& out)
        {
            ctrace::stack::AnalysisConfig config;
            config.extraCompileArgs = std::move(compileArgs);
            std::string loadError;
            if (loadModuleFromSource(repoRoot / "test/unit" / input, config, out, loadError))
                return true;
            report.expect(false,
                          "ParameterDebugBinding setup: failed to load module: " + loadError);
            return false;
        };

        LoadedModule itanium;
        LoadedModule microsoft;
        LoadedModule blocks;
        LoadedModule unestablished;
        LoadedModule optimized;
        if (!load("parameter_binding_input.cpp", {"-std=c++23"}, itanium) ||
            !load("parameter_binding_input.cpp", {"-std=c++23", "--target=x86_64-pc-windows-msvc"},
                  microsoft) ||
            !load("parameter_binding_block_input.c", {"-fblocks"}, blocks) ||
            !load("parameter_binding_unknown_input.ll", {}, unestablished) ||
            !load("parameter_binding_o2_input.ll", {}, optimized))
            return false;
        check(itanium, "_Z13free_functionPiPd", {"a: int *, source 0", "b: double *, source 1"});
        check(itanium, "_ZN6Reader3sumEPiPd",
              {"this: artificial, source none", "p: int *, source 0", "q: double *, source 1"});
        check(itanium, "_ZN6ReaderC1EPiPd",
              {"this: artificial, source none", "x: int *, source 0", "y: double *, source 1"});
        check(itanium, "_ZN6ReaderC2EPiPd",
              {"this: artificial, source none", "vtt: artificial, source none",
               "x: int *, source 0", "y: double *, source 1"});
        check(itanium, "_ZNH6Picker4pickERKS_Pi",
              {"self: artificial, source 0", "p: int *, source 1"});
        check(microsoft, "??0Reader@@QEAA@PEAHPEAN@Z",
              {"this: artificial, source none", "x: int *, source 0", "y: double *, source 1",
               "is_most_derived: artificial, source none"});
        check(blocks, "__use_block_block_invoke",
              {".block_descriptor: artificial, source none", "x: int *, source 0",
               "y: double *, source 1"});
        // A variadic function's debug type ends with a null entry for `...`, which no parameter
        // takes; an empty parameter takes no IR argument, but keeps its debug declaration.
        check(itanium, "_ZN7VarargsC2EPiPdz",
              {"this: artificial, source none", "vtt: artificial, source none",
               "x: int *, source 0", "y: double *, source 1"});
        check(microsoft, "??0Varargs@@QEAA@PEAHPEANZZ",
              {"this: artificial, source none", "is_most_derived: artificial, source none",
               "x: int *, source 0", "y: double *, source 1"});
        check(itanium, "_ZN6TaggedC2EPi3Tag",
              {"this: artificial, source none", "vtt: artificial, source none",
               "x: int *, source 0"});
        check(itanium, "_Z8make_bigPiz",
              {"agg.result: artificial, source none", "p: int *, source 0"});

        // A declaration's type is kept; without one, the debug type serves only where its
        // entries are established.
        check(unestablished, "ambiguous_typed",
              {"hidden: artificial, source none", "x: double *, source 0"});
        check(unestablished, "ambiguous_untyped",
              {"hidden: artificial, source none", "x: no type, source 0"});
        check(unestablished, "established_untyped", {"x: double *, source 0"});

        // The empty parameter comes first: x is the second parameter the source declares.
        check(itanium, "_ZN8TagFirstC2E3TagPi",
              {"this: artificial, source none", "vtt: artificial, source none",
               "x: int *, source 1"});

        // Optimized code spills nothing: each argument is bound through its own debug records.
        check(optimized, "_ZN8VariadicC2EPiPdz",
              {"this: artificial, source none", "vtt: artificial, source none",
               "v: int *, source none", "w: double *, source none"});
        check(optimized, "split_variadic",
              {"p: int *, source none", "s: Pair, source none", "s: Pair, source none"});

        // Under the Microsoft ABI the hidden return argument comes after `this`: it has no type,
        // so it carries no const contract.
        if (const llvm::Function* make =
                microsoft.module->getFunction("?make@Maker@@QEBA?AUBig@@PEAH@Z"))
        {
            const ParameterDebugBinding hiddenReturn =
                resolveParameterDebugBinding(*make, *make->getArg(1));
            report.expect(hiddenReturn.isArtificial && !hiddenReturn.type,
                          "ParameterDebugBinding: the Microsoft ABI's hidden return argument has "
                          "no type");
        }
        else
        {
            report.expect(false,
                          "ParameterDebugBinding: ?make@Maker@@QEBA?AUBig@@PEAH@Z is missing");
        }

        // What the rule displays for x does not depend on the constructor variant.
        const llvm::Function* complete = itanium.module->getFunction("_ZN6ReaderC1EPiPd");
        const llvm::Function* base = itanium.module->getFunction("_ZN6ReaderC2EPiPd");
        if (complete && base)
        {
            const ParameterDebugBinding inComplete =
                resolveParameterDebugBinding(*complete, *complete->getArg(1));
            const ParameterDebugBinding inBase =
                resolveParameterDebugBinding(*base, *base->getArg(2));
            report.expect(inComplete.name == inBase.name && inComplete.type == inBase.type &&
                              inComplete.line == inBase.line &&
                              inComplete.column == inBase.column &&
                              inComplete.confidence == inBase.confidence,
                          "ParameterDebugBinding: x binds alike in C1 and C2");
        }
        return report.failures == 0;
    }
    /// A loop whose two pointer PHIs take each other's value, as mem2reg leaves optimized code:
    /// a cycle through PHIs. Both analyses that use the resolver must find the array through it.
    bool testStackBufferPhiCycle(const std::filesystem::path& repoRoot, TestReport& report)
    {
        using namespace ctrace::stack::analysis;
        const ctrace::stack::AnalysisConfig config;
        LoadedModule loaded;
        std::string loadError;
        if (!loadModuleFromSource(repoRoot / "test/unit/alias_phi_cycle_input.ll", config, loaded,
                                  loadError))
        {
            report.expect(false,
                          "stack-buffer PHI cycle setup: failed to load module: " + loadError);
            return false;
        }
        const auto all = [](const llvm::Function&) { return true; };

        std::map<std::uint64_t, std::string> pathByIndex;
        for (const StackBufferOverflowIssue& issue :
             analyzeStackBufferOverflows(*loaded.module, all, config))
        {
            if (issue.indexIsConstant && issue.varName == "buf")
                pathByIndex[issue.indexOrUpperBound] = issue.aliasPath;
        }
        report.expect(pathByIndex.size() == 2 && pathByIndex[20] == "buf -> start -> p" &&
                          pathByIndex[21] == "buf -> start -> q",
                      "StackBufferOverflow: each PHI of a cycle resolves to the array through "
                      "its decay");

        const std::vector<MultipleStoreIssue> stores =
            analyzeMultipleStores(*loaded.module, all, config);
        report.expect(stores.size() == 1 && stores[0].varName == "buf" &&
                          stores[0].storeCount == 2 && stores[0].distinctIndexCount == 2,
                      "MultipleStores: both stores through the PHI cycle reach the buffer");
        return report.failures == 0;
    }

    /// With -fno-integrated-cc1, the jobs of a compile command run as programs:
    /// coretrace-compiler moves the process to the command's directory and leaves it there. The
    /// load must bring the process back. A source without a compile command is compiled by its
    /// relative path, from the directory the process is in: left in the command's directory,
    /// the process no longer finds it.
    bool testLoadLeavesTheProcessDirectory(TestReport& report)
    {
        char rootTemplate[] = "/tmp/ctrace-load-directory-XXXXXX";
        if (mkdtemp(rootTemplate) == nullptr)
        {
            report.expect(false, "Load directory: no temporary directory");
            return false;
        }
        std::error_code ec;
        const std::filesystem::path start = std::filesystem::current_path(ec);
        const std::filesystem::path root = std::filesystem::canonical(rootTemplate, ec);
        const std::filesystem::path project = root / "project";
        std::filesystem::create_directories(project, ec);
        std::ofstream(project / "unit.c") << "int unit(void) { return 1; }\n";
        std::ofstream(root / "host.c") << "int host(void) { return 2; }\n";
        std::ofstream(project / "compile_commands.json")
            << "[{\"directory\": \"" << project.string() << "\", \"file\": \"unit.c\", "
            << "\"arguments\": [\"cc\", \"-fno-integrated-cc1\", \"-c\", \"unit.c\"]}]\n";

        ctrace::stack::AnalysisConfig config;
        std::string error;
        config.compilationDatabase = ctrace::stack::analysis::CompilationDatabase::loadFromFile(
            (project / "compile_commands.json").string(), error);
        config.inputBaseDir = root.string();
        const auto loads = [&](const char* source)
        {
            llvm::LLVMContext context;
            llvm::SMDiagnostic err;
            return ctrace::stack::analysis::loadModuleForAnalysis(source, config, context, err)
                       .module != nullptr;
        };

        std::filesystem::current_path(root, ec);
        const bool compiled = config.compilationDatabase && loads("project/unit.c");
        const bool stayed =
            std::filesystem::equivalent(std::filesystem::current_path(ec), root, ec);
        const bool found = loads("host.c");
        std::filesystem::current_path(start, ec);
        std::filesystem::remove_all(root, ec);

        report.expect(compiled, "Load directory: a command whose jobs run as programs compiles");
        report.expect(stayed, "Load directory: the process is where it was before that load");
        report.expect(found, "Load directory: a relative source without a command then compiles");
        return compiled && stayed && found;
    }

    /// A ring of pointer variables with one array source, as -O0 code leaves it: p0 = buf,
    /// p1 = p0, ..., p0 = p(n-1). Every pointer must find the array, however far from it; the
    /// order of the accesses must not change the alias paths; and the walk must finish on a
    /// component of thousands of nodes.
    bool testStackBufferPointerRing(TestReport& report)
    {
        using namespace llvm;
        using namespace ctrace::stack::analysis;
        constexpr unsigned kRing = 5000;
        const unsigned accessed[] = {0, kRing / 2, kRing - 1};

        LLVMContext context;
        Module module("pointer_ring", context);
        const auto build = [&](const char* name, bool reversed)
        {
            Function* F = Function::Create(FunctionType::get(Type::getVoidTy(context), false),
                                           Function::ExternalLinkage, name, module);
            IRBuilder<> builder(BasicBlock::Create(context, "entry", F));
            Type* bufType = ArrayType::get(builder.getInt8Ty(), 16);
            AllocaInst* buf = builder.CreateAlloca(bufType, nullptr, "buf");
            std::vector<AllocaInst*> pointers;
            for (unsigned i = 0; i < kRing; ++i)
                pointers.push_back(
                    builder.CreateAlloca(builder.getPtrTy(), nullptr, "p" + std::to_string(i)));
            Value* decay = builder.CreateInBoundsGEP(
                bufType, buf, {builder.getInt64(0), builder.getInt64(0)}, "arraydecay");
            builder.CreateStore(decay, pointers[0]);
            for (unsigned i = 1; i < kRing; ++i)
                builder.CreateStore(builder.CreateLoad(builder.getPtrTy(), pointers[i - 1]),
                                    pointers[i]);
            builder.CreateStore(builder.CreateLoad(builder.getPtrTy(), pointers[kRing - 1]),
                                pointers[0]);
            for (unsigned a = 0; a < 3; ++a)
            {
                // One out-of-bounds constant index per access (16, 17, 18), so the accesses can
                // be told apart and MultipleStores sees distinct index expressions.
                const unsigned which = reversed ? 2 - a : a;
                Value* pointer = builder.CreateLoad(builder.getPtrTy(), pointers[accessed[which]]);
                Value* slot = builder.CreateInBoundsGEP(builder.getInt8Ty(), pointer,
                                                        builder.getInt64(16 + which));
                builder.CreateStore(builder.getInt8(1), slot);
            }
            builder.CreateRetVoid();
        };
        build("ring", false);
        build("ring_reversed", true);

        const ctrace::stack::AnalysisConfig config;
        const auto pathsOf = [&](const char* name)
        {
            std::map<std::uint64_t, std::vector<std::string>> paths;
            for (const StackBufferOverflowIssue& issue : analyzeStackBufferOverflows(
                     module, [&](const Function& F) { return F.getName() == name; }, config))
            {
                if (issue.indexIsConstant && issue.varName == "buf")
                    paths[issue.indexOrUpperBound] = issue.aliasPathVec;
            }
            return paths;
        };
        const auto ring = pathsOf("ring");
        const auto reversed = pathsOf("ring_reversed");
        const auto reaches = [&](std::uint64_t index, unsigned k)
        {
            const auto path = ring.find(index);
            return path != ring.end() && path->second.size() == k + 3 &&
                   path->second.front() == "p" + std::to_string(k) && path->second.back() == "buf";
        };
        report.expect(ring.size() == 3 && reaches(16, 0) && reaches(17, kRing / 2) &&
                          reaches(18, kRing - 1),
                      "StackBufferOverflow: every pointer of a ring of 5000 finds the array, "
                      "2500 and 4999 steps away included");
        report.expect(reversed == ring, "StackBufferOverflow: the alias paths of a ring do not "
                                        "depend on the order of the accesses");

        const std::vector<MultipleStoreIssue> stores =
            analyzeMultipleStores(module, [](const Function&) { return true; }, config);
        report.expect(stores.size() == 2 && std::all_of(stores.begin(), stores.end(),
                                                        [](const MultipleStoreIssue& issue)
                                                        {
                                                            return issue.varName == "buf" &&
                                                                   issue.storeCount == 3 &&
                                                                   issue.distinctIndexCount == 3;
                                                        }),
                      "MultipleStores: the three stores through the ring reach the buffer in "
                      "both functions");
        return report.failures == 0;
    }

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::cerr << "Usage: stack_usage_analyzer_unit_tests <repo-root>\n";
        return 2;
    }

    const std::filesystem::path repoRoot = std::filesystem::path(argv[1]);
    TestReport report;

    (void)testLocationResolver(repoRoot, report);
    (void)testReachabilityService(repoRoot, report);
    (void)testModulePreparationService(repoRoot, report);
    (void)testCompileIRCacheKeepsUseOrderOfIRInput(report);
    (void)testIntRangeFacts(repoRoot, report);
    (void)testEveryReportedCweIsScored(repoRoot, report);
    (void)testAnalysisReportContract(repoRoot, report);
    (void)testSarifRuleCweTags(report);
    (void)testSarifSecuritySeverity(report);
    (void)testEveryRuleIsDescribed(repoRoot, report);
    (void)testAnalysisIncompleteNotesHaveTheirOwnRules(report);
    (void)testUnresolvedCallsMarkStackUnknown(repoRoot, report);
    (void)testAssumeExternalFrameReplacesUnknown(repoRoot, report);
    (void)testUninitializedFixpointBudgetIsExplicit(repoRoot, report);
    (void)testLinkerSymbolName(report);
    (void)testParameterDebugBinding(repoRoot, report);
    (void)testUninitializedLifetimeMarkersForgetWrites(report);
    (void)testUninitializedSnprintfCheckKeepsItsLifetime(report);
    (void)testUninitializedSummaryKeysAreLinkerSymbols(repoRoot, report);
    (void)testUninitializedVaListBytesFollowTarget(report);
    (void)testUninitializedSummaryKeepsPointeeOffsets(report);
    (void)testUninitializedVaListCopyCountsWhenMadeBeforeEveryReturn(report);
    (void)testUninitializedHeldPointerWriteGoesWhereThePointerPoints(report);
    (void)testUninitializedHeldPointerIsTheOneAtTheCall(report);
    (void)testUninitializedSummaryKeepsThePointerLeftInASlot(report);
    (void)testUninitializedStoreThroughHeldPointerWritesForTheCaller(report);
    (void)testUninitializedReadIsReportedOncePerPlace(report);
    (void)testUninitializedIncompleteSummaries(repoRoot, report);
    (void)testUninitializedIncompleteSummariesInOneFile(repoRoot, report);
    (void)testCrossTUDriverMarksUnconvergedCycles(report);
    (void)testProgramPointRanges(repoRoot, report);
    (void)testProgramPointRangesUnsignedReadings(repoRoot, report);
    (void)testSmtEvaluatorEncodesLazily(report);
    (void)testFunctionFactsClobberingAccess(repoRoot, report);
    (void)testTryGetConstFromValue(report);
    (void)testPromotedValues(report);
    (void)testPromotedValuesParameterThatZeroes(report);
    (void)testPromotedValuesMergedReads(report);
    (void)testFunctionFactsConstantReadBy(report);
    (void)testIndexBoundsPerAccess(report);
    (void)testParamAccessSummary(report);
    (void)testSmtEncoderMemoryModel(repoRoot, report);
    (void)testSmtEncoderPathCondition(repoRoot, report);
#ifdef CTRACE_STACK_ENABLE_Z3_BACKEND
    (void)testZ3WideNegativeConstant(report);
    (void)testZ3SymbolsWithOneNameStayApart(report);
#endif
    (void)testDuplicateIfIndexWidths(repoRoot, report);
    (void)testStackBufferPhiCycle(repoRoot, report);
    (void)testStackBufferPointerRing(report);
    (void)testLoadLeavesTheProcessDirectory(report);
    (void)testResourceModelConditions(report);
    (void)testResourceRuleMatchesFunction(report);
    (void)testOwnershipFactCollector(repoRoot, report);
    (void)testOwnershipCollectorExceptions(repoRoot, report);
    (void)testOwnershipSummaryIndex(repoRoot, report);
    (void)testCompileIRCacheWithoutCompilerRevision(report);

    if (report.failures == 0)
    {
        std::cout << "All analyzer module unit tests passed.\n";
        return 0;
    }

    std::cerr << report.failures << " analyzer module unit test(s) failed.\n";
    return 1;
}
