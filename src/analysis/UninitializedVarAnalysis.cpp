// SPDX-License-Identifier: Apache-2.0
#include "analysis/UninitializedVarAnalysis.hpp"
#include "analysis/FunctionFacts.hpp"
#include "analysis/ParameterDebugBinding.hpp"
#include "analysis/AnalyzerUtils.hpp"
#include "analysis/PromotedValues.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <llvm/ADT/BitVector.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Analysis/CFG.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/IR/Argument.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/CallingConv.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DataLayout.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Value.h>
#include <llvm/TargetParser/Triple.h>

#include <coretrace/logger.hpp>

#include "analysis/AnalyzerUtils.hpp"
#include "analysis/IRValueUtils.hpp"

namespace ctrace::stack::analysis
{
    namespace
    {
        struct ByteRange
        {
            std::uint64_t begin = 0;
            std::uint64_t end = 0; // [begin, end)

            bool operator==(const ByteRange& other) const
            {
                return begin == other.begin && end == other.end;
            }
        };

        using RangeSet = std::vector<ByteRange>;

        enum class InitLatticeState
        {
            Uninit,
            Partial,
            Init
        };

        enum class TrackedObjectKind : std::uint64_t
        {
            Alloca,
            PointerParam
        };

        struct TrackedMemoryObject
        {
            const llvm::AllocaInst* alloca = nullptr;
            const llvm::Argument* param = nullptr;
            std::uint64_t sizeBytes = 0; // 0 means unknown upper bound.
            RangeSet nonPaddingRanges;
            TrackedObjectKind kind = TrackedObjectKind::Alloca;
            std::uint64_t hasNonPaddingLayout : 1 = false;
            std::uint64_t reservedFlags : 63 = 0;
        };

        // The value that @value extends, which is zero exactly when @value is.
        static const llvm::Value* withoutExtension(const llvm::Value* value)
        {
            while (llvm::isa<llvm::ZExtInst>(value) || llvm::isa<llvm::SExtInst>(value))
                value = llvm::cast<llvm::CastInst>(value)->getOperand(0);
            return value;
        }

        // What the analysis asks about the values of a function, answered by LLVM's analyses:
        // ScalarEvolution on a copy of the module where the locals live in registers
        // (PromotedValues) and, for a value that stays in memory, the write that last reaches
        // its load (FunctionFacts). Each is built on the first question that needs it.
        class ValueFacts final
        {
          public:
            ValueFacts(const llvm::Function& function,
                       const std::function<PromotedValues&()>& promotedValues)
                : function_(function), promotedValues_(promotedValues)
            {
            }

            // Whether @value is zero wherever @at runs.
            bool isZeroAt(const llvm::Instruction& at, const llvm::Value* value) const
            {
                value = withoutExtension(value);
                if (const auto* constant = llvm::dyn_cast<llvm::ConstantInt>(value))
                    return constant->isZero();
                if (!value->getType()->isIntegerTy())
                    return false;
                if (promotedValues_().provesWithin(at, *value, 0, 1))
                    return true;

                const auto* load = llvm::dyn_cast<llvm::LoadInst>(value);
                if (!load)
                    return false;
                // Only read: FunctionFacts takes a mutable function for the analyses it builds.
                if (!memory_)
                    memory_ =
                        std::make_unique<FunctionFacts>(const_cast<llvm::Function&>(function_));
                const auto* read =
                    llvm::dyn_cast_or_null<llvm::ConstantInt>(memory_->constantReadBy(*load));
                return read && read->isZero();
            }

            // The parameter of the function that leaves @value at zero, wherever @at runs,
            // whenever it is zero itself. Null when there is none.
            const llvm::Argument* parameterThatZeroes(const llvm::Instruction& at,
                                                      const llvm::Value* value) const
            {
                value = withoutExtension(value);
                if (llvm::isa<llvm::Constant>(value) || !value->getType()->isIntegerTy())
                    return nullptr;
                return promotedValues_().parameterThatZeroes(at, *value);
            }

          private:
            const llvm::Function& function_;
            const std::function<PromotedValues&()>& promotedValues_;
            mutable std::unique_ptr<FunctionFacts> memory_;
        };

        // The promoted copy of a module, made on the first question about its values.
        struct LazyPromotedValues final
        {
            explicit LazyPromotedValues(const llvm::Module& module)
                : get(
                      [this, &module]() -> PromotedValues&
                      {
                          if (!promoted)
                          {
                              promoted = std::make_unique<PromotedValues>(
                                  module, [](const llvm::Function&) { return true; },
                                  PromotedValues::SameReads::Merged);
                          }
                          return *promoted;
                      })
            {
            }

            LazyPromotedValues(const LazyPromotedValues&) = delete;
            LazyPromotedValues& operator=(const LazyPromotedValues&) = delete;

            mutable std::unique_ptr<PromotedValues> promoted;
            std::function<PromotedValues&()> get;
        };

        // A va_start or a va_copy into the va_list of a caller, seen while the summary of a
        // function is built: through the parameter @argNo, or through the pointer that this
        // parameter holds at @slotOffset, it writes @size bytes from @begin of the pointee, in
        // @block.
        struct PendingVaListWrite
        {
            std::uint64_t slotOffset = 0;
            std::uint64_t begin = 0;
            std::uint64_t size = 0;
            const llvm::BasicBlock* block = nullptr;
            unsigned argNo = 0;
            bool throughSlot = false;
            std::uint8_t reservedPadding[3] = {};
        };

        struct CalleeSummaries;

        struct TrackedObjectContext
        {
            std::vector<TrackedMemoryObject> objects;
            llvm::DenseMap<const llvm::AllocaInst*, unsigned> allocaIndex;
            llvm::DenseMap<const llvm::Argument*, unsigned> paramIndex;
            // Set for the whole analysis of the function.
            const ValueFacts* values = nullptr;
            const CalleeSummaries* callees = nullptr;
            // Set while the summary of the function is built: the va_list writes that it makes
            // for its callers, which the summary keeps only made on every path to a return.
            std::vector<PendingVaListWrite>* vaListWrites = nullptr;
        };

        // Notes, for the summary being built, a va_list write that @at makes for the callers
        // through @param, or through the pointer that @param holds at @slotOffset.
        static void noteVaListWrite(const TrackedObjectContext& tracked,
                                    const llvm::Instruction& at, const llvm::Argument& param,
                                    bool throughSlot, std::uint64_t slotOffset, std::uint64_t begin,
                                    std::uint64_t size)
        {
            if (tracked.vaListWrites)
            {
                tracked.vaListWrites->push_back(
                    {slotOffset, begin, size, at.getParent(), param.getArgNo(), throughSlot});
            }
        }

        // Whether every path from the entry of @F to a return goes through one of @blocks.
        static bool
        isOnEveryPathToReturn(const llvm::Function& F,
                              const llvm::SmallPtrSetImpl<const llvm::BasicBlock*>& blocks)
        {
            const llvm::BasicBlock* entry = &F.getEntryBlock();
            if (blocks.contains(entry))
                return true;
            llvm::SmallPtrSet<const llvm::BasicBlock*, 32> visited;
            llvm::SmallVector<const llvm::BasicBlock*, 32> worklist{entry};
            visited.insert(entry);
            while (!worklist.empty())
            {
                const llvm::BasicBlock* BB = worklist.pop_back_val();
                if (llvm::isa<llvm::ReturnInst>(BB->getTerminator()))
                    return false;
                for (const llvm::BasicBlock* next : llvm::successors(BB))
                {
                    if (!blocks.contains(next) && visited.insert(next).second)
                        worklist.push_back(next);
                }
            }
            return true;
        }

        struct MemoryAccess
        {
            std::uint64_t begin = 0;
            std::uint64_t end = 0;
            unsigned objectIdx = 0;
            unsigned reserved = 0;
        };

        using InitRangeState = std::vector<RangeSet>;

        struct PointerSlotWriteEffect
        {
            std::uint64_t slotOffset = 0;
            std::uint64_t writeSizeBytes = 0; // 0 => unknown/full pointee write.
            std::uint64_t pointeeOffset = 0;  // Where the write starts in the pointee.
            // A va_start or va_copy, which counts only made before every return.
            bool vaList = false;
            std::uint8_t reservedPadding[7] = {};

            bool operator==(const PointerSlotWriteEffect& other) const
            {
                return slotOffset == other.slotOffset && writeSizeBytes == other.writeSizeBytes &&
                       pointeeOffset == other.pointeeOffset && vaList == other.vaList;
            }
        };

        // See UninitializedSummaryPointerSlotStore.
        struct PointerSlotStoreEffect
        {
            std::uint64_t slotOffset = 0;
            unsigned valueArgNo = 0;
            std::uint8_t reservedPadding[4] = {};

            bool operator==(const PointerSlotStoreEffect& other) const
            {
                return slotOffset == other.slotOffset && valueArgNo == other.valueArgNo;
            }
        };

        struct PointerParamEffectSummary
        {
            RangeSet readBeforeWriteRanges;
            RangeSet writeRanges;
            // The bytes that a va_start or a va_copy writes on every path to a return: one that a
            // path skips is not a write for the callers, as before the rule knew of va_copy.
            RangeSet vaListWriteRanges;
            std::vector<PointerSlotWriteEffect> pointerSlotWrites;
            std::vector<PointerSlotStoreEffect> pointerSlotStores;
            std::uint64_t hasUnknownReadBeforeWrite : 1 = false;
            std::uint64_t hasUnknownWrite : 1 = false;
            // See UninitializedSummaryParamEffect::hasWriteSizedByParam.
            std::uint64_t hasWriteSizedByParam : 1 = false;
            std::uint64_t writeSizeParam : 16 = 0;
            std::uint64_t reservedFlags : 45 = 0;

            bool operator==(const PointerParamEffectSummary& other) const
            {
                return readBeforeWriteRanges == other.readBeforeWriteRanges &&
                       writeRanges == other.writeRanges &&
                       vaListWriteRanges == other.vaListWriteRanges &&
                       pointerSlotWrites == other.pointerSlotWrites &&
                       pointerSlotStores == other.pointerSlotStores &&
                       hasUnknownReadBeforeWrite == other.hasUnknownReadBeforeWrite &&
                       hasUnknownWrite == other.hasUnknownWrite &&
                       hasWriteSizedByParam == other.hasWriteSizedByParam &&
                       writeSizeParam == other.writeSizeParam;
            }

            bool hasAnyEffect() const
            {
                return hasUnknownReadBeforeWrite || hasUnknownWrite || hasWriteSizedByParam ||
                       !readBeforeWriteRanges.empty() || !writeRanges.empty() ||
                       !vaListWriteRanges.empty() || !pointerSlotWrites.empty() ||
                       !pointerSlotStores.empty();
            }
        };

        struct FunctionSummary
        {
            std::vector<PointerParamEffectSummary> paramEffects;
            // See UninitializedSummaryFunction::complete. Compared, so that the caller-dirty
            // loop of computeFunctionSummaries carries it from callee to caller.
            std::uint64_t complete : 1 = true;
            std::uint64_t reservedFlags : 63 = 0;

            bool operator==(const FunctionSummary& other) const
            {
                return paramEffects == other.paramEffects && complete == other.complete;
            }
        };

        using FunctionSummaryMap = llvm::DenseMap<const llvm::Function*, FunctionSummary>;
        using ExternalSummaryMapByName = std::unordered_map<std::string, FunctionSummary>;
        using CalleeSymbolNameMap = llvm::DenseMap<const llvm::Function*, std::string>;

        // The summaries that the calls of the analyzed function are given: those of the functions
        // of its module, then those imported by symbol name.
        struct CalleeSummaries
        {
            const FunctionSummaryMap* inModule = nullptr;
            const ExternalSummaryMapByName* imported = nullptr;
            const CalleeSymbolNameMap* symbolNames = nullptr;
        };

        static const FunctionSummary* findCalleeSummary(const llvm::Function& callee,
                                                        const CalleeSummaries& callees)
        {
            if (callees.inModule)
            {
                const auto it = callees.inModule->find(&callee);
                if (it != callees.inModule->end())
                    return &it->second;
            }
            if (!callees.imported)
                return nullptr;
            const std::string* symbolName = nullptr;
            if (callees.symbolNames)
            {
                const auto itName = callees.symbolNames->find(&callee);
                if (itName != callees.symbolNames->end())
                    symbolName = &itName->second;
            }
            const auto it = symbolName ? callees.imported->find(*symbolName)
                                       : callees.imported->find(linkerSymbolName(callee));
            return it != callees.imported->end() ? &it->second : nullptr;
        }

        static constexpr std::uint64_t kUnknownObjectFullRange =
            std::numeric_limits<std::uint64_t>::max() / 4;

        static std::uint64_t saturatingAdd(std::uint64_t lhs, std::uint64_t rhs)
        {
            constexpr std::uint64_t maxVal = std::numeric_limits<std::uint64_t>::max();
            if (lhs > maxVal - rhs)
                return maxVal;
            return lhs + rhs;
        }

        static bool shouldTrackAlloca(const llvm::AllocaInst& AI)
        {
            if (!AI.isStaticAlloca())
                return false;
            if (AI.getAllocatedType()->isFunctionTy())
                return false;
            return true;
        }

        static std::uint64_t getAllocaSizeBytes(const llvm::AllocaInst& AI,
                                                const llvm::DataLayout& DL)
        {
            std::optional<llvm::TypeSize> allocSize = AI.getAllocationSize(DL);
            if (!allocSize || allocSize->isScalable())
                return 0;
            return allocSize->getFixedValue();
        }

        static std::uint64_t getTypeStoreSizeBytes(const llvm::Type* ty, const llvm::DataLayout& DL)
        {
            if (!ty)
                return 0;
            llvm::TypeSize size = DL.getTypeStoreSize(const_cast<llvm::Type*>(ty));
            if (size.isScalable())
                return 0;
            return size.getFixedValue();
        }

        static void addRange(RangeSet& ranges, std::uint64_t begin, std::uint64_t end)
        {
            if (begin >= end)
                return;

            auto it = std::lower_bound(ranges.begin(), ranges.end(), begin,
                                       [](const ByteRange& r, std::uint64_t value)
                                       { return r.end < value; });

            if (it == ranges.end())
            {
                ranges.push_back({begin, end});
                return;
            }

            if (end < it->begin)
            {
                ranges.insert(it, {begin, end});
                return;
            }

            it->begin = std::min(it->begin, begin);
            it->end = std::max(it->end, end);

            auto next = it + 1;
            while (next != ranges.end() && next->begin <= it->end)
            {
                it->end = std::max(it->end, next->end);
                ++next;
            }
            ranges.erase(it + 1, next);
        }

        static RangeSet intersectRanges(const RangeSet& lhs, const RangeSet& rhs)
        {
            RangeSet out;
            std::size_t i = 0;
            std::size_t j = 0;
            while (i < lhs.size() && j < rhs.size())
            {
                std::uint64_t begin = std::max(lhs[i].begin, rhs[j].begin);
                std::uint64_t end = std::min(lhs[i].end, rhs[j].end);
                if (begin < end)
                    out.push_back({begin, end});

                if (lhs[i].end < rhs[j].end)
                    ++i;
                else
                    ++j;
            }
            return out;
        }

        static bool isRangeCovered(const RangeSet& initialized, std::uint64_t begin,
                                   std::uint64_t end)
        {
            if (begin >= end)
                return true;
            for (const ByteRange& r : initialized)
            {
                if (r.begin <= begin && r.end >= end)
                    return true;
                if (r.begin > begin)
                    return false;
            }
            return false;
        }

        static bool isRangeCoveredAllowingSmallInteriorGaps(const RangeSet& initialized,
                                                            std::uint64_t begin, std::uint64_t end,
                                                            std::uint64_t maxInteriorGapBytes = 7)
        {
            if (begin >= end)
                return true;

            std::uint64_t cursor = begin;
            for (const ByteRange& r : initialized)
            {
                if (r.end <= cursor)
                    continue;
                if (r.begin >= end)
                    break;

                const std::uint64_t gapBegin = cursor;
                const std::uint64_t gapEnd = std::min(r.begin, end);
                if (gapBegin < gapEnd)
                {
                    const bool isInterior = (gapBegin > begin) && (gapEnd < end);
                    const std::uint64_t gapSize = gapEnd - gapBegin;
                    if (!isInterior || gapSize > maxInteriorGapBytes)
                        return false;
                }

                if (r.begin <= cursor)
                    cursor = std::max(cursor, std::min(r.end, end));
                if (cursor >= end)
                    return true;
            }

            if (cursor < end)
            {
                const bool isInterior = (cursor > begin);
                const std::uint64_t gapSize = end - cursor;
                if (!isInterior || gapSize > maxInteriorGapBytes)
                    return false;
            }

            return true;
        }

        static const llvm::DIType* stripDebugTypeSugar(const llvm::DIType* type)
        {
            const llvm::DIType* current = type;
            while (const auto* derived = llvm::dyn_cast_or_null<llvm::DIDerivedType>(current))
            {
                switch (derived->getTag())
                {
                case llvm::dwarf::DW_TAG_const_type:
                case llvm::dwarf::DW_TAG_volatile_type:
                case llvm::dwarf::DW_TAG_restrict_type:
                case llvm::dwarf::DW_TAG_typedef:
                case llvm::dwarf::DW_TAG_reference_type:
                case llvm::dwarf::DW_TAG_rvalue_reference_type:
                case llvm::dwarf::DW_TAG_atomic_type:
                    current = derived->getBaseType();
                    continue;
                default:
                    break;
                }
                break;
            }
            return current;
        }

        static bool
        debugTypeHasDataMembers(const llvm::DIType* type, unsigned depth,
                                llvm::SmallPtrSetImpl<const llvm::Metadata*>& visitedTypes)
        {
            if (!type || depth > 12)
                return false;
            type = stripDebugTypeSugar(type);
            if (!type)
                return false;
            if (!visitedTypes.insert(type).second)
                return false;

            const auto* composite = llvm::dyn_cast<llvm::DICompositeType>(type);
            if (!composite)
                return true;

            for (const llvm::Metadata* elem : composite->getElements())
            {
                const auto* derived = llvm::dyn_cast<llvm::DIDerivedType>(elem);
                if (!derived)
                    continue;

                const unsigned tag = derived->getTag();
                if (tag == llvm::dwarf::DW_TAG_member)
                    return true;
                if (tag == llvm::dwarf::DW_TAG_inheritance &&
                    debugTypeHasDataMembers(derived->getBaseType(), depth + 1, visitedTypes))
                {
                    return true;
                }
            }

            return false;
        }

        static const llvm::DIType* getAllocaDebugDeclaredType(const llvm::AllocaInst& AI)
        {
            auto* nonConstAI = const_cast<llvm::AllocaInst*>(&AI);
            for (llvm::DbgDeclareInst* ddi : llvm::findDbgDeclares(nonConstAI))
            {
                const llvm::DILocalVariable* var = ddi ? ddi->getVariable() : nullptr;
                if (var && var->getType())
                    return var->getType();
            }

            for (llvm::DbgVariableRecord* dvr : llvm::findDVRDeclares(nonConstAI))
            {
                const llvm::DILocalVariable* var = dvr ? dvr->getVariable() : nullptr;
                if (var && var->getType())
                    return var->getType();
            }

            llvm::SmallVector<llvm::DbgVariableIntrinsic*, 4> dbgUsers;
            llvm::SmallVector<llvm::DbgVariableRecord*, 4> dbgRecords;
            llvm::findDbgUsers(dbgUsers, nonConstAI, &dbgRecords);
            for (llvm::DbgVariableIntrinsic* dvi : dbgUsers)
            {
                const llvm::DILocalVariable* var = dvi ? dvi->getVariable() : nullptr;
                if (var && var->getType())
                    return var->getType();
            }
            for (llvm::DbgVariableRecord* dvr : dbgRecords)
            {
                const llvm::DILocalVariable* var = dvr ? dvr->getVariable() : nullptr;
                if (var && var->getType())
                    return var->getType();
            }

            return nullptr;
        }

        static bool isSingleByteDummyStructAlloca(const llvm::AllocaInst& AI,
                                                  const llvm::DataLayout& DL)
        {
            const auto* structTy = llvm::dyn_cast<llvm::StructType>(AI.getAllocatedType());
            if (!structTy || structTy->getNumElements() != 1)
                return false;
            if (!structTy->getElementType(0)->isIntegerTy(8))
                return false;
            return getAllocaSizeBytes(AI, DL) == 1;
        }

        static bool shouldTreatAsDataLessDebugObject(const llvm::AllocaInst& AI,
                                                     const llvm::DataLayout& DL)
        {
            if (!isSingleByteDummyStructAlloca(AI, DL))
                return false;

            const llvm::DIType* declaredType = getAllocaDebugDeclaredType(AI);
            if (!declaredType)
                return false;

            llvm::SmallPtrSet<const llvm::Metadata*, 16> visitedTypes;
            return !debugTypeHasDataMembers(declaredType, 0, visitedTypes);
        }

        static bool collectNonPaddingLeafRangesForType(const llvm::Type* ty,
                                                       const llvm::DataLayout& DL,
                                                       std::uint64_t baseOffset, unsigned depth,
                                                       RangeSet& out)
        {
            if (!ty || depth > 12)
                return false;

            if (const auto* structTy = llvm::dyn_cast<llvm::StructType>(ty))
            {
                auto* mutableStructTy = const_cast<llvm::StructType*>(structTy);
                const llvm::StructLayout* layout = DL.getStructLayout(mutableStructTy);
                const unsigned memberCount = structTy->getNumElements();
                for (unsigned idx = 0; idx < memberCount; ++idx)
                {
                    const std::uint64_t memberOffset = layout->getElementOffset(idx);
                    if (!collectNonPaddingLeafRangesForType(structTy->getElementType(idx), DL,
                                                            saturatingAdd(baseOffset, memberOffset),
                                                            depth + 1, out))
                    {
                        return false;
                    }
                }
                return true;
            }

            if (const auto* arrayTy = llvm::dyn_cast<llvm::ArrayType>(ty))
            {
                const std::uint64_t count = arrayTy->getNumElements();
                if (count > 256)
                    return false;

                const llvm::TypeSize elemAllocSize = DL.getTypeAllocSize(arrayTy->getElementType());
                if (elemAllocSize.isScalable())
                    return false;

                const std::uint64_t elemStride = elemAllocSize.getFixedValue();
                for (std::uint64_t idx = 0; idx < count; ++idx)
                {
                    if (!collectNonPaddingLeafRangesForType(
                            arrayTy->getElementType(), DL,
                            saturatingAdd(baseOffset, idx * elemStride), depth + 1, out))
                    {
                        return false;
                    }
                }
                return true;
            }

            const llvm::TypeSize storeSize = DL.getTypeStoreSize(const_cast<llvm::Type*>(ty));
            if (storeSize.isScalable())
                return false;

            const std::uint64_t width = storeSize.getFixedValue();
            if (width == 0)
                return true;

            addRange(out, baseOffset, saturatingAdd(baseOffset, width));
            return true;
        }

        static void addRangeFromBitOffsets(RangeSet& out, std::uint64_t beginBits,
                                           std::uint64_t endBits)
        {
            if (beginBits >= endBits)
                return;
            const std::uint64_t beginBytes = beginBits / 8;
            const std::uint64_t endBytes = (endBits + 7) / 8;
            addRange(out, beginBytes, endBytes);
        }

        static bool collectNonPaddingRangesForDebugType(
            const llvm::DIType* type, std::uint64_t baseOffsetBits, unsigned depth,
            llvm::SmallPtrSetImpl<const llvm::Metadata*>& visiting, RangeSet& out)
        {
            if (!type || depth > 16)
                return false;
            type = stripDebugTypeSugar(type);
            if (!type)
                return false;

            if (!visiting.insert(type).second)
                return false;

            bool success = false;
            if (const auto* composite = llvm::dyn_cast<llvm::DICompositeType>(type))
            {
                const unsigned tag = composite->getTag();
                if (tag == llvm::dwarf::DW_TAG_structure_type ||
                    tag == llvm::dwarf::DW_TAG_class_type || tag == llvm::dwarf::DW_TAG_union_type)
                {
                    bool sawMemberLayout = false;
                    for (const llvm::Metadata* elem : composite->getElements())
                    {
                        const auto* derived = llvm::dyn_cast<llvm::DIDerivedType>(elem);
                        if (!derived)
                            continue;

                        const unsigned elemTag = derived->getTag();
                        if (elemTag != llvm::dwarf::DW_TAG_member &&
                            elemTag != llvm::dwarf::DW_TAG_inheritance)
                        {
                            continue;
                        }

                        const llvm::DIType* memberType = derived->getBaseType();
                        if (!memberType)
                            continue;

                        const std::uint64_t memberOffsetBits =
                            (tag == llvm::dwarf::DW_TAG_union_type)
                                ? 0
                                : static_cast<std::uint64_t>(derived->getOffsetInBits());
                        const std::uint64_t absoluteOffsetBits =
                            saturatingAdd(baseOffsetBits, memberOffsetBits);

                        if (collectNonPaddingRangesForDebugType(memberType, absoluteOffsetBits,
                                                                depth + 1, visiting, out))
                        {
                            sawMemberLayout = true;
                        }
                    }

                    if (sawMemberLayout)
                    {
                        success = true;
                    }
                    else
                    {
                        const std::uint64_t sizeBits = composite->getSizeInBits();
                        if (sizeBits == 0)
                        {
                            success = true;
                        }
                        else
                        {
                            addRangeFromBitOffsets(out, baseOffsetBits,
                                                   saturatingAdd(baseOffsetBits, sizeBits));
                            success = true;
                        }
                    }
                }
                else
                {
                    // For array/vector/other composites, keep conservative full coverage.
                    const std::uint64_t sizeBits = composite->getSizeInBits();
                    if (sizeBits > 0)
                    {
                        addRangeFromBitOffsets(out, baseOffsetBits,
                                               saturatingAdd(baseOffsetBits, sizeBits));
                        success = true;
                    }
                }
            }
            else
            {
                const std::uint64_t sizeBits = type->getSizeInBits();
                if (sizeBits > 0)
                {
                    addRangeFromBitOffsets(out, baseOffsetBits,
                                           saturatingAdd(baseOffsetBits, sizeBits));
                    success = true;
                }
            }

            visiting.erase(type);
            return success;
        }

        static bool computeAllocaNonPaddingRanges(const llvm::AllocaInst& AI,
                                                  const llvm::DataLayout& DL, RangeSet& out)
        {
            out.clear();

            if (const llvm::DIType* declaredType = getAllocaDebugDeclaredType(AI))
            {
                llvm::SmallPtrSet<const llvm::Metadata*, 32> visiting;
                if (collectNonPaddingRangesForDebugType(declaredType, 0, 0, visiting, out))
                {
                    if (shouldTreatAsDataLessDebugObject(AI, DL))
                        out.clear();
                    return true;
                }
                out.clear();
            }

            const llvm::Type* allocatedTy = AI.getAllocatedType();
            if (!allocatedTy)
                return false;
            if (!collectNonPaddingLeafRangesForType(allocatedTy, DL, 0, 0, out))
                return false;

            if (shouldTreatAsDataLessDebugObject(AI, DL))
                out.clear();

            return true;
        }

        static bool isRangeCoveredRespectingNonPaddingLayout(const TrackedMemoryObject& obj,
                                                             const RangeSet& initialized,
                                                             std::uint64_t begin, std::uint64_t end)
        {
            if (isRangeCovered(initialized, begin, end))
                return true;

            if (!obj.hasNonPaddingLayout)
            {
                return isRangeCoveredAllowingSmallInteriorGaps(initialized, begin, end);
            }

            for (const ByteRange& relevant : obj.nonPaddingRanges)
            {
                const std::uint64_t clippedBegin = std::max(begin, relevant.begin);
                const std::uint64_t clippedEnd = std::min(end, relevant.end);
                if (clippedBegin >= clippedEnd)
                    continue;

                if (!isRangeCovered(initialized, clippedBegin, clippedEnd))
                    return false;
            }

            return true;
        }

        static InitLatticeState classifyInitState(const RangeSet& initialized,
                                                  std::uint64_t totalSize)
        {
            if (totalSize == 0 || initialized.empty())
                return InitLatticeState::Uninit;
            if (initialized.size() == 1 && initialized.front().begin == 0 &&
                initialized.front().end >= totalSize)
            {
                return InitLatticeState::Init;
            }
            return InitLatticeState::Partial;
        }

        static bool isAllocaObject(const TrackedMemoryObject& obj)
        {
            return obj.kind == TrackedObjectKind::Alloca;
        }

        static bool isParamObject(const TrackedMemoryObject& obj)
        {
            return obj.kind == TrackedObjectKind::PointerParam;
        }

        static std::uint64_t getObjectFullRangeEnd(const TrackedMemoryObject& obj)
        {
            return obj.sizeBytes == 0 ? kUnknownObjectFullRange : obj.sizeBytes;
        }

        static std::string getTrackedObjectName(const TrackedMemoryObject& obj)
        {
            if (isAllocaObject(obj) && obj.alloca)
                return deriveAllocaName(obj.alloca);
            if (isParamObject(obj) && obj.param)
            {
                if (obj.param->hasName())
                    return obj.param->getName().str();
                return "arg" + std::to_string(obj.param->getArgNo());
            }
            return "<unnamed>";
        }

        static std::string toLowerPathForMatch(const std::string& input)
        {
            std::string out;
            out.reserve(input.size());
            for (char c : input)
            {
                if (c == '\\')
                    c = '/';
                out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            }
            return out;
        }

        static bool pathHasPrefix(const std::string& path, const char* prefix)
        {
            const std::size_t n = std::strlen(prefix);
            if (path.size() < n)
                return false;
            if (path.compare(0, n, prefix) != 0)
                return false;
            return path.size() == n || path[n] == '/';
        }

        static bool isLikelySystemPath(const std::string& path)
        {
            if (path.empty())
                return false;

            const std::string normalized = toLowerPathForMatch(path);
            static constexpr std::array<const char*, 15> systemPrefixes = {
                "/usr/include",
                "/usr/lib",
                "/usr/local/include",
                "/usr/local/lib",
                "/opt/homebrew/include",
                "/opt/homebrew/lib",
                "/opt/homebrew/cellar",
                "/opt/local/include",
                "/opt/local/lib",
                "/library/developer/commandlinetools/usr/include",
                "/library/developer/commandlinetools/usr/lib",
                "/applications/xcode.app/contents/developer/toolchains",
                "/applications/xcode.app/contents/developer/platforms",
                "/nix/store",
                "c:/program files"};
            for (const char* prefix : systemPrefixes)
            {
                if (pathHasPrefix(normalized, prefix))
                    return true;
            }

            static constexpr std::array<const char*, 5> systemFragments = {
                "/include/c++/", "/c++/v1/", "/lib/clang/", "/x86_64-linux-gnu/c++/",
                "/aarch64-linux-gnu/c++/"};
            for (const char* fragment : systemFragments)
            {
                if (normalized.find(fragment) != std::string::npos)
                    return true;
            }

            return false;
        }

        static bool isCompilerRuntimeLikeName(llvm::StringRef name)
        {
            return name.starts_with("llvm.") || name.starts_with("clang.") ||
                   name.starts_with("__asan_") || name.starts_with("__ubsan_") ||
                   name.starts_with("__tsan_") || name.starts_with("__msan_");
        }

        static bool
        shouldIncludeInSummaryScope(const llvm::Function& F,
                                    const std::function<bool(const llvm::Function&)>& shouldAnalyze)
        {
            if (shouldAnalyze(F))
                return true;

            const std::string src = getFunctionSourcePath(F);
            if (!src.empty())
                return !isLikelySystemPath(src);

            return !isCompilerRuntimeLikeName(F.getName());
        }

        static bool shouldEmitAllocaIssue(const TrackedMemoryObject& obj)
        {
            if (!isAllocaObject(obj))
                return false;
            return !isLikelyCompilerTemporaryName(getTrackedObjectName(obj));
        }

        static bool hasMeaningfulAllocaUse(const llvm::AllocaInst& AI)
        {
            for (const llvm::Use& U : AI.uses())
            {
                const llvm::User* user = U.getUser();
                if (const auto* II = llvm::dyn_cast<llvm::IntrinsicInst>(user))
                {
                    if (llvm::isa<llvm::DbgInfoIntrinsic>(II) ||
                        llvm::isa<llvm::LifetimeIntrinsic>(II))
                    {
                        continue;
                    }
                }

                return true;
            }

            return false;
        }

        static bool shouldSuppressDeadAggregateNeverInit(const llvm::AllocaInst& AI)
        {
            const llvm::Type* allocatedTy = AI.getAllocatedType();
            if (!allocatedTy || !allocatedTy->isStructTy())
                return false;

            // Dead aggregate slots may remain in IR after front-end constant folding
            // (e.g. code behind compile-time disabled branches). Emitting "never
            // initialized" on these unused slots is noisy and not actionable.
            return !hasMeaningfulAllocaUse(AI);
        }

        static bool clipRangeToObject(const TrackedMemoryObject& obj, std::uint64_t begin,
                                      std::uint64_t end, std::uint64_t& outBegin,
                                      std::uint64_t& outEnd)
        {
            if (obj.sizeBytes == 0)
            {
                if (begin >= end)
                    return false;
                outBegin = begin;
                outEnd = end;
                return true;
            }

            if (begin >= obj.sizeBytes)
                return false;
            outBegin = begin;
            outEnd = std::min(end, obj.sizeBytes);
            return outBegin < outEnd;
        }

        static bool lookupTrackedObjectIndex(const llvm::Value* base,
                                             const TrackedObjectContext& tracked,
                                             unsigned& outIndex)
        {
            if (auto* AI = llvm::dyn_cast<llvm::AllocaInst>(base))
            {
                auto it = tracked.allocaIndex.find(AI);
                if (it != tracked.allocaIndex.end())
                {
                    outIndex = it->second;
                    return true;
                }
            }
            if (auto* arg = llvm::dyn_cast<llvm::Argument>(base))
            {
                auto it = tracked.paramIndex.find(arg);
                if (it != tracked.paramIndex.end())
                {
                    outIndex = it->second;
                    return true;
                }
            }
            return false;
        }

        static bool resolveTrackedObjectBase(const llvm::Value* ptr,
                                             const TrackedObjectContext& tracked,
                                             const llvm::DataLayout& DL, unsigned& outObjectIdx,
                                             std::uint64_t& outOffset, bool& outHasConstOffset)
        {
            if (!ptr || !ptr->getType()->isPointerTy())
                return false;

            const llvm::Value* canonicalPtr = peelPointerFromSingleStoreSlot(ptr);
            const llvm::Value* strippedPtr = canonicalPtr->stripPointerCasts();

            int64_t signedOffset = 0;
            const llvm::Value* base =
                llvm::GetPointerBaseWithConstantOffset(strippedPtr, signedOffset, DL, true);
            if (base && signedOffset >= 0)
            {
                const llvm::Value* canonicalBase =
                    peelPointerFromSingleStoreSlot(base)->stripPointerCasts();
                if (lookupTrackedObjectIndex(canonicalBase, tracked, outObjectIdx))
                {
                    outOffset = static_cast<std::uint64_t>(signedOffset);
                    outHasConstOffset = true;
                    return true;
                }
            }

            const llvm::Value* underlying = llvm::getUnderlyingObject(strippedPtr, 16);
            if (!underlying)
                return false;
            const llvm::Value* canonicalUnderlying =
                peelPointerFromSingleStoreSlot(underlying)->stripPointerCasts();
            if (!lookupTrackedObjectIndex(canonicalUnderlying, tracked, outObjectIdx))
                return false;

            outOffset = 0;
            outHasConstOffset = (canonicalUnderlying == strippedPtr);
            return true;
        }

        static bool resolveAccessFromPointer(const llvm::Value* ptr, std::uint64_t accessSize,
                                             const TrackedObjectContext& tracked,
                                             const llvm::DataLayout& DL, MemoryAccess& out)
        {
            if (!ptr || !ptr->getType()->isPointerTy() || accessSize == 0)
                return false;

            unsigned objectIdx = 0;
            std::uint64_t offset = 0;
            bool hasConstOffset = false;
            if (!resolveTrackedObjectBase(ptr, tracked, DL, objectIdx, offset, hasConstOffset) ||
                !hasConstOffset)
            {
                return false;
            }

            const TrackedMemoryObject& obj = tracked.objects[objectIdx];
            std::uint64_t begin = offset;
            std::uint64_t end = saturatingAdd(offset, accessSize);
            std::uint64_t clippedBegin = 0;
            std::uint64_t clippedEnd = 0;
            if (!clipRangeToObject(obj, begin, end, clippedBegin, clippedEnd))
                return false;

            out.objectIdx = objectIdx;
            out.begin = clippedBegin;
            out.end = clippedEnd;
            return true;
        }

        static bool isBitfieldMaskingRmwTransform(const llvm::Instruction& I,
                                                  const llvm::Value* source)
        {
            if (const auto* BO = llvm::dyn_cast<llvm::BinaryOperator>(&I))
            {
                if (BO->getOpcode() != llvm::Instruction::And &&
                    BO->getOpcode() != llvm::Instruction::Or &&
                    BO->getOpcode() != llvm::Instruction::Xor)
                {
                    return false;
                }

                const llvm::Value* other = nullptr;
                if (BO->getOperand(0) == source)
                    other = BO->getOperand(1);
                else if (BO->getOperand(1) == source)
                    other = BO->getOperand(0);
                else
                    return false;

                return llvm::isa<llvm::ConstantInt>(other);
            }

            if (const auto* CI = llvm::dyn_cast<llvm::CastInst>(&I))
                return CI->getOperand(0) == source;

            return false;
        }

        static bool isBitfieldMaskingRmwFromLoadImpl(const llvm::Value& node,
                                                     const llvm::Value* basePtr,
                                                     const llvm::LoadInst& LI,
                                                     llvm::DenseSet<const llvm::Value*>& visited,
                                                     bool& foundStoreToSameSlot)
        {
            if (!visited.insert(&node).second)
                return true;

            for (const llvm::User* U : node.users())
            {
                const auto* userInst = llvm::dyn_cast<llvm::Instruction>(U);
                if (!userInst)
                    return false;

                if (const auto* SI = llvm::dyn_cast<llvm::StoreInst>(userInst))
                {
                    if (SI->isVolatile() || SI->getValueOperand() != &node)
                        return false;
                    if (SI->getPointerOperand()->stripPointerCasts() != basePtr)
                        return false;
                    if (SI->getParent() != LI.getParent())
                        return false;
                    if (!LI.comesBefore(SI))
                        return false;
                    foundStoreToSameSlot = true;
                    continue;
                }

                if (!isBitfieldMaskingRmwTransform(*userInst, &node))
                    return false;

                if (!isBitfieldMaskingRmwFromLoadImpl(*userInst, basePtr, LI, visited,
                                                      foundStoreToSameSlot))
                {
                    return false;
                }
            }

            return true;
        }

        static bool isLikelyBitfieldInitRmwLoad(const llvm::LoadInst& LI)
        {
            if (LI.isVolatile() || !LI.getType()->isIntegerTy())
                return false;

            const llvm::Value* basePtr = LI.getPointerOperand()->stripPointerCasts();
            if (!basePtr)
                return false;

            llvm::DenseSet<const llvm::Value*> visited;
            bool foundStoreToSameSlot = false;
            if (!isBitfieldMaskingRmwFromLoadImpl(LI, basePtr, LI, visited, foundStoreToSameSlot))
            {
                return false;
            }

            return foundStoreToSameSlot;
        }

        static void collectTrackedObjects(const llvm::Function& F, const llvm::DataLayout& DL,
                                          TrackedObjectContext& tracked)
        {
            tracked.objects.clear();
            tracked.allocaIndex.clear();
            tracked.paramIndex.clear();

            for (const llvm::BasicBlock& BB : F)
            {
                for (const llvm::Instruction& I : BB)
                {
                    auto* AI = llvm::dyn_cast<llvm::AllocaInst>(&I);
                    if (!AI)
                        continue;
                    if (!shouldTrackAlloca(*AI))
                        continue;

                    std::uint64_t sizeBytes = getAllocaSizeBytes(*AI, DL);
                    if (sizeBytes == 0)
                        continue;

                    unsigned idx = static_cast<unsigned>(tracked.objects.size());
                    TrackedMemoryObject obj;
                    obj.kind = TrackedObjectKind::Alloca;
                    obj.alloca = AI;
                    obj.param = nullptr;
                    obj.sizeBytes = sizeBytes;
                    obj.hasNonPaddingLayout =
                        computeAllocaNonPaddingRanges(*AI, DL, obj.nonPaddingRanges);
                    tracked.objects.push_back(std::move(obj));
                    tracked.allocaIndex[AI] = idx;
                }
            }

            for (const llvm::Argument& arg : F.args())
            {
                if (!arg.getType()->isPointerTy())
                    continue;
                unsigned idx = static_cast<unsigned>(tracked.objects.size());
                tracked.objects.push_back(
                    TrackedMemoryObject{.alloca = nullptr,
                                        .param = &arg,
                                        .sizeBytes = 0,
                                        .nonPaddingRanges = {},
                                        .kind = TrackedObjectKind::PointerParam,
                                        .hasNonPaddingLayout = false});
                tracked.paramIndex[&arg] = idx;
            }
        }

        static InitRangeState makeBottomState(std::size_t trackedCount)
        {
            return InitRangeState(trackedCount);
        }

        static InitRangeState makeTopState(const TrackedObjectContext& tracked)
        {
            InitRangeState top(tracked.objects.size());
            for (std::size_t i = 0; i < tracked.objects.size(); ++i)
            {
                addRange(top[i], 0, getObjectFullRangeEnd(tracked.objects[i]));
            }
            return top;
        }

        static void meetMustState(InitRangeState& accum, const InitRangeState& incoming)
        {
            if (accum.size() != incoming.size())
                return;
            for (std::size_t idx = 0; idx < accum.size(); ++idx)
            {
                accum[idx] = intersectRanges(accum[idx], incoming[idx]);
            }
        }

        static bool statesEqual(const InitRangeState& lhs, const InitRangeState& rhs)
        {
            return lhs == rhs;
        }

        static void computeReachableBlocks(const llvm::Function& F,
                                           llvm::DenseMap<const llvm::BasicBlock*, bool>& reachable)
        {
            reachable.clear();
            if (F.empty())
                return;

            llvm::SmallVector<const llvm::BasicBlock*, 16> worklist;
            worklist.push_back(&F.getEntryBlock());
            reachable[&F.getEntryBlock()] = true;

            while (!worklist.empty())
            {
                const llvm::BasicBlock* BB = worklist.pop_back_val();
                for (const llvm::BasicBlock* succ : llvm::successors(BB))
                {
                    if (!succ)
                        continue;
                    auto [it, inserted] = reachable.try_emplace(succ, true);
                    if (inserted)
                    {
                        worklist.push_back(succ);
                    }
                    else
                    {
                        it->second = true;
                    }
                }
            }
        }

        // Whether the edge from @pred to @succ proves more than @state, the state at the end of
        // @pred; @refined is then that state with what the edge proves. Defined with the calls
        // whose result it reads.
        static bool refineStateOnEdge(const llvm::BasicBlock& pred, const llvm::BasicBlock& succ,
                                      const TrackedObjectContext& tracked,
                                      const llvm::DataLayout& DL, const InitRangeState& state,
                                      InitRangeState& refined);

        static InitRangeState
        computeInState(const llvm::BasicBlock& BB, const llvm::BasicBlock* entryBlock,
                       const llvm::DenseMap<const llvm::BasicBlock*, bool>& reachable,
                       const llvm::DenseMap<const llvm::BasicBlock*, InitRangeState>& outState,
                       const TrackedObjectContext& tracked, const llvm::DataLayout& DL)
        {
            InitRangeState in = makeBottomState(tracked.objects.size());
            if (&BB == entryBlock)
                return in;

            bool havePred = false;
            InitRangeState merged = makeTopState(tracked);
            for (const llvm::BasicBlock* pred : llvm::predecessors(&BB))
            {
                auto itReach = reachable.find(pred);
                if (itReach == reachable.end() || !itReach->second)
                    continue;
                havePred = true;

                auto itOut = outState.find(pred);
                if (itOut == outState.end())
                {
                    merged = makeBottomState(tracked.objects.size());
                    break;
                }
                InitRangeState onEdge;
                const bool isRefined =
                    refineStateOnEdge(*pred, BB, tracked, DL, itOut->second, onEdge);
                meetMustState(merged, isRefined ? onEdge : itOut->second);
            }

            if (!havePred)
                return in;
            return merged;
        }

        static const llvm::Instruction* getAllocaDebugAnchor(const llvm::AllocaInst* AI)
        {
            if (!AI)
                return nullptr;

            for (const llvm::Use& U : AI->uses())
            {
                auto* dvi = llvm::dyn_cast<llvm::DbgVariableIntrinsic>(U.getUser());
                if (!dvi)
                    continue;
                if (dvi->getDebugLoc())
                    return dvi;
            }
            return AI;
        }

        static bool isIdentifierChar(char c)
        {
            return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
        }

        static bool findVariableDeclarationInSource(const llvm::AllocaInst* AI,
                                                    llvm::StringRef varName, unsigned& line,
                                                    unsigned& column)
        {
            if (!AI || varName.empty())
                return false;
            const std::string needle = varName.str();

            const llvm::Function* F = AI->getFunction();
            if (!F)
                return false;
            const std::string path = getFunctionSourcePath(*F);
            if (path.empty())
                return false;

            std::ifstream in(path);
            if (!in)
                return false;

            unsigned startLine = 1;
            if (const llvm::DISubprogram* SP = F->getSubprogram())
            {
                if (SP->getLine() != 0)
                    startLine = SP->getLine();
            }

            std::string current;
            unsigned lineNo = 0;
            while (std::getline(in, current))
            {
                ++lineNo;
                if (lineNo < startLine)
                    continue;

                std::size_t commentPos = current.find("//");
                if (commentPos != std::string::npos)
                    current.resize(commentPos);

                std::size_t searchPos = 0;
                while ((searchPos = current.find(needle, searchPos)) != std::string::npos)
                {
                    const bool leftOk =
                        (searchPos == 0) || !isIdentifierChar(current[searchPos - 1]);
                    const std::size_t rightPos = searchPos + needle.size();
                    const bool rightOk =
                        (rightPos >= current.size()) || !isIdentifierChar(current[rightPos]);
                    if (!leftOk || !rightOk)
                    {
                        ++searchPos;
                        continue;
                    }

                    std::size_t semicolonPos = current.find(';', rightPos);
                    if (semicolonPos == std::string::npos)
                    {
                        ++searchPos;
                        continue;
                    }

                    line = lineNo;
                    column = static_cast<unsigned>(searchPos + 1);
                    return true;
                }
            }

            return false;
        }

        static void getAllocaDeclarationLocation(const llvm::AllocaInst* AI,
                                                 llvm::StringRef varName, unsigned& line,
                                                 unsigned& column)
        {
            line = 0;
            column = 0;
            if (!AI)
                return;

            auto tryUseDebugLoc = [&](llvm::DebugLoc DL) -> bool
            {
                if (!DL)
                    return false;
                line = DL.getLine();
                column = DL.getCol();
                return line != 0;
            };

            auto tryUseVariableLine = [&](const llvm::DILocalVariable* var) -> bool
            {
                if (!var || var->getLine() == 0)
                    return false;
                line = var->getLine();
                // DILocalVariable stores declaration line, but not declaration column.
                column = 1;
                return true;
            };

            auto* nonConstAI = const_cast<llvm::AllocaInst*>(AI);
            for (llvm::DbgDeclareInst* ddi : llvm::findDbgDeclares(nonConstAI))
            {
                if (tryUseDebugLoc(llvm::getDebugValueLoc(ddi)) ||
                    tryUseVariableLine(ddi->getVariable()))
                    return;
            }

            for (llvm::DbgVariableRecord* dvr : llvm::findDVRDeclares(nonConstAI))
            {
                if (tryUseDebugLoc(llvm::getDebugValueLoc(dvr)) ||
                    tryUseVariableLine(dvr->getVariable()))
                    return;
            }

            // Some pipelines lower declaration info to dbg.value records/users.
            // Fallback to any debug user attached to this alloca.
            llvm::SmallVector<llvm::DbgVariableIntrinsic*, 4> dbgUsers;
            llvm::SmallVector<llvm::DbgVariableRecord*, 4> dbgRecords;
            llvm::findDbgUsers(dbgUsers, nonConstAI, &dbgRecords);
            for (llvm::DbgVariableIntrinsic* dvi : dbgUsers)
            {
                if (tryUseDebugLoc(llvm::getDebugValueLoc(dvi)) ||
                    tryUseVariableLine(dvi->getVariable()))
                    return;
            }
            for (llvm::DbgVariableRecord* dvr : dbgRecords)
            {
                if (tryUseDebugLoc(llvm::getDebugValueLoc(dvr)) ||
                    tryUseVariableLine(dvr->getVariable()))
                    return;
            }

            // Final fallback for new debug-record pipelines where debug users are
            // unavailable through Value-use APIs: resolve declaration from source text.
            (void)findVariableDeclarationInSource(AI, varName, line, column);
        }

        static FunctionSummary makeEmptySummary(const llvm::Function& F)
        {
            FunctionSummary summary;
            summary.paramEffects.resize(F.arg_size());
            return summary;
        }

        static PointerParamEffectSummary& getParamEffect(FunctionSummary& summary,
                                                         const llvm::Argument& arg)
        {
            const unsigned argNo = arg.getArgNo();
            assert(argNo < summary.paramEffects.size() &&
                   "pointer parameter index must fit in summary vector");
            return summary.paramEffects[argNo];
        }

        static void addPointerSlotWriteEffect(PointerParamEffectSummary& effect,
                                              std::uint64_t slotOffset,
                                              std::uint64_t writeSizeBytes,
                                              std::uint64_t pointeeOffset, bool vaList)
        {
            const PointerSlotWriteEffect candidate{slotOffset, writeSizeBytes, pointeeOffset,
                                                   vaList};
            auto it = std::find(effect.pointerSlotWrites.begin(), effect.pointerSlotWrites.end(),
                                candidate);
            if (it == effect.pointerSlotWrites.end())
                effect.pointerSlotWrites.push_back(candidate);
        }

        static void addPointerSlotStoreEffect(PointerParamEffectSummary& effect,
                                              std::uint64_t slotOffset, unsigned valueArgNo)
        {
            const PointerSlotStoreEffect candidate{slotOffset, valueArgNo};
            if (std::find(effect.pointerSlotStores.begin(), effect.pointerSlotStores.end(),
                          candidate) == effect.pointerSlotStores.end())
            {
                effect.pointerSlotStores.push_back(candidate);
            }
        }

        static bool isEmptyParamEffect(const PointerParamEffectSummary& effect)
        {
            return !effect.hasAnyEffect();
        }

        static void trimTrailingEmptyParamEffects(FunctionSummary& summary)
        {
            while (!summary.paramEffects.empty() && isEmptyParamEffect(summary.paramEffects.back()))
            {
                summary.paramEffects.pop_back();
            }
        }

        // Records in @effect a write whose size is the parameter @sizeParam of the function.
        // Sized by two parameters, or by one that the summary cannot name, the write is one of
        // unknown size.
        static void addWriteSizedByParam(PointerParamEffectSummary& effect, unsigned sizeParam)
        {
            constexpr unsigned greatestSizeParam = 0xffff;
            if (effect.hasUnknownWrite)
                return;
            if (sizeParam > greatestSizeParam ||
                (effect.hasWriteSizedByParam && effect.writeSizeParam != sizeParam))
            {
                effect.hasUnknownWrite = true;
                return;
            }
            effect.hasWriteSizedByParam = true;
            effect.writeSizeParam = sizeParam;
        }

        static void mergeParamEffect(PointerParamEffectSummary& dst,
                                     const PointerParamEffectSummary& src)
        {
            for (const ByteRange& rr : src.readBeforeWriteRanges)
                addRange(dst.readBeforeWriteRanges, rr.begin, rr.end);
            for (const ByteRange& wr : src.writeRanges)
                addRange(dst.writeRanges, wr.begin, wr.end);
            for (const ByteRange& wr : src.vaListWriteRanges)
                addRange(dst.vaListWriteRanges, wr.begin, wr.end);
            for (const PointerSlotWriteEffect& slotWrite : src.pointerSlotWrites)
            {
                addPointerSlotWriteEffect(dst, slotWrite.slotOffset, slotWrite.writeSizeBytes,
                                          slotWrite.pointeeOffset, slotWrite.vaList);
            }
            for (const PointerSlotStoreEffect& slotStore : src.pointerSlotStores)
                addPointerSlotStoreEffect(dst, slotStore.slotOffset, slotStore.valueArgNo);
            dst.hasUnknownReadBeforeWrite |= src.hasUnknownReadBeforeWrite;
            if (src.hasWriteSizedByParam)
                addWriteSizedByParam(dst, src.writeSizeParam);
            dst.hasUnknownWrite |= src.hasUnknownWrite;
        }

        // Callers must not inherit write claims from a non-converged dataflow:
        // keep them as "maybe written", which already means "do not warn".
        // readBeforeWriteRanges are kept: they are a sound subset.
        static void downgradeWriteClaims(FunctionSummary& summary)
        {
            for (PointerParamEffectSummary& effect : summary.paramEffects)
            {
                if (!effect.hasAnyEffect())
                    continue;
                effect.writeRanges.clear();
                effect.vaListWriteRanges.clear();
                effect.pointerSlotWrites.clear();
                effect.pointerSlotStores.clear();
                effect.hasUnknownWrite = true;
            }
        }

        // Keeps in @summary each va_list write of @writes that every path from the entry of @F
        // to a return makes, in one block or in several: a write of the same bytes of the same
        // destination in each.
        static void keepVaListWritesMadeOnEveryPath(const llvm::Function& F,
                                                    llvm::ArrayRef<PendingVaListWrite> writes,
                                                    FunctionSummary& summary)
        {
            using Destination =
                std::tuple<unsigned, bool, std::uint64_t, std::uint64_t, std::uint64_t>;
            std::map<Destination, llvm::SmallPtrSet<const llvm::BasicBlock*, 4>> blocks;
            for (const PendingVaListWrite& write : writes)
            {
                blocks[{write.argNo, write.throughSlot, write.slotOffset, write.begin, write.size}]
                    .insert(write.block);
            }
            for (const auto& [destination, writers] : blocks)
            {
                if (!isOnEveryPathToReturn(F, writers))
                    continue;
                const auto& [argNo, throughSlot, slotOffset, begin, size] = destination;
                PointerParamEffectSummary& effect = summary.paramEffects[argNo];
                if (throughSlot)
                    addPointerSlotWriteEffect(effect, slotOffset, size, begin, true);
                else
                    addRange(effect.vaListWriteRanges, begin, saturatingAdd(begin, size));
            }
        }

        static bool mergeFunctionSummary(FunctionSummary& dst, const FunctionSummary& src)
        {
            bool changed = false;
            if (dst.paramEffects.size() < src.paramEffects.size())
            {
                dst.paramEffects.resize(src.paramEffects.size());
                changed = true;
            }

            for (std::size_t i = 0; i < src.paramEffects.size(); ++i)
            {
                const PointerParamEffectSummary before = dst.paramEffects[i];
                mergeParamEffect(dst.paramEffects[i], src.paramEffects[i]);
                if (!(before == dst.paramEffects[i]))
                    changed = true;
            }

            const std::size_t beforeSize = dst.paramEffects.size();
            trimTrailingEmptyParamEffects(dst);
            if (dst.paramEffects.size() != beforeSize)
                changed = true;
            return changed;
        }

        static ExternalSummaryMapByName
        importExternalSummaryMap(const UninitializedSummaryIndex* externalSummaries)
        {
            ExternalSummaryMapByName out;
            if (!externalSummaries)
                return out;

            out.reserve(externalSummaries->functions.size());
            for (const auto& entry : externalSummaries->functions)
            {
                FunctionSummary summary;
                summary.paramEffects.resize(entry.second.paramEffects.size());

                for (std::size_t paramIdx = 0; paramIdx < entry.second.paramEffects.size();
                     ++paramIdx)
                {
                    const UninitializedSummaryParamEffect& srcEffect =
                        entry.second.paramEffects[paramIdx];
                    PointerParamEffectSummary& dstEffect = summary.paramEffects[paramIdx];

                    for (const UninitializedSummaryRange& rr : srcEffect.readBeforeWriteRanges)
                    {
                        addRange(dstEffect.readBeforeWriteRanges, rr.begin, rr.end);
                    }
                    for (const UninitializedSummaryRange& wr : srcEffect.writeRanges)
                    {
                        addRange(dstEffect.writeRanges, wr.begin, wr.end);
                    }
                    for (const UninitializedSummaryRange& wr : srcEffect.vaListWriteRanges)
                    {
                        addRange(dstEffect.vaListWriteRanges, wr.begin, wr.end);
                    }
                    for (const UninitializedSummaryPointerSlotWrite& slotWrite :
                         srcEffect.pointerSlotWrites)
                    {
                        addPointerSlotWriteEffect(dstEffect, slotWrite.slotOffset,
                                                  slotWrite.writeSizeBytes, slotWrite.pointeeOffset,
                                                  slotWrite.vaList);
                    }
                    for (const UninitializedSummaryPointerSlotStore& slotStore :
                         srcEffect.pointerSlotStores)
                    {
                        addPointerSlotStoreEffect(dstEffect, slotStore.slotOffset,
                                                  slotStore.valueArgNo);
                    }
                    dstEffect.hasUnknownReadBeforeWrite = srcEffect.hasUnknownReadBeforeWrite;
                    dstEffect.hasUnknownWrite = srcEffect.hasUnknownWrite;
                    dstEffect.hasWriteSizedByParam = srcEffect.hasWriteSizedByParam;
                    dstEffect.writeSizeParam = srcEffect.writeSizeParam;
                }

                trimTrailingEmptyParamEffects(summary);
                // An empty summary is kept: complete, it says "writes nothing" (#157).
                summary.complete = entry.second.complete;
                out.emplace(entry.first, std::move(summary));
            }

            return out;
        }

        static bool shouldExportFunctionSummary(const llvm::Function& F)
        {
            if (F.isDeclaration())
                return false;
            if (!F.hasName() || F.getName().empty())
                return false;
            // Cross-TU exchange by symbol name is meaningful only for externally
            // visible functions.
            if (F.hasLocalLinkage())
                return false;
            return true;
        }

        static bool resolvePointerSlotBaseFromLoadedPointer(const llvm::Value* ptrOperand,
                                                            const TrackedObjectContext& tracked,
                                                            const llvm::DataLayout& DL,
                                                            unsigned& outObjectIdx,
                                                            std::uint64_t& outSlotOffset,
                                                            bool& outHasConstSlotOffset)
        {
            if (!ptrOperand || !ptrOperand->getType()->isPointerTy())
                return false;

            const llvm::Value* stripped = ptrOperand->stripPointerCasts();
            const auto* LI = llvm::dyn_cast<llvm::LoadInst>(stripped);
            if (!LI)
                return false;

            return resolveTrackedObjectBase(LI->getPointerOperand(), tracked, DL, outObjectIdx,
                                            outSlotOffset, outHasConstSlotOffset);
        }

        // How @I changes the pointer that the tracked object @objectIdx holds at @slotOffset.
        enum class SlotWrite
        {
            None,
            // A store of a pointer over the whole slot, or a call that leaves one there.
            StoreOfPointer,
            // A store over part of the slot or at an unknown offset, or a call that may write
            // the slot through the object it is given.
            Other
        };

        // With StoreOfPointer, @stored is the pointer left in the slot.
        static SlotWrite classifySlotWrite(const llvm::Instruction& I, unsigned objectIdx,
                                           std::uint64_t slotOffset,
                                           const TrackedObjectContext& tracked,
                                           const llvm::DataLayout& DL, const llvm::Value*& stored)
        {
            unsigned writtenObject = 0;
            std::uint64_t offset = 0;
            bool hasConstOffset = false;
            if (const auto* SI = llvm::dyn_cast<llvm::StoreInst>(&I))
            {
                if (!resolveTrackedObjectBase(SI->getPointerOperand(), tracked, DL, writtenObject,
                                              offset, hasConstOffset) ||
                    writtenObject != objectIdx)
                {
                    return SlotWrite::None;
                }
                if (!hasConstOffset)
                    return SlotWrite::Other;
                const std::uint64_t size =
                    getTypeStoreSizeBytes(SI->getValueOperand()->getType(), DL);
                if (offset >= saturatingAdd(slotOffset, DL.getPointerSize()) ||
                    saturatingAdd(offset, size) <= slotOffset)
                {
                    return SlotWrite::None;
                }
                if (offset != slotOffset || !SI->getValueOperand()->getType()->isPointerTy())
                    return SlotWrite::Other;
                stored = SI->getValueOperand()->stripPointerCasts();
                return SlotWrite::StoreOfPointer;
            }
            const auto* CB = llvm::dyn_cast<llvm::CallBase>(&I);
            if (!CB || CB->onlyReadsMemory() || llvm::isa<llvm::DbgInfoIntrinsic>(CB))
                return SlotWrite::None;
            const std::uint64_t slotEnd = saturatingAdd(slotOffset, DL.getPointerSize());
            // A memset, memcpy or memmove of a known length writes only those bytes: at -O0,
            // the padding of a structure that its initializer sets to zero.
            if (const auto* MI = llvm::dyn_cast<llvm::MemIntrinsic>(CB))
            {
                if (!resolveTrackedObjectBase(MI->getRawDest(), tracked, DL, writtenObject, offset,
                                              hasConstOffset) ||
                    writtenObject != objectIdx)
                {
                    return SlotWrite::None;
                }
                const auto* length = llvm::dyn_cast<llvm::ConstantInt>(MI->getLength());
                if (!length || !hasConstOffset)
                    return SlotWrite::Other;
                return offset < slotEnd &&
                               slotOffset < saturatingAdd(offset, length->getZExtValue())
                           ? SlotWrite::Other
                           : SlotWrite::None;
            }
            // A function with a complete summary writes, through each of its parameters, only
            // the bytes that the summary gives, and leaves in the slot the argument that it names
            // there. Any other function may write the slot through the object it is given.
            const llvm::Function* callee = directCallee(*CB);
            const FunctionSummary* summary =
                callee && tracked.callees ? findCalleeSummary(*callee, *tracked.callees) : nullptr;
            if (summary && !summary->complete)
                summary = nullptr;
            const llvm::Value* left = nullptr;
            for (unsigned argNo = 0; argNo < CB->arg_size(); ++argNo)
            {
                const llvm::Value* arg = CB->getArgOperand(argNo);
                if (!arg->getType()->isPointerTy() || CB->onlyReadsMemory(argNo) ||
                    !resolveTrackedObjectBase(arg, tracked, DL, writtenObject, offset,
                                              hasConstOffset) ||
                    writtenObject != objectIdx)
                {
                    continue;
                }
                if (!summary || !hasConstOffset || argNo >= callee->arg_size())
                    return SlotWrite::Other;
                if (argNo >= summary->paramEffects.size())
                    continue;
                const PointerParamEffectSummary& effect = summary->paramEffects[argNo];
                bool leaves = false;
                for (const PointerSlotStoreEffect& slotStore : effect.pointerSlotStores)
                {
                    if (saturatingAdd(offset, slotStore.slotOffset) != slotOffset)
                        continue;
                    if (slotStore.valueArgNo >= CB->arg_size())
                        return SlotWrite::Other;
                    const llvm::Value* value =
                        CB->getArgOperand(slotStore.valueArgNo)->stripPointerCasts();
                    if (left && left != value)
                        return SlotWrite::Other;
                    left = value;
                    leaves = true;
                }
                if (leaves)
                    continue;
                if (effect.hasUnknownWrite || effect.hasWriteSizedByParam)
                    return SlotWrite::Other;
                for (const RangeSet* writes : {&effect.writeRanges, &effect.vaListWriteRanges})
                {
                    for (const ByteRange& write : *writes)
                    {
                        if (saturatingAdd(offset, write.begin) < slotEnd &&
                            slotOffset < saturatingAdd(offset, write.end))
                        {
                            return SlotWrite::Other;
                        }
                    }
                }
            }
            if (!left)
                return SlotWrite::None;
            stored = left;
            return SlotWrite::StoreOfPointer;
        }

        // The pointer that the slot at @slotOffset of the tracked object @objectIdx holds when
        // @at runs: the one held there when the function was entered (true, @held left null), or
        // the one that every store of this function that reaches @at wrote there (true, @held
        // set). False when the stores that reach it write different pointers, when the pointer of
        // the entry and a store both reach it, or when another write may change it.
        static bool resolvePointerHeldAt(const llvm::Instruction& at, unsigned objectIdx,
                                         std::uint64_t slotOffset,
                                         const TrackedObjectContext& tracked,
                                         const llvm::DataLayout& DL, const llvm::Value*& held)
        {
            held = nullptr;
            bool known = true;
            bool fromEntry = false;
            // Whether @BB writes the slot before @before, or before its end without one; the
            // last such write sets @held or makes the pointer unknown.
            const auto lastWriteIn = [&](const llvm::BasicBlock& BB,
                                         const llvm::Instruction* before) -> bool
            {
                auto it = before ? std::next(before->getReverseIterator()) : BB.rbegin();
                for (; it != BB.rend(); ++it)
                {
                    const llvm::Value* value = nullptr;
                    const SlotWrite write =
                        classifySlotWrite(*it, objectIdx, slotOffset, tracked, DL, value);
                    if (write == SlotWrite::None)
                        continue;
                    if (write == SlotWrite::Other)
                    {
                        known = false;
                        return true;
                    }
                    if (held && held != value)
                        known = false;
                    held = value;
                    return true;
                }
                return false;
            };

            const llvm::BasicBlock* start = at.getParent();
            if (!lastWriteIn(*start, &at))
            {
                llvm::SmallPtrSet<const llvm::BasicBlock*, 16> visited;
                llvm::SmallVector<const llvm::BasicBlock*, 16> worklist;
                const auto enterPredecessors = [&](const llvm::BasicBlock& BB)
                {
                    if (BB.isEntryBlock())
                        fromEntry = true;
                    for (const llvm::BasicBlock* pred : llvm::predecessors(&BB))
                    {
                        if (visited.insert(pred).second)
                            worklist.push_back(pred);
                    }
                };
                enterPredecessors(*start);
                while (!worklist.empty() && known)
                {
                    const llvm::BasicBlock* BB = worklist.pop_back_val();
                    if (!lastWriteIn(*BB, nullptr))
                        enterPredecessors(*BB);
                }
            }
            return known && !(held && fromEntry);
        }

        // Keeps in @summary each pointer that @F leaves, on every path to a return, in a slot of
        // what one of its parameters points to, where it is the value of one of its parameters:
        // one that it stores there, or that a function it calls leaves there.
        static void keepPointersLeftInSlots(const llvm::Function& F,
                                            const TrackedObjectContext& tracked,
                                            const llvm::DataLayout& DL, FunctionSummary& summary)
        {
            llvm::SmallVector<const llvm::ReturnInst*, 4> returns;
            for (const llvm::BasicBlock& BB : F)
            {
                if (const auto* ret = llvm::dyn_cast<llvm::ReturnInst>(BB.getTerminator()))
                    returns.push_back(ret);
            }

            // The slots of the parameters where a store or a call may leave a pointer.
            llvm::SmallVector<std::pair<unsigned, std::uint64_t>, 8> slots;
            const auto noteSlot = [&](const llvm::Value* ptr, std::uint64_t slotOffset)
            {
                unsigned objectIdx = 0;
                std::uint64_t offset = 0;
                bool hasConstOffset = false;
                if (!resolveTrackedObjectBase(ptr, tracked, DL, objectIdx, offset,
                                              hasConstOffset) ||
                    !hasConstOffset || !isParamObject(tracked.objects[objectIdx]) ||
                    !tracked.objects[objectIdx].param)
                {
                    return;
                }
                const std::pair<unsigned, std::uint64_t> slot{objectIdx,
                                                              saturatingAdd(offset, slotOffset)};
                if (std::find(slots.begin(), slots.end(), slot) == slots.end())
                    slots.push_back(slot);
            };
            for (const llvm::Instruction& I : llvm::instructions(F))
            {
                if (const auto* SI = llvm::dyn_cast<llvm::StoreInst>(&I))
                {
                    if (SI->getValueOperand()->getType()->isPointerTy())
                        noteSlot(SI->getPointerOperand(), 0);
                    continue;
                }
                const auto* CB = llvm::dyn_cast<llvm::CallBase>(&I);
                const llvm::Function* callee = CB ? directCallee(*CB) : nullptr;
                const FunctionSummary* calleeSummary =
                    callee && tracked.callees ? findCalleeSummary(*callee, *tracked.callees)
                                              : nullptr;
                if (!calleeSummary || !calleeSummary->complete)
                    continue;
                const std::size_t count =
                    std::min<std::size_t>(CB->arg_size(), calleeSummary->paramEffects.size());
                for (std::size_t argNo = 0; argNo < count; ++argNo)
                {
                    for (const PointerSlotStoreEffect& slotStore :
                         calleeSummary->paramEffects[argNo].pointerSlotStores)
                    {
                        noteSlot(CB->getArgOperand(static_cast<unsigned>(argNo)),
                                 slotStore.slotOffset);
                    }
                }
            }

            for (const auto& [objectIdx, slotOffset] : slots)
            {
                const llvm::Argument* value = nullptr;
                const auto leavesValue = [&](const llvm::ReturnInst* ret)
                {
                    const llvm::Value* held = nullptr;
                    if (!resolvePointerHeldAt(*ret, objectIdx, slotOffset, tracked, DL, held) ||
                        !held)
                    {
                        return false;
                    }
                    const auto* arg = llvm::dyn_cast<llvm::Argument>(
                        peelPointerFromSingleStoreSlot(held)->stripPointerCasts());
                    if (!arg || (value && value != arg))
                        return false;
                    value = arg;
                    return true;
                };
                if (!returns.empty() && llvm::all_of(returns, leavesValue))
                {
                    addPointerSlotStoreEffect(
                        getParamEffect(summary, *tracked.objects[objectIdx].param), slotOffset,
                        value->getArgNo());
                }
            }
        }

        static bool hasCtorToken(llvm::StringRef symbol, llvm::StringRef token)
        {
            std::size_t pos = symbol.find(token);
            while (pos != llvm::StringRef::npos)
            {
                const std::size_t nextPos = pos + token.size();
                if (nextPos >= symbol.size())
                    return true;

                const char next = symbol[nextPos];
                if (next == 'E' || next == 'B' || next == 'v' || next == 'I')
                    return true;

                pos = symbol.find(token, pos + 1);
            }
            return false;
        }

        static bool isLikelyCppConstructorSymbol(llvm::StringRef symbol)
        {
            if (!symbol.starts_with("_Z"))
                return false;
            return hasCtorToken(symbol, "C1") || hasCtorToken(symbol, "C2") ||
                   hasCtorToken(symbol, "C3");
        }

        static bool isLikelyCppAssignmentOperatorSymbol(llvm::StringRef symbol)
        {
            if (!symbol.starts_with("_Z"))
                return false;
            return symbol.contains("aSE");
        }

        static bool isLikelyCppMethodSymbol(llvm::StringRef symbol)
        {
            return symbol.starts_with("_ZN");
        }

        static bool getDebugObjectPointerArgIndex(const llvm::Function& callee,
                                                  unsigned& outObjectArgIdx)
        {
            const llvm::DISubprogram* SP = callee.getSubprogram();
            if (!SP)
                return false;

            // The argument spilled to the slot that declares the object pointer is `this`,
            // whatever the ABI did to the parameters around it. Position below is the fallback.
            for (const llvm::Argument& arg : callee.args())
            {
                if (const llvm::DILocalVariable* var = spilledParameter(arg);
                    var && var->isObjectPointer())
                {
                    outObjectArgIdx = arg.getArgNo();
                    return true;
                }
            }

            const auto* subroutineType =
                llvm::dyn_cast_or_null<llvm::DISubroutineType>(SP->getType());
            if (!subroutineType)
                return false;

            const auto typeArray = subroutineType->getTypeArray();
            if (typeArray.size() < 2)
                return false; // [0] return type, [1..] params

            bool hasDebugObjectParamIdx = false;
            unsigned debugObjectParamIdx = 0;
            for (unsigned i = 1; i < typeArray.size(); ++i)
            {
                const auto* paramType = llvm::dyn_cast_or_null<llvm::DIDerivedType>(typeArray[i]);
                if (!paramType)
                    continue;
                if (!(paramType->getFlags() & llvm::DINode::FlagObjectPointer))
                    continue;
                debugObjectParamIdx = i - 1;
                hasDebugObjectParamIdx = true;
                break;
            }

            if (!hasDebugObjectParamIdx)
                return false;

            const unsigned irArgCount = static_cast<unsigned>(callee.arg_size());
            const unsigned debugParamCount = static_cast<unsigned>(typeArray.size() - 1);
            if (irArgCount < debugParamCount)
                return false;

            // Hidden ABI-only params (e.g. sret) are lowered in front of source-level params.
            const unsigned hiddenPrefix = irArgCount - debugParamCount;
            const unsigned objectArgIdx = hiddenPrefix + debugObjectParamIdx;
            if (objectArgIdx >= irArgCount)
                return false;

            outObjectArgIdx = objectArgIdx;
            return true;
        }

        static bool getLikelyCppMethodReceiverArgIndex(const llvm::Function& callee,
                                                       unsigned& outReceiverIdx)
        {
            if (getDebugObjectPointerArgIndex(callee, outReceiverIdx))
                return true;

            if (!isLikelyCppMethodSymbol(callee.getName()))
                return false;

            unsigned receiverIdx = 0;
            for (const llvm::Argument& arg : callee.args())
            {
                if (!arg.hasStructRetAttr())
                    break;
                ++receiverIdx;
            }

            if (receiverIdx >= static_cast<unsigned>(callee.arg_size()))
                return false;
            outReceiverIdx = receiverIdx;
            return true;
        }

        static bool isLikelyDefaultConstructorThisArg(const llvm::CallBase& CB,
                                                      const llvm::Function* callee, unsigned argIdx)
        {
            if (!callee || argIdx != 0)
                return false;
            if (!isLikelyCppConstructorSymbol(callee->getName()))
                return false;
            // Itanium ABI: default constructor call usually carries only the `this` pointer.
            return CB.arg_size() == 1;
        }

        static void markConstructedOnPointerOperand(const llvm::Value* ptrOperand,
                                                    const TrackedObjectContext& tracked,
                                                    const llvm::DataLayout& DL,
                                                    llvm::BitVector* constructedSeen)
        {
            if (!constructedSeen || !ptrOperand || !ptrOperand->getType()->isPointerTy())
                return;

            unsigned objectIdx = 0;
            std::uint64_t baseOffset = 0;
            bool hasConstOffset = false;
            if (!resolveTrackedObjectBase(ptrOperand, tracked, DL, objectIdx, baseOffset,
                                          hasConstOffset))
            {
                return;
            }

            if (objectIdx >= constructedSeen->size())
                return;
            if (!isAllocaObject(tracked.objects[objectIdx]))
                return;

            constructedSeen->set(objectIdx);
        }

        static void markDefaultCtorOnPointerOperand(const llvm::Value* ptrOperand,
                                                    const TrackedObjectContext& tracked,
                                                    const llvm::DataLayout& DL,
                                                    llvm::BitVector* defaultCtorSeen)
        {
            if (!defaultCtorSeen || !ptrOperand || !ptrOperand->getType()->isPointerTy())
                return;

            unsigned objectIdx = 0;
            std::uint64_t baseOffset = 0;
            bool hasConstOffset = false;
            if (!resolveTrackedObjectBase(ptrOperand, tracked, DL, objectIdx, baseOffset,
                                          hasConstOffset))
            {
                return;
            }

            if (objectIdx >= defaultCtorSeen->size())
                return;
            if (!isAllocaObject(tracked.objects[objectIdx]))
                return;

            if (!defaultCtorSeen->test(objectIdx))
            {
                const TrackedMemoryObject& obj = tracked.objects[objectIdx];
                const llvm::Function* F = obj.alloca ? obj.alloca->getFunction() : nullptr;
                coretrace::log(coretrace::Level::Debug,
                               "[uninit][ctor] func={} local={} default_ctor_detected=yes "
                               "action=mark_default_ctor\n",
                               F ? F->getName().str() : std::string("<unknown-func>"),
                               getTrackedObjectName(obj));
            }
            defaultCtorSeen->set(objectIdx);
        }

        // A write of @writeSizeBytes from @writeOffsetBytes past @ptrOperand; a size of zero
        // writes to the end of the object. With @vaListWrite, the write is that va_start or
        // va_copy, or a call that makes one: the summary of the function keeps it only made
        // before every return. @heldDepth counts the pointers followed from the slots that held
        // them.
        static void markKnownWriteOnPointerOperand(
            const llvm::Value* ptrOperand, const TrackedObjectContext& tracked,
            const llvm::DataLayout& DL, InitRangeState& initialized, llvm::BitVector* writeSeen,
            FunctionSummary* currentSummary, std::uint64_t writeSizeBytes = 0,
            std::uint64_t writeOffsetBytes = 0, const llvm::Instruction* vaListWrite = nullptr,
            unsigned heldDepth = 0)
        {
            if (!ptrOperand || !ptrOperand->getType()->isPointerTy())
                return;

            unsigned slotObjectIdx = 0;
            std::uint64_t slotOffset = 0;
            bool hasConstSlotOffset = false;
            const bool hasSlotBase = resolvePointerSlotBaseFromLoadedPointer(
                ptrOperand, tracked, DL, slotObjectIdx, slotOffset, hasConstSlotOffset);
            if (hasSlotBase)
            {
                const TrackedMemoryObject& slotObj = tracked.objects[slotObjectIdx];
                if (currentSummary && isParamObject(slotObj) && slotObj.param)
                {
                    PointerParamEffectSummary& paramEffect =
                        getParamEffect(*currentSummary, *slotObj.param);
                    if (!hasConstSlotOffset)
                    {
                        paramEffect.hasUnknownWrite = true;
                        return;
                    }

                    // The write goes where the slot points when it is made: through the pointer
                    // that the caller left there, or through the one that this function stored
                    // there since. Where that depends on the path, it goes nowhere known.
                    constexpr unsigned maxHeldDepth = 4;
                    const llvm::Value* held = nullptr;
                    if (!resolvePointerHeldAt(
                            llvm::cast<llvm::LoadInst>(*ptrOperand->stripPointerCasts()),
                            slotObjectIdx, slotOffset, tracked, DL, held))
                    {
                        return;
                    }
                    if (held)
                    {
                        if (heldDepth < maxHeldDepth)
                        {
                            markKnownWriteOnPointerOperand(
                                held, tracked, DL, initialized, writeSeen, currentSummary,
                                writeSizeBytes, writeOffsetBytes, vaListWrite, heldDepth + 1);
                        }
                        return;
                    }

                    if (vaListWrite)
                    {
                        noteVaListWrite(tracked, *vaListWrite, *slotObj.param, true, slotOffset,
                                        writeOffsetBytes, writeSizeBytes);
                    }
                    else
                    {
                        addPointerSlotWriteEffect(paramEffect, slotOffset, writeSizeBytes,
                                                  writeOffsetBytes, false);
                    }
                    return;
                }
            }

            unsigned objectIdx = 0;
            std::uint64_t baseOffset = 0;
            bool hasConstOffset = false;
            if (!resolveTrackedObjectBase(ptrOperand, tracked, DL, objectIdx, baseOffset,
                                          hasConstOffset))
            {
                return;
            }

            const TrackedMemoryObject& obj = tracked.objects[objectIdx];
            const std::uint64_t mappedBegin = saturatingAdd(baseOffset, writeOffsetBytes);
            const std::uint64_t mappedEnd =
                writeSizeBytes > 0 ? saturatingAdd(mappedBegin, writeSizeBytes)
                                   : saturatingAdd(baseOffset, getObjectFullRangeEnd(obj));
            if (hasConstOffset)
            {
                std::uint64_t clippedBegin = 0;
                std::uint64_t clippedEnd = 0;
                if (clipRangeToObject(obj, mappedBegin, mappedEnd, clippedBegin, clippedEnd))
                {
                    addRange(initialized[objectIdx], clippedBegin, clippedEnd);
                }
            }

            if (isAllocaObject(obj))
            {
                if (writeSeen && objectIdx < writeSeen->size())
                    writeSeen->set(objectIdx);
                return;
            }

            if (!currentSummary || !isParamObject(obj) || !obj.param)
                return;

            PointerParamEffectSummary& effect = getParamEffect(*currentSummary, *obj.param);
            if (hasConstOffset)
            {
                std::uint64_t clippedBegin = 0;
                std::uint64_t clippedEnd = 0;
                if (clipRangeToObject(obj, mappedBegin, mappedEnd, clippedBegin, clippedEnd))
                {
                    if (vaListWrite)
                    {
                        noteVaListWrite(tracked, *vaListWrite, *obj.param, false, 0, clippedBegin,
                                        clippedEnd - clippedBegin);
                    }
                    else
                    {
                        addRange(effect.writeRanges, clippedBegin, clippedEnd);
                    }
                }
            }
            else
            {
                effect.hasUnknownWrite = true;
            }
        }

        // With @sizedBy, the write is one whose size is that parameter of the function: it
        // writes nothing when the parameter is zero, which the summary keeps for the callers.
        static void markPotentialWriteOnPointerOperand(const llvm::Value* ptrOperand,
                                                       const TrackedObjectContext& tracked,
                                                       const llvm::DataLayout& DL,
                                                       llvm::BitVector* writeSeen,
                                                       FunctionSummary* currentSummary,
                                                       const llvm::Argument* sizedBy = nullptr)
        {
            if (!ptrOperand || !ptrOperand->getType()->isPointerTy())
                return;

            unsigned objectIdx = 0;
            std::uint64_t baseOffset = 0;
            bool hasConstOffset = false;
            if (!resolveTrackedObjectBase(ptrOperand, tracked, DL, objectIdx, baseOffset,
                                          hasConstOffset))
            {
                return;
            }

            const TrackedMemoryObject& obj = tracked.objects[objectIdx];
            if (isAllocaObject(obj))
            {
                if (writeSeen && objectIdx < writeSeen->size())
                    writeSeen->set(objectIdx);
                return;
            }

            if (!currentSummary || !isParamObject(obj) || !obj.param)
                return;
            PointerParamEffectSummary& effect = getParamEffect(*currentSummary, *obj.param);
            if (sizedBy)
                addWriteSizedByParam(effect, sizedBy->getArgNo());
            else
                effect.hasUnknownWrite = true;
        }

        static std::uint64_t inferWriteSizeFromPointerOperand(const llvm::Value* ptrOperand,
                                                              const llvm::DataLayout& DL)
        {
            if (!ptrOperand || !ptrOperand->getType()->isPointerTy())
                return 0;

            const llvm::Value* base = ptrOperand->stripPointerCasts();
            if (const auto* GEP = llvm::dyn_cast<llvm::GEPOperator>(base))
                return getTypeStoreSizeBytes(GEP->getResultElementType(), DL);

            return 0;
        }

        static void markGuaranteedCtorOrSRetWriteOnPointerOperand(
            const llvm::Value* ptrOperand, const TrackedObjectContext& tracked,
            const llvm::DataLayout& DL, InitRangeState& initialized, llvm::BitVector* writeSeen,
            FunctionSummary* currentSummary, bool requireKnownSize = false)
        {
            const std::uint64_t inferredSize = inferWriteSizeFromPointerOperand(ptrOperand, DL);
            if (requireKnownSize && inferredSize == 0)
                return;
            markKnownWriteOnPointerOperand(ptrOperand, tracked, DL, initialized, writeSeen,
                                           currentSummary, inferredSize);
        }

        static bool declarationCallReturnIsControlChecked(const llvm::CallBase& CB)
        {
            if (CB.getType()->isVoidTy())
                return true;
            if (CB.use_empty())
                return false;

            llvm::SmallPtrSet<const llvm::Value*, 32> visited;
            llvm::SmallVector<const llvm::Value*, 16> worklist;
            worklist.push_back(&CB);

            while (!worklist.empty())
            {
                const llvm::Value* current = worklist.pop_back_val();
                if (!visited.insert(current).second)
                    continue;

                for (const llvm::Use& U : current->uses())
                {
                    const llvm::User* user = U.getUser();
                    if (const auto* BI = llvm::dyn_cast<llvm::BranchInst>(user))
                    {
                        if (BI->isConditional() && BI->getCondition() == current)
                            return true;
                        continue;
                    }
                    if (const auto* SI = llvm::dyn_cast<llvm::SwitchInst>(user))
                    {
                        if (SI->getCondition() == current)
                            return true;
                        continue;
                    }
                    if (const auto* Sel = llvm::dyn_cast<llvm::SelectInst>(user))
                    {
                        if (Sel->getCondition() == current)
                            return true;
                    }

                    if (const auto* St = llvm::dyn_cast<llvm::StoreInst>(user))
                    {
                        if (St->getValueOperand() != current)
                            continue;
                        const auto* slot = llvm::dyn_cast<llvm::AllocaInst>(
                            St->getPointerOperand()->stripPointerCasts());
                        if (!slot || !slot->isStaticAlloca())
                            continue;
                        for (const llvm::Use& slotUse : slot->uses())
                        {
                            const auto* slotLoad =
                                llvm::dyn_cast<llvm::LoadInst>(slotUse.getUser());
                            if (!slotLoad)
                                continue;
                            if (slotLoad->getPointerOperand()->stripPointerCasts() != slot)
                                continue;
                            worklist.push_back(slotLoad);
                        }
                        continue;
                    }

                    if (llvm::isa<llvm::CastInst>(user) || llvm::isa<llvm::PHINode>(user) ||
                        llvm::isa<llvm::SelectInst>(user) || llvm::isa<llvm::CmpInst>(user) ||
                        llvm::isa<llvm::FreezeInst>(user))
                    {
                        worklist.push_back(user);
                    }
                }
            }

            return false;
        }

        struct ExternalReadSinkSignature
        {
            llvm::StringRef sinkName;
            unsigned pointerArgIndex = 0;
            unsigned reserved = 0;
        };

        static std::optional<ExternalReadSinkSignature>
        resolveExternalReadSinkSignature(const llvm::Function* callee, bool asDeclaration)
        {
            if (!callee || !asDeclaration || callee->isIntrinsic())
                return std::nullopt;

            const llvm::StringRef calleeName = canonicalExternalCalleeName(callee->getName());
            if (calleeName == "write" || calleeName == "send" || calleeName == "sendto")
                return ExternalReadSinkSignature{calleeName, 1u};

            if (calleeName == "fwrite" || calleeName == "fwrite_unlocked")
                return ExternalReadSinkSignature{calleeName, 0u};

            return std::nullopt;
        }

        struct ExternalReadSinkSpec
        {
            llvm::StringRef sinkName;
            std::uint64_t readSizeBytes = 0;
            unsigned pointerArgIndex = 0;
            unsigned reserved = 0;
        };

        static std::optional<ExternalReadSinkSpec>
        resolveExternalReadSinkSpec(const llvm::CallBase& CB, const llvm::Function* callee,
                                    bool asDeclaration)
        {
            const std::optional<ExternalReadSinkSignature> signature =
                resolveExternalReadSinkSignature(callee, asDeclaration);
            if (!signature)
                return std::nullopt;

            if (signature->sinkName == "write" || signature->sinkName == "send" ||
                signature->sinkName == "sendto")
            {
                if (CB.arg_size() <= 2)
                    return std::nullopt;

                const auto* sizeConst = llvm::dyn_cast<llvm::ConstantInt>(CB.getArgOperand(2));
                if (!sizeConst)
                    return std::nullopt;

                const std::uint64_t size = sizeConst->getZExtValue();
                if (size == 0)
                    return std::nullopt;

                return ExternalReadSinkSpec{.sinkName = signature->sinkName,
                                            .readSizeBytes = size,
                                            .pointerArgIndex = signature->pointerArgIndex};
            }

            if (signature->sinkName == "fwrite" || signature->sinkName == "fwrite_unlocked")
            {
                if (CB.arg_size() <= 2)
                    return std::nullopt;

                const auto* sizeConst = llvm::dyn_cast<llvm::ConstantInt>(CB.getArgOperand(1));
                const auto* countConst = llvm::dyn_cast<llvm::ConstantInt>(CB.getArgOperand(2));
                if (!sizeConst || !countConst)
                    return std::nullopt;

                const std::uint64_t elemSize = sizeConst->getZExtValue();
                const std::uint64_t count = countConst->getZExtValue();
                if (elemSize == 0 || count == 0)
                    return std::nullopt;
                if (count > std::numeric_limits<std::uint64_t>::max() / elemSize)
                    return std::nullopt;

                return ExternalReadSinkSpec{.sinkName = signature->sinkName,
                                            .readSizeBytes = elemSize * count,
                                            .pointerArgIndex = signature->pointerArgIndex};
            }

            return std::nullopt;
        }

        static bool isKnownMemsetLikeDeclarationArg(const llvm::Function& callee, unsigned argIdx)
        {
            if (argIdx != 0)
                return false;

            const llvm::StringRef name = callee.getName();
            return name == "memset" || name == "__memset_chk" || name.contains("memset");
        }

        static bool isKnownBzeroLikeDeclarationArg(const llvm::Function& callee, unsigned argIdx)
        {
            if (argIdx != 0)
                return false;

            const llvm::StringRef name = callee.getName();
            return name == "bzero" || name == "explicit_bzero" || name.contains("bzero");
        }

        static bool isLikelyStatusOutParamDeclarationArg(const llvm::CallBase& CB,
                                                         const llvm::Function& callee,
                                                         unsigned argIdx)
        {
            if (callee.getReturnType()->isVoidTy())
                return false;
            if (callee.arg_size() < 2)
                return false;
            if (argIdx >= CB.arg_size())
                return false;
            if (!CB.getArgOperand(argIdx)->getType()->isPointerTy())
                return false;
            if (argIdx + 2 < CB.arg_size())
                return false; // Status APIs generally place out-params near the tail.
            if (CB.paramHasAttr(argIdx, llvm::Attribute::ReadOnly) ||
                CB.paramHasAttr(argIdx, llvm::Attribute::ReadNone))
            {
                return false;
            }

            // Keep this conservative: require the argument to be a local slot/object
            // or a direct projection of the current function's sret aggregate.
            const llvm::Value* actual = CB.getArgOperand(argIdx)->stripPointerCasts();
            const llvm::Value* underlying = llvm::getUnderlyingObject(actual, 32);
            if (const auto* AI = llvm::dyn_cast_or_null<llvm::AllocaInst>(underlying))
                return AI->isStaticAlloca();

            const auto* underlyingArg = llvm::dyn_cast_or_null<llvm::Argument>(underlying);
            if (!underlyingArg)
                return false;

            const llvm::Function* caller = CB.getFunction();
            if (!caller || underlyingArg->getParent() != caller)
                return false;

            if (underlyingArg->hasStructRetAttr() ||
                caller->getAttributes().hasParamAttr(underlyingArg->getArgNo(),
                                                     llvm::Attribute::StructRet))
            {
                return true;
            }

            return false;
        }

        static bool isKnownAlwaysWritingDeclarationArg(const llvm::CallBase& CB,
                                                       const llvm::Function& callee,
                                                       unsigned argIdx)
        {
            return isKnownMemsetLikeDeclarationArg(callee, argIdx) ||
                   isKnownBzeroLikeDeclarationArg(callee, argIdx) ||
                   isLikelyStatusOutParamDeclarationArg(CB, callee, argIdx);
        }

        static llvm::StringRef normalizeDeclarationCalleeName(llvm::StringRef name)
        {
            if (!name.empty() && name.front() == '\1')
                name = name.drop_front();
            if (name.starts_with("__builtin_"))
                name = name.drop_front(10);
            if (name.starts_with("builtin_"))
                name = name.drop_front(8);
            while (name.starts_with("_"))
                name = name.drop_front();

            const std::size_t dollarPos = name.find('$');
            if (dollarPos != llvm::StringRef::npos)
                name = name.take_front(dollarPos);
            return name;
        }

        static bool isKnownUnboundedCStringWriteDeclArg(const llvm::Function& callee,
                                                        unsigned argIdx)
        {
            if (argIdx != 0)
                return false;

            const llvm::StringRef name = normalizeDeclarationCalleeName(callee.getName());
            return name == "strcpy" || name == "strcpy_chk" || name == "strcat" ||
                   name == "strcat_chk" || name == "stpcpy" || name == "stpcpy_chk" ||
                   name == "gets" || name == "sprintf" || name == "vsprintf";
        }

        static bool callOriginLooksLikeCSource(const llvm::CallBase& CB)
        {
            const llvm::DebugLoc dl = CB.getDebugLoc();
            if (!dl)
                return false;
            const llvm::DILocalScope* scope =
                llvm::dyn_cast_or_null<llvm::DILocalScope>(dl.getScope());
            if (!scope)
                return false;
            const llvm::DIFile* file = scope->getFile();
            if (!file)
            {
                const llvm::DISubprogram* sp = scope->getSubprogram();
                file = sp ? sp->getFile() : nullptr;
            }
            if (!file)
                return false;

            std::string filename = file->getFilename().str();
            std::transform(filename.begin(), filename.end(), filename.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return filename.size() >= 2 && filename.ends_with(".c");
        }

        static bool declarationCallArgMayWriteThrough(const llvm::CallBase& CB,
                                                      const llvm::Function* callee, unsigned argIdx,
                                                      bool asDeclaration)
        {
            if (!callee || !asDeclaration || callee->isIntrinsic())
                return false;
            if (argIdx >= CB.arg_size())
                return false;
            if (callee->isVarArg())
                return false;

            const llvm::Value* actual = CB.getArgOperand(argIdx);
            if (!actual || !actual->getType()->isPointerTy())
                return false;

            // Known output sinks (write/send/fwrite families) consume this pointer as read-only.
            if (const std::optional<ExternalReadSinkSignature> sink =
                    resolveExternalReadSinkSignature(callee, asDeclaration))
            {
                if (argIdx == sink->pointerArgIndex)
                    return false;
            }

            // Keep unbounded C-string writes conservative: these calls do not provide a
            // trustworthy destination length and should not silently suppress
            // "never initialized" diagnostics.
            if (isKnownUnboundedCStringWriteDeclArg(*callee, argIdx) &&
                callOriginLooksLikeCSource(CB))
            {
                return false;
            }

            if (CB.paramHasAttr(argIdx, llvm::Attribute::ReadOnly) ||
                CB.paramHasAttr(argIdx, llvm::Attribute::ReadNone))
            {
                return false;
            }
            const bool hasDirectWriteOnlyAttr = CB.paramHasAttr(argIdx, llvm::Attribute::WriteOnly);

            if (isKnownAlwaysWritingDeclarationArg(CB, *callee, argIdx))
                return true;

            if (callee->doesNotAccessMemory() || callee->onlyReadsMemory())
                return false;
            if (!callee->getReturnType()->isVoidTy() && !declarationCallReturnIsControlChecked(CB))
            {
                if (!hasDirectWriteOnlyAttr)
                    return false;
            }

            if (argIdx >= callee->arg_size())
                return true; // varargs/ABI mismatch: stay conservative.

            const auto& attrs = callee->getAttributes();
            if (attrs.hasParamAttr(argIdx, llvm::Attribute::ReadOnly) ||
                attrs.hasParamAttr(argIdx, llvm::Attribute::ReadNone))
            {
                return false;
            }
            const bool hasDeclWriteOnlyAttr =
                attrs.hasParamAttr(argIdx, llvm::Attribute::WriteOnly);
            if (hasDirectWriteOnlyAttr || hasDeclWriteOnlyAttr)
            {
                // C library headers differ across platforms (and fortify modes) in how
                // aggressively they annotate pointer params as writeonly. For non-void
                // unchecked-return APIs (e.g. strcpy/memcpy), avoid relying solely on
                // these attrs to keep diagnostics stable across toolchains.
                if (callee->getReturnType()->isVoidTy() ||
                    declarationCallReturnIsControlChecked(CB))
                    return true;
                return false;
            }

            return true;
        }

        static bool tryApplyBoundedMemTransferDeclarationWriteEffects(
            const llvm::CallBase& CB, const llvm::Function* callee,
            const TrackedObjectContext& tracked, const llvm::DataLayout& DL,
            InitRangeState& initialized, llvm::BitVector* writeSeen,
            FunctionSummary* currentSummary, bool asDeclaration)
        {
            if (!callee || !asDeclaration)
                return false;

            const llvm::StringRef calleeName = normalizeDeclarationCalleeName(callee->getName());
            const bool isMemcpyLike = calleeName == "memcpy" || calleeName == "memcpy_chk" ||
                                      calleeName == "memmove" || calleeName == "memmove_chk";
            if (!isMemcpyLike)
                return false;
            if (CB.arg_size() <= 2)
                return false;

            const auto* sizeConst = llvm::dyn_cast<llvm::ConstantInt>(CB.getArgOperand(2));
            if (!sizeConst)
                return false;
            const std::uint64_t writeSize = sizeConst->getZExtValue();
            if (writeSize == 0)
                return false;

            const llvm::Value* dest = CB.getArgOperand(0);
            unsigned objectIdx = 0;
            std::uint64_t baseOffset = 0;
            bool hasConstOffset = false;
            if (!resolveTrackedObjectBase(dest, tracked, DL, objectIdx, baseOffset,
                                          hasConstOffset) ||
                !hasConstOffset)
            {
                return false;
            }

            const TrackedMemoryObject& obj = tracked.objects[objectIdx];
            if (obj.sizeBytes == 0)
                return false;
            if (baseOffset >= obj.sizeBytes)
                return false;
            if (writeSize > obj.sizeBytes - baseOffset)
                return false;

            markKnownWriteOnPointerOperand(dest, tracked, DL, initialized, writeSeen,
                                           currentSummary, writeSize);
            return true;
        }

        // The characters that every call with the literal @format prints before the terminator:
        // its plain characters and the least that each conversion prints. Zero as soon as one
        // conversion may make the call fail, since a call that fails may write the terminator
        // alone, whatever its format begins with: the C library of macOS does. A call that
        // @succeeded printed the least of these conversions too. May fail, here, a
        // wide character or string, which may have no encoding; a width, a precision or a string
        // of unknown length, with which the output may exceed INT_MAX; a string under a
        // precision, which fails on an incomplete multibyte character where glibc has its bug
        // 6530; a floating-point number, for which glibc allocates when the text is long and
        // fails when it cannot; and whatever is not followed (%n, %p, a numbered argument).
        // A %s is followed when the call has its argument as a literal: @arguments, from
        // @nextArgument on, or null for a va_list.
        static std::uint64_t leastFormattedLength(llvm::StringRef format,
                                                  const llvm::CallBase* arguments,
                                                  unsigned nextArgument, bool succeeded)
        {
            // What one conversion must be able to print (C17 7.21.6.1p15). A format, a width,
            // a precision and a literal within it cannot make the output exceed INT_MAX.
            static constexpr std::uint64_t greatestConversion = 4095;
            if (format.size() > greatestConversion)
                return 0;

            // The number written at @i, zero when there is none; false when it is too great.
            const auto number = [&format](std::size_t& i, std::uint64_t& value)
            {
                value = 0;
                for (; i < format.size() && format[i] >= '0' && format[i] <= '9'; ++i)
                {
                    value = value * 10 + static_cast<unsigned>(format[i] - '0');
                    if (value > greatestConversion)
                        return false;
                }
                return true;
            };

            std::uint64_t least = 0;
            for (std::size_t i = 0; i < format.size();)
            {
                const bool isPlain = format[i] != '%';
                const bool isPercent = !isPlain && i + 1 < format.size() && format[i + 1] == '%';
                if (isPlain || isPercent)
                {
                    ++least;
                    i += isPercent ? 2 : 1;
                    continue;
                }
                ++i;

                // A plus or a space puts a sign before every signed number.
                std::uint64_t sign = 0;
                bool isAlternate = false;
                for (; i < format.size() && llvm::StringRef("-+ #0").contains(format[i]); ++i)
                {
                    if (format[i] == '+' || format[i] == ' ')
                        sign = 1;
                    isAlternate = isAlternate || format[i] == '#';
                }
                std::uint64_t width = 0;
                std::uint64_t precision = 0;
                if (!number(i, width))
                    return 0;
                const bool hasPrecision = i < format.size() && format[i] == '.';
                if (hasPrecision && !number(++i, precision))
                    return 0;
                bool isLong = false;
                for (; i < format.size() && llvm::StringRef("hljzt").contains(format[i]); ++i)
                    isLong = isLong || format[i] == 'l';
                if (i == format.size())
                    return 0;

                std::uint64_t printed = 0;
                const char conversion = format[i++];
                switch (conversion)
                {
                // As many digits as the precision: none for a zero under a precision of zero.
                case 'd':
                case 'i':
                    printed = sign + (hasPrecision ? precision : 1);
                    break;
                case 'u':
                case 'x':
                case 'X':
                    printed = hasPrecision ? precision : 1;
                    break;
                // The alternative form of an octal number raises its precision until its first
                // digit is a zero: a zero under a precision of zero still prints one digit.
                case 'o':
                    printed =
                        std::max<std::uint64_t>(hasPrecision ? precision : 1, isAlternate ? 1 : 0);
                    break;
                // A wide character counts for nothing: that the null one prints a byte is not
                // relied on.
                case 'c':
                    if (isLong && !succeeded)
                        return 0;
                    printed = isLong ? 0 : 1;
                    break;
                case 's':
                {
                    llvm::StringRef text;
                    const bool isLiteral =
                        !isLong && !hasPrecision && arguments &&
                        nextArgument < arguments->arg_size() &&
                        llvm::getConstantStringInfo(arguments->getArgOperand(nextArgument), text) &&
                        text.size() <= greatestConversion;
                    if (!isLiteral && !succeeded)
                        return 0;
                    printed = isLiteral ? text.size() : 0;
                    break;
                }
                // "inf" and "nan" are the shortest, but for a zero printed as one digit.
                case 'f':
                case 'F':
                case 'e':
                case 'E':
                case 'a':
                case 'A':
                case 'g':
                case 'G':
                {
                    if (!succeeded)
                        return 0;
                    const bool isFixed = conversion == 'f' || conversion == 'F';
                    const bool isShortest = conversion == 'g' || conversion == 'G';
                    const bool mayBeOneDigit =
                        isShortest || (isFixed && hasPrecision && precision == 0);
                    printed = mayBeOneDigit ? 1 : 3;
                    break;
                }
                // A width or a precision taken from an argument ends here too.
                default:
                    return 0;
                }
                ++nextArgument;
                least += std::max(width, printed);
            }
            return least;
        }

        // INT_MAX, which is the same on the targets analyzed.
        static constexpr std::uint64_t greatestBoundedFormatSize = 0x7fffffff;

        static bool isBoundedFormatName(llvm::StringRef calleeName)
        {
            return calleeName == "snprintf" || calleeName == "snprintf_chk" ||
                   calleeName == "vsnprintf" || calleeName == "vsnprintf_chk";
        }

        // The bytes that the call @CB to snprintf, vsnprintf or one of their fortified forms,
        // @calleeName, writes from the start of its destination, within @size: those that every
        // call writes or, with @returned, those of a call that succeeded and returned that much
        // or more.
        static std::uint64_t boundedFormatWrittenBytes(const llvm::CallBase& CB,
                                                       llvm::StringRef calleeName,
                                                       std::uint64_t size,
                                                       std::optional<std::uint64_t> returned)
        {
            // The fortified forms take a flag and the size of the destination before it.
            const unsigned formatIdx = calleeName.ends_with("_chk") ? 4 : 2;
            std::uint64_t least = returned.value_or(0);
            llvm::StringRef format;
            if (formatIdx < CB.arg_size() &&
                llvm::getConstantStringInfo(CB.getArgOperand(formatIdx), format))
            {
                const bool takesArguments = !calleeName.starts_with("v");
                least = std::max(least, leastFormattedLength(format, takesArguments ? &CB : nullptr,
                                                             formatIdx + 1, returned.has_value()));
            }
            return std::min(saturatingAdd(least, 1), size);
        }

        // snprintf and vsnprintf write at most the size they are given, terminator included:
        // nothing when it is zero and, otherwise, at least the first byte of the destination, a
        // character or the terminator. A call that fails writes that byte too with glibc, musl
        // and the C library of macOS; the standard does not say. Beyond it they write what a
        // literal format always prints, and its terminator, within the size. With two sizes the
        // call counts as a write of the destination, of no known byte: one that is not a
        // constant and is not known to be zero where the call runs (ValueFacts), which may still
        // be zero, and one over INT_MAX, with which musl 1.2.3 fails before it writes anything.
        // When the first is zero whenever a parameter of the function is, the summary keeps
        // which one: a caller that gives zero for it gets no write.
        static bool tryApplyBoundedFormatDeclarationWriteEffects(
            const llvm::CallBase& CB, const llvm::Function* callee,
            const TrackedObjectContext& tracked, const llvm::DataLayout& DL,
            InitRangeState& initialized, llvm::BitVector* writeSeen,
            FunctionSummary* currentSummary, bool asDeclaration)
        {
            if (!callee || !asDeclaration)
                return false;

            const llvm::StringRef calleeName = normalizeDeclarationCalleeName(callee->getName());
            if (!isBoundedFormatName(calleeName))
                return false;
            if (CB.arg_size() <= 2)
                return false;

            const llvm::Value* dest = CB.getArgOperand(0);
            const llvm::Value* size = CB.getArgOperand(1);
            if (tracked.values->isZeroAt(CB, size))
                return true;
            const auto* sizeConst = llvm::dyn_cast<llvm::ConstantInt>(size);
            if (!sizeConst || sizeConst->getValue().ugt(greatestBoundedFormatSize))
            {
                markPotentialWriteOnPointerOperand(
                    dest, tracked, DL, writeSeen, currentSummary,
                    sizeConst ? nullptr : tracked.values->parameterThatZeroes(CB, size));
            }
            else
            {
                const std::uint64_t alwaysWritten = boundedFormatWrittenBytes(
                    CB, calleeName, sizeConst->getZExtValue(), std::nullopt);
                markKnownWriteOnPointerOperand(dest, tracked, DL, initialized, writeSeen,
                                               currentSummary, alwaysWritten);
            }
            return true;
        }

        // The call to snprintf, vsnprintf or one of their fortified forms that @value is the
        // result of: the call itself, or what is loaded from a local where that result was the
        // last value stored, in the block of the load. The local is one whose address goes
        // nowhere, which only a store to it changes. Sign extensions are looked through.
        static const llvm::CallBase* boundedFormatCallOfResult(const llvm::Value* value)
        {
            const auto withoutSignExtension = [](const llvm::Value* extended)
            {
                while (const auto* extension = llvm::dyn_cast<llvm::SExtInst>(extended))
                    extended = extension->getOperand(0);
                return extended;
            };

            value = withoutSignExtension(value);
            if (const auto* load = llvm::dyn_cast<llvm::LoadInst>(value))
            {
                const auto* slot = llvm::dyn_cast<llvm::AllocaInst>(load->getPointerOperand());
                if (!slot)
                    return nullptr;
                for (const llvm::User* user : slot->users())
                {
                    const auto* store = llvm::dyn_cast<llvm::StoreInst>(user);
                    const bool isStoreIntoIt = store && store->getPointerOperand() == slot &&
                                               store->getValueOperand() != slot;
                    if (!llvm::isa<llvm::LoadInst>(user) && !isStoreIntoIt)
                        return nullptr;
                }

                value = nullptr;
                for (const llvm::Instruction* previous = load->getPrevNode(); previous;
                     previous = previous->getPrevNode())
                {
                    const auto* store = llvm::dyn_cast<llvm::StoreInst>(previous);
                    if (!store || store->getPointerOperand() != slot)
                        continue;
                    if (store->getValueOperand()->getType() == load->getType())
                        value = withoutSignExtension(store->getValueOperand());
                    break;
                }
            }

            const auto* call = llvm::dyn_cast_or_null<llvm::CallBase>(value);
            const llvm::Function* callee = call ? directCallee(*call) : nullptr;
            if (!callee || !callee->isDeclaration() ||
                !isBoundedFormatName(normalizeDeclarationCalleeName(callee->getName())))
            {
                return nullptr;
            }
            return call;
        }

        // Whether a lifetime of the local that @call writes may start or end after @call and
        // before @branch, on a path that does not run @call again: @branch then sees a buffer
        // that holds nothing of what @call wrote.
        static bool lifetimeMayChangeBetween(const llvm::CallBase& call,
                                             const llvm::Instruction& branch,
                                             const TrackedObjectContext& tracked,
                                             const llvm::DataLayout& DL)
        {
            unsigned written = 0;
            std::uint64_t offset = 0;
            bool hasConstOffset = false;
            if (!resolveTrackedObjectBase(call.getArgOperand(0), tracked, DL, written, offset,
                                          hasConstOffset))
            {
                return false;
            }

            auto* callBlock = const_cast<llvm::BasicBlock*>(call.getParent());
            const llvm::BasicBlock* branchBlock = branch.getParent();
            const llvm::SmallPtrSet<llvm::BasicBlock*, 1> callAgain{callBlock};
            for (const llvm::Instruction& I : llvm::instructions(*call.getFunction()))
            {
                const auto* marker = llvm::dyn_cast<llvm::LifetimeIntrinsic>(&I);
                unsigned marked = 0;
                if (!marker ||
                    !resolveTrackedObjectBase(marker->getArgOperand(1), tracked, DL, marked, offset,
                                              hasConstOffset) ||
                    marked != written)
                {
                    continue;
                }

                // The branch follows the call in its block: only a marker between them counts,
                // as any other path to the branch runs the call again.
                const llvm::BasicBlock* markerBlock = marker->getParent();
                if (branchBlock == callBlock)
                {
                    if (markerBlock == callBlock && call.comesBefore(marker) &&
                        marker->comesBefore(&branch))
                    {
                        return true;
                    }
                    continue;
                }
                if (markerBlock == callBlock)
                {
                    llvm::SmallVector<llvm::BasicBlock*, 4> next(llvm::successors(callBlock));
                    if (call.comesBefore(marker) &&
                        llvm::isPotentiallyReachableFromMany(next, branchBlock, &callAgain))
                    {
                        return true;
                    }
                    continue;
                }
                if (llvm::isPotentiallyReachable(&call, marker) &&
                    llvm::isPotentiallyReachable(markerBlock, branchBlock, &callAgain))
                {
                    return true;
                }
            }
            return false;
        }

        // A branch on the result of snprintf proves, on the edge where that result is zero or
        // more, that the call succeeded: it wrote what its format prints at least when no
        // conversion fails, and as many characters as the result is known to be at least, with
        // the terminator and within the size. That holds of the buffer the call wrote, which
        // the branch still sees unless a lifetime of it starts or ends in between. An unsigned
        // comparison proves it where the result is below a value that is not negative, as a
        // negative result is above all of these.
        static bool refineStateOnEdge(const llvm::BasicBlock& pred, const llvm::BasicBlock& succ,
                                      const TrackedObjectContext& tracked,
                                      const llvm::DataLayout& DL, const InitRangeState& state,
                                      InitRangeState& refined)
        {
            const auto* branch = llvm::dyn_cast<llvm::BranchInst>(pred.getTerminator());
            if (!branch || !branch->isConditional() ||
                branch->getSuccessor(0) == branch->getSuccessor(1))
            {
                return false;
            }
            const auto* compare = llvm::dyn_cast<llvm::ICmpInst>(branch->getCondition());
            if (!compare)
                return false;

            // The comparison that holds on this edge, with the constant on its right.
            llvm::CmpInst::Predicate holds = branch->getSuccessor(0) == &succ
                                                 ? compare->getPredicate()
                                                 : compare->getInversePredicate();
            const llvm::Value* result = compare->getOperand(0);
            const auto* bound = llvm::dyn_cast<llvm::ConstantInt>(compare->getOperand(1));
            if (!bound)
            {
                result = compare->getOperand(1);
                bound = llvm::dyn_cast<llvm::ConstantInt>(compare->getOperand(0));
                holds = llvm::CmpInst::getSwappedPredicate(holds);
            }
            if (!bound || bound->getBitWidth() > 64)
                return false;

            const std::int64_t limit = bound->getSExtValue();
            std::int64_t atLeast = -1;
            switch (holds)
            {
            case llvm::CmpInst::ICMP_SGT:
                if (limit < std::numeric_limits<std::int64_t>::max())
                    atLeast = limit + 1;
                break;
            case llvm::CmpInst::ICMP_SGE:
            case llvm::CmpInst::ICMP_EQ:
                atLeast = limit;
                break;
            case llvm::CmpInst::ICMP_ULT:
            case llvm::CmpInst::ICMP_ULE:
                if (limit >= 0)
                    atLeast = 0;
                break;
            default:
                break;
            }
            if (atLeast < 0)
                return false;

            const llvm::CallBase* call = boundedFormatCallOfResult(result);
            if (!call || call->arg_size() <= 2)
                return false;
            const auto* sizeConst = llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(1));
            if (!sizeConst || sizeConst->isZero() ||
                sizeConst->getValue().ugt(greatestBoundedFormatSize) ||
                lifetimeMayChangeBetween(*call, *branch, tracked, DL))
            {
                return false;
            }

            const llvm::StringRef calleeName =
                normalizeDeclarationCalleeName(directCallee(*call)->getName());
            const std::uint64_t written = boundedFormatWrittenBytes(
                *call, calleeName, sizeConst->getZExtValue(), static_cast<std::uint64_t>(atLeast));
            refined = state;
            markKnownWriteOnPointerOperand(call->getArgOperand(0), tracked, DL, refined, nullptr,
                                           nullptr, written);
            return true;
        }

        static void applyExternalDeclarationCallWriteEffects(
            const llvm::CallBase& CB, const llvm::Function* callee,
            const TrackedObjectContext& tracked, const llvm::DataLayout& DL,
            InitRangeState& initialized, llvm::BitVector* writeSeen,
            FunctionSummary* currentSummary, bool asDeclaration)
        {
            if (!callee || !asDeclaration)
                return;

            if (tryApplyBoundedMemTransferDeclarationWriteEffects(
                    CB, callee, tracked, DL, initialized, writeSeen, currentSummary, asDeclaration))
            {
                return;
            }
            if (tryApplyBoundedFormatDeclarationWriteEffects(
                    CB, callee, tracked, DL, initialized, writeSeen, currentSummary, asDeclaration))
            {
                return;
            }

            for (unsigned argIdx = 0; argIdx < CB.arg_size(); ++argIdx)
            {
                if (!declarationCallArgMayWriteThrough(CB, callee, argIdx, asDeclaration))
                    continue;

                const llvm::Value* ptrOperand = CB.getArgOperand(argIdx);
                const std::uint64_t inferredSize = inferWriteSizeFromPointerOperand(ptrOperand, DL);
                markKnownWriteOnPointerOperand(ptrOperand, tracked, DL, initialized, writeSeen,
                                               currentSummary, inferredSize);
            }
        }

        static void applyExternalDeclarationCallReadEffects(
            const llvm::CallBase& CB, const llvm::Function* callee,
            const TrackedObjectContext& tracked, const llvm::DataLayout& DL,
            const InitRangeState& initialized, llvm::BitVector* readBeforeInitSeen,
            FunctionSummary* currentSummary,
            std::vector<UninitializedLocalReadIssue>* emittedIssues, bool asDeclaration)
        {
            const std::optional<ExternalReadSinkSpec> sink =
                resolveExternalReadSinkSpec(CB, callee, asDeclaration);
            if (!sink)
                return;
            if (sink->pointerArgIndex >= CB.arg_size())
                return;

            MemoryAccess access;
            if (!resolveAccessFromPointer(CB.getArgOperand(sink->pointerArgIndex),
                                          sink->readSizeBytes, tracked, DL, access))
            {
                return;
            }

            const TrackedMemoryObject& obj = tracked.objects[access.objectIdx];
            const bool isDefInit = isRangeCoveredRespectingNonPaddingLayout(
                obj, initialized[access.objectIdx], access.begin, access.end);
            if (isDefInit)
                return;

            if (isAllocaObject(obj))
            {
                if (readBeforeInitSeen && access.objectIdx < readBeforeInitSeen->size())
                    readBeforeInitSeen->set(access.objectIdx);

                if (emittedIssues && shouldEmitAllocaIssue(obj))
                {
                    emittedIssues->push_back(
                        {CB.getFunction()->getName().str(), getTrackedObjectName(obj), &CB, 0, 0,
                         sink->sinkName.str(),
                         UninitializedLocalIssueKind::ExposedUninitializedBytesViaSink});
                }
                return;
            }

            if (currentSummary && obj.param)
            {
                addRange(getParamEffect(*currentSummary, *obj.param).readBeforeWriteRanges,
                         access.begin, access.end);
            }
        }

        static bool unsummarizedDefinedCallArgMayWriteThrough(const llvm::CallBase& CB,
                                                              const llvm::Function* callee,
                                                              unsigned argIdx,
                                                              bool hasMethodReceiverIdx,
                                                              unsigned methodReceiverIdx)
        {
            if (!callee || callee->isDeclaration() || callee->isIntrinsic())
                return false;
            if (callee->isVarArg())
                return false;
            if (argIdx >= CB.arg_size())
                return false;
            if (hasMethodReceiverIdx && argIdx == methodReceiverIdx)
                return false;

            const llvm::Value* actual = CB.getArgOperand(argIdx);
            if (!actual || !actual->getType()->isPointerTy())
                return false;

            if (callee->getReturnType()->isVoidTy() || !callee->getReturnType()->isIntegerTy(1))
                return false;
            if (!declarationCallReturnIsControlChecked(CB))
                return false;

            if (CB.paramHasAttr(argIdx, llvm::Attribute::ReadOnly) ||
                CB.paramHasAttr(argIdx, llvm::Attribute::ReadNone))
            {
                return false;
            }
            if (CB.paramHasAttr(argIdx, llvm::Attribute::WriteOnly))
                return true;

            if (argIdx >= callee->arg_size())
                return false;

            const auto& attrs = callee->getAttributes();
            if (attrs.hasParamAttr(argIdx, llvm::Attribute::ReadOnly) ||
                attrs.hasParamAttr(argIdx, llvm::Attribute::ReadNone))
            {
                return false;
            }
            if (attrs.hasParamAttr(argIdx, llvm::Attribute::WriteOnly))
                return true;

            return isLikelyStatusOutParamDeclarationArg(CB, *callee, argIdx);
        }

        static void applyUnsummarizedDefinedCallWriteEffects(const llvm::CallBase& CB,
                                                             const llvm::Function* callee,
                                                             const TrackedObjectContext& tracked,
                                                             const llvm::DataLayout& DL,
                                                             InitRangeState& initialized,
                                                             llvm::BitVector* writeSeen,
                                                             FunctionSummary* currentSummary)
        {
            if (!callee || callee->isDeclaration())
                return;

            unsigned methodReceiverIdx = 0;
            const bool hasMethodReceiverIdx =
                callee ? getLikelyCppMethodReceiverArgIndex(*callee, methodReceiverIdx) : false;
            for (unsigned argIdx = 0; argIdx < CB.arg_size(); ++argIdx)
            {
                if (!unsummarizedDefinedCallArgMayWriteThrough(
                        CB, callee, argIdx, hasMethodReceiverIdx, methodReceiverIdx))
                {
                    continue;
                }

                const llvm::Value* ptrOperand = CB.getArgOperand(argIdx);
                const std::uint64_t inferredSize = inferWriteSizeFromPointerOperand(ptrOperand, DL);
                markKnownWriteOnPointerOperand(ptrOperand, tracked, DL, initialized, writeSeen,
                                               currentSummary, inferredSize);
            }
        }

        static void
        applyKnownCallWriteEffects(const llvm::CallBase& CB, const llvm::Function* callee,
                                   const TrackedObjectContext& tracked, const llvm::DataLayout& DL,
                                   InitRangeState& initialized, llvm::BitVector* writeSeen,
                                   llvm::BitVector* constructedSeen,
                                   llvm::BitVector* defaultCtorSeen,
                                   FunctionSummary* currentSummary)
        {
            const bool isCtor = callee && isLikelyCppConstructorSymbol(callee->getName());
            unsigned methodReceiverIdx = 0;
            const bool hasMethodReceiverIdx =
                callee ? getLikelyCppMethodReceiverArgIndex(*callee, methodReceiverIdx) : false;

            for (unsigned argIdx = 0; argIdx < CB.arg_size(); ++argIdx)
            {
                const llvm::Value* ptrOperand = CB.getArgOperand(argIdx);
                const bool isMethodReceiver = hasMethodReceiverIdx && argIdx == methodReceiverIdx;
                if (isMethodReceiver)
                {
                    markConstructedOnPointerOperand(ptrOperand, tracked, DL, constructedSeen);
                }

                bool shouldWrite = CB.paramHasAttr(argIdx, llvm::Attribute::StructRet);
                if (!shouldWrite && isCtor && argIdx == 0)
                    shouldWrite = true;
                if (!shouldWrite)
                    continue;

                const bool isSRet = CB.paramHasAttr(argIdx, llvm::Attribute::StructRet);
                const bool isCtorThis = isCtor && argIdx == 0;

                if (isSRet)
                {
                    markConstructedOnPointerOperand(ptrOperand, tracked, DL, constructedSeen);
                    markGuaranteedCtorOrSRetWriteOnPointerOperand(
                        ptrOperand, tracked, DL, initialized, writeSeen, currentSummary);
                    continue;
                }

                if (isCtorThis)
                {
                    // For constructor "this", treat the object as initialized even if
                    // size inference from the pointer operand is not available.
                    markConstructedOnPointerOperand(ptrOperand, tracked, DL, constructedSeen);
                    if (isLikelyDefaultConstructorThisArg(CB, callee, argIdx))
                        markDefaultCtorOnPointerOperand(ptrOperand, tracked, DL, defaultCtorSeen);
                    markGuaranteedCtorOrSRetWriteOnPointerOperand(
                        ptrOperand, tracked, DL, initialized, writeSeen, currentSummary);
                }
            }
        }

        static void applySummaryGapCallWriteFallbacks(
            const llvm::CallBase& CB, const llvm::Function* callee,
            const FunctionSummary& calleeSummary, const TrackedObjectContext& tracked,
            const llvm::DataLayout& DL, InitRangeState& initialized, llvm::BitVector* writeSeen,
            llvm::BitVector* constructedSeen, llvm::BitVector* defaultCtorSeen,
            FunctionSummary* currentSummary)
        {
            const bool isCtor = callee && isLikelyCppConstructorSymbol(callee->getName());
            unsigned methodReceiverIdx = 0;
            const bool hasMethodReceiverIdx =
                callee ? getLikelyCppMethodReceiverArgIndex(*callee, methodReceiverIdx) : false;

            for (unsigned argIdx = 0; argIdx < CB.arg_size(); ++argIdx)
            {
                const llvm::Value* actual = CB.getArgOperand(argIdx);
                const bool isMethodReceiver = hasMethodReceiverIdx && argIdx == methodReceiverIdx;
                if (isMethodReceiver)
                {
                    markConstructedOnPointerOperand(actual, tracked, DL, constructedSeen);
                }

                const bool isSRet = CB.paramHasAttr(argIdx, llvm::Attribute::StructRet);
                const bool isCtorThis = isCtor && argIdx == 0;
                const bool hasCalleeEffect = argIdx < calleeSummary.paramEffects.size() &&
                                             calleeSummary.paramEffects[argIdx].hasAnyEffect();
                if (hasCalleeEffect)
                    continue;

                // Keep constructor/sret behavior for empty summaries, and use a
                // conservative bool/status fallback for other defined callees.
                if (isSRet)
                {
                    markConstructedOnPointerOperand(actual, tracked, DL, constructedSeen);
                    markGuaranteedCtorOrSRetWriteOnPointerOperand(actual, tracked, DL, initialized,
                                                                  writeSeen, currentSummary);
                }
                else if (isCtorThis)
                {
                    markConstructedOnPointerOperand(actual, tracked, DL, constructedSeen);
                    if (isLikelyDefaultConstructorThisArg(CB, callee, argIdx))
                        markDefaultCtorOnPointerOperand(actual, tracked, DL, defaultCtorSeen);
                    markGuaranteedCtorOrSRetWriteOnPointerOperand(actual, tracked, DL, initialized,
                                                                  writeSeen, currentSummary);
                }
                else if (unsummarizedDefinedCallArgMayWriteThrough(
                             CB, callee, argIdx, hasMethodReceiverIdx, methodReceiverIdx))
                {
                    const std::uint64_t inferredSize = inferWriteSizeFromPointerOperand(actual, DL);
                    markKnownWriteOnPointerOperand(actual, tracked, DL, initialized, writeSeen,
                                                   currentSummary, inferredSize);
                }
            }
        }

        static void applyCalleeSummaryAtCall(
            const llvm::CallBase& CB, const llvm::Function& callee,
            const FunctionSummary& calleeSummary, const TrackedObjectContext& tracked,
            const llvm::DataLayout& DL, InitRangeState& initialized, llvm::BitVector* writeSeen,
            llvm::BitVector* constructedSeen, llvm::BitVector* defaultCtorSeen,
            llvm::BitVector* readBeforeInitSeen, FunctionSummary* currentSummary,
            std::vector<UninitializedLocalReadIssue>* emittedIssues)
        {
            const bool isCtor = isLikelyCppConstructorSymbol(callee.getName());
            unsigned methodReceiverIdx = 0;
            const bool hasMethodReceiverIdx =
                getLikelyCppMethodReceiverArgIndex(callee, methodReceiverIdx);
            const unsigned callArgCount = static_cast<unsigned>(CB.arg_size());
            const unsigned summaryArgCount =
                static_cast<unsigned>(calleeSummary.paramEffects.size());
            for (unsigned argIdx = 0; argIdx < callArgCount; ++argIdx)
            {
                const llvm::Value* actual = CB.getArgOperand(argIdx);
                if (!actual || !actual->getType()->isPointerTy())
                    continue;

                const bool isCtorThis = isCtor && argIdx == 0;
                const bool isSRet = CB.paramHasAttr(argIdx, llvm::Attribute::StructRet);
                const bool isMethodReceiver = hasMethodReceiverIdx && argIdx == methodReceiverIdx;
                const bool hasGuaranteedCtorOrSRetWrite = isCtorThis || isSRet;
                if (isCtorThis || isSRet || isMethodReceiver)
                {
                    markConstructedOnPointerOperand(actual, tracked, DL, constructedSeen);
                    if (isLikelyDefaultConstructorThisArg(CB, &callee, argIdx))
                        markDefaultCtorOnPointerOperand(actual, tracked, DL, defaultCtorSeen);
                }

                const PointerParamEffectSummary* effect =
                    (argIdx < summaryArgCount) ? &calleeSummary.paramEffects[argIdx] : nullptr;
                if (!effect || !effect->hasAnyEffect())
                {
                    if (hasGuaranteedCtorOrSRetWrite)
                    {
                        markGuaranteedCtorOrSRetWriteOnPointerOperand(
                            actual, tracked, DL, initialized, writeSeen, currentSummary, true);
                    }
                    continue;
                }

                unsigned objectIdx = 0;
                std::uint64_t baseOffset = 0;
                bool hasConstOffset = false;
                if (!resolveTrackedObjectBase(actual, tracked, DL, objectIdx, baseOffset,
                                              hasConstOffset))
                {
                    continue;
                }

                const TrackedMemoryObject& obj = tracked.objects[objectIdx];

                bool hasReadBeforeWrite = false;
                bool readWasUnknown = false;
                RangeSet uncoveredReadRanges;

                if (hasConstOffset)
                {
                    for (const ByteRange& rr : effect->readBeforeWriteRanges)
                    {
                        std::uint64_t mappedBegin = saturatingAdd(baseOffset, rr.begin);
                        std::uint64_t mappedEnd = saturatingAdd(baseOffset, rr.end);
                        std::uint64_t clippedBegin = 0;
                        std::uint64_t clippedEnd = 0;
                        if (!clipRangeToObject(obj, mappedBegin, mappedEnd, clippedBegin,
                                               clippedEnd))
                        {
                            continue;
                        }
                        if (!isRangeCoveredRespectingNonPaddingLayout(obj, initialized[objectIdx],
                                                                      clippedBegin, clippedEnd))
                        {
                            hasReadBeforeWrite = true;
                            uncoveredReadRanges.push_back({clippedBegin, clippedEnd});
                        }
                    }

                    if (effect->hasUnknownReadBeforeWrite)
                    {
                        InitLatticeState objectState =
                            classifyInitState(initialized[objectIdx], getObjectFullRangeEnd(obj));
                        if (objectState == InitLatticeState::Uninit)
                        {
                            hasReadBeforeWrite = true;
                            readWasUnknown = true;
                        }
                    }
                }
                else
                {
                    if (effect->hasUnknownReadBeforeWrite || !effect->readBeforeWriteRanges.empty())
                    {
                        InitLatticeState objectState =
                            classifyInitState(initialized[objectIdx], getObjectFullRangeEnd(obj));
                        if (objectState == InitLatticeState::Uninit)
                        {
                            hasReadBeforeWrite = true;
                            readWasUnknown = true;
                        }
                    }
                }

                if (hasReadBeforeWrite)
                {
                    const InitLatticeState objectState =
                        classifyInitState(initialized[objectIdx], getObjectFullRangeEnd(obj));
                    const bool suppressForAssignmentPadding =
                        isLikelyCppAssignmentOperatorSymbol(callee.getName()) &&
                        objectState == InitLatticeState::Partial;
                    // Keep this expanded decision form to reproduce analyzer branch-FP patterns
                    // while preserving the effective behavior (suppress whenever isCtorThis).
                    bool suppressCtorThisReadBeforeWrite = false;
                    if (isCtorThis && objectState == InitLatticeState::Uninit)
                        suppressCtorThisReadBeforeWrite = true;
                    else if (isCtorThis && objectState == InitLatticeState::Uninit)
                        suppressCtorThisReadBeforeWrite = true;
                    else if (isCtorThis)
                        suppressCtorThisReadBeforeWrite = true;
                    if (suppressForAssignmentPadding || suppressCtorThisReadBeforeWrite)
                        continue;

                    if (isAllocaObject(obj))
                    {
                        if (readBeforeInitSeen && objectIdx < readBeforeInitSeen->size())
                            readBeforeInitSeen->set(objectIdx);

                        if (emittedIssues && shouldEmitAllocaIssue(obj))
                        {
                            emittedIssues->push_back(
                                {CB.getFunction()->getName().str(), getTrackedObjectName(obj), &CB,
                                 0, 0, callee.getName().str(),
                                 UninitializedLocalIssueKind::ReadBeforeDefiniteInitViaCall});
                        }
                    }
                    else if (currentSummary && obj.param)
                    {
                        PointerParamEffectSummary& current =
                            getParamEffect(*currentSummary, *obj.param);
                        for (const ByteRange& rr : uncoveredReadRanges)
                        {
                            addRange(current.readBeforeWriteRanges, rr.begin, rr.end);
                        }
                        if (readWasUnknown ||
                            (!hasConstOffset && (!effect->readBeforeWriteRanges.empty() ||
                                                 effect->hasUnknownReadBeforeWrite)))
                        {
                            current.hasUnknownReadBeforeWrite = true;
                        }
                    }
                }

                if (hasGuaranteedCtorOrSRetWrite)
                {
                    // Constructors and sret out-params are modeled as producing a fully
                    // initialized destination object at call boundary. Keep this
                    // bounded to known-size operands to avoid over-marking unknown
                    // tail regions in the caller aggregate.
                    markGuaranteedCtorOrSRetWriteOnPointerOperand(actual, tracked, DL, initialized,
                                                                  writeSeen, currentSummary, true);
                }

                if (!effect->pointerSlotWrites.empty())
                {
                    if (hasConstOffset)
                    {
                        for (const PointerSlotWriteEffect& slotWrite : effect->pointerSlotWrites)
                        {
                            const std::uint64_t mappedSlotOffset =
                                saturatingAdd(baseOffset, slotWrite.slotOffset);

                            // The callee writes through the pointer that the slot holds when it
                            // is called: one that this function stored there, or the one that its
                            // own caller left there. Where that depends on the path, or where a
                            // call may have changed it since, it writes nowhere known.
                            const llvm::Value* held = nullptr;
                            if (!resolvePointerHeldAt(CB, objectIdx, mappedSlotOffset, tracked, DL,
                                                      held))
                            {
                                continue;
                            }
                            if (held)
                            {
                                markKnownWriteOnPointerOperand(
                                    held, tracked, DL, initialized, writeSeen, currentSummary,
                                    slotWrite.writeSizeBytes, slotWrite.pointeeOffset,
                                    slotWrite.vaList ? &CB : nullptr);
                                continue;
                            }

                            if (currentSummary && isParamObject(obj) && obj.param)
                            {
                                if (slotWrite.vaList)
                                {
                                    noteVaListWrite(tracked, CB, *obj.param, true, mappedSlotOffset,
                                                    slotWrite.pointeeOffset,
                                                    slotWrite.writeSizeBytes);
                                }
                                else
                                {
                                    addPointerSlotWriteEffect(
                                        getParamEffect(*currentSummary, *obj.param),
                                        mappedSlotOffset, slotWrite.writeSizeBytes,
                                        slotWrite.pointeeOffset, false);
                                }
                            }
                        }
                    }
                    else if (currentSummary && isParamObject(obj) && obj.param)
                    {
                        getParamEffect(*currentSummary, *obj.param).hasUnknownWrite = true;
                    }
                }

                bool wroteSomething = false;
                bool writeWasUnknown = false;
                if (hasConstOffset)
                {
                    // The va_list bytes that the callee writes on every path to its return are,
                    // for this function, written where the call is made: noted with its block.
                    const auto applyWrites = [&](const RangeSet& writes, bool vaList)
                    {
                        for (const ByteRange& wr : writes)
                        {
                            std::uint64_t mappedBegin = saturatingAdd(baseOffset, wr.begin);
                            std::uint64_t mappedEnd = saturatingAdd(baseOffset, wr.end);
                            std::uint64_t clippedBegin = 0;
                            std::uint64_t clippedEnd = 0;
                            if (!clipRangeToObject(obj, mappedBegin, mappedEnd, clippedBegin,
                                                   clippedEnd))
                            {
                                continue;
                            }
                            addRange(initialized[objectIdx], clippedBegin, clippedEnd);
                            wroteSomething = true;

                            if (currentSummary && isParamObject(obj) && obj.param)
                            {
                                if (vaList)
                                {
                                    noteVaListWrite(tracked, CB, *obj.param, false, 0, clippedBegin,
                                                    clippedEnd - clippedBegin);
                                }
                                else
                                {
                                    addRange(
                                        getParamEffect(*currentSummary, *obj.param).writeRanges,
                                        clippedBegin, clippedEnd);
                                }
                            }
                        }
                    };
                    applyWrites(effect->writeRanges, false);
                    applyWrites(effect->vaListWriteRanges, true);

                    if (effect->hasUnknownWrite)
                    {
                        wroteSomething = true;
                        writeWasUnknown = true;
                    }
                }
                else
                {
                    if (effect->hasUnknownWrite || !effect->writeRanges.empty() ||
                        !effect->vaListWriteRanges.empty())
                    {
                        wroteSomething = true;
                        writeWasUnknown = true;
                    }
                }

                // A write sized by another argument writes nothing where that argument is zero.
                // Where it is a parameter of this function, its summary keeps which one.
                const llvm::Argument* sizedBy = nullptr;
                if (!effect->hasUnknownWrite && effect->hasWriteSizedByParam)
                {
                    const llvm::Value* size = effect->writeSizeParam < callArgCount
                                                  ? CB.getArgOperand(effect->writeSizeParam)
                                                  : nullptr;
                    if (!size || !tracked.values->isZeroAt(CB, size))
                    {
                        wroteSomething = true;
                        sizedBy = size ? tracked.values->parameterThatZeroes(CB, size) : nullptr;
                        writeWasUnknown = writeWasUnknown || !sizedBy;
                    }
                }

                if (currentSummary && isParamObject(obj) && obj.param)
                {
                    PointerParamEffectSummary& current =
                        getParamEffect(*currentSummary, *obj.param);
                    if (writeWasUnknown)
                        current.hasUnknownWrite = true;
                    else if (sizedBy)
                        addWriteSizedByParam(current, sizedBy->getArgNo());
                }

                if (wroteSomething && writeSeen && isAllocaObject(obj) &&
                    objectIdx < writeSeen->size())
                {
                    writeSeen->set(objectIdx);
                }
                if (wroteSomething && constructedSeen && isAllocaObject(obj) &&
                    objectIdx < constructedSeen->size())
                {
                    constructedSeen->set(objectIdx);
                }
            }
        }

        // Bytes of a va_list that va_start and va_copy write and va_arg reads.
        struct VaListField
        {
            std::uint64_t offset = 0;
            std::uint64_t size = 0;
        };

        // The fields of the va_list that `intrinsic`, llvm.va_start or llvm.va_copy, writes in
        // `F`, as clang declares the va_list and LLVM lowers the intrinsic: those of the target,
        // or of the calling convention that `F` asks for. On x86-64, the Win64 convention (ms_abi,
        // and the default on Windows and UEFI) keeps a pointer, System V two integers and two
        // pointers. On AArch64, va_start keeps a pointer in a function of the Win64 convention,
        // and both intrinsics on Darwin and Windows; AAPCS has three pointers and two integers.
        // On z/OS, clang 20 declares the 32 bytes of SystemZ, but the backend's va_start and
        // va_copy (XPLINK) write one pointer at their start, and leave the other fields, which
        // clang 20's va_arg reads, as they are; LLVM's main branch, after 21, declares a pointer
        // there. Every other va_list is a pointer, and every va_list holds one at least: where
        // the target is not known, the write stays within the va_list and never reaches the
        // fields around it.
        static llvm::SmallVector<VaListField, 2> vaListFields(const llvm::Function& F,
                                                              llvm::Intrinsic::ID intrinsic,
                                                              const llvm::DataLayout& DL)
        {
            const llvm::Triple triple(F.getParent()->getTargetTriple());
            const llvm::CallingConv::ID convention = F.getCallingConv();
            const std::uint64_t pointer = DL.getPointerSize();
            constexpr std::uint64_t integer = 4;
            switch (triple.getArch())
            {
            case llvm::Triple::x86_64:
                if (convention == llvm::CallingConv::Win64 ||
                    (convention != llvm::CallingConv::X86_64_SysV && triple.isOSWindowsOrUEFI()))
                {
                    return {{0, pointer}};
                }
                return {{0, 2 * integer + 2 * pointer}};
            case llvm::Triple::aarch64:
            case llvm::Triple::aarch64_be:
            case llvm::Triple::aarch64_32:
                if ((intrinsic == llvm::Intrinsic::vastart &&
                     convention == llvm::CallingConv::Win64) ||
                    triple.isOSDarwin() || triple.isOSWindows())
                {
                    return {{0, pointer}};
                }
                return {{0, 3 * pointer + 2 * integer}};
            // Two counts of one byte, then two pointers from the offset of one pointer: the two
            // reserved bytes between them keep what they hold.
            case llvm::Triple::ppc:
            case llvm::Triple::ppcle:
                if (triple.isOSAIX())
                    return {{0, pointer}};
                return {{0, 2}, {pointer, 2 * pointer}};
            // Two longs and two pointers.
            case llvm::Triple::systemz:
                if (triple.isOSzOS() && triple.isOSBinFormatGOFF())
                    return {{0, pointer}};
                return {{0, 4 * 8}};
            case llvm::Triple::hexagon:
                return {{0, triple.isMusl() ? 3 * pointer : pointer}};
            // Two pointers and an index.
            case llvm::Triple::xtensa:
                return {{0, 3 * integer}};
            default:
                return {{0, pointer}};
            }
        }

        // va_arg and va_copy read the `fields` of the va_list at `list`.
        static void noteReadOfVaList(const llvm::Instruction& I, const llvm::Value* list,
                                     llvm::ArrayRef<VaListField> fields,
                                     const TrackedObjectContext& tracked,
                                     const llvm::DataLayout& DL, const InitRangeState& initialized,
                                     llvm::BitVector* readBeforeInitSeen,
                                     FunctionSummary* currentSummary,
                                     std::vector<UninitializedLocalReadIssue>* emittedIssues)
        {
            MemoryAccess access;
            const bool hasRange = resolveAccessFromPointer(
                list, fields.back().offset + fields.back().size, tracked, DL, access);
            std::uint64_t offset = 0;
            bool hasConstOffset = false;
            if (!hasRange && !resolveTrackedObjectBase(list, tracked, DL, access.objectIdx, offset,
                                                       hasConstOffset))
            {
                return;
            }

            const TrackedMemoryObject& obj = tracked.objects[access.objectIdx];
            const RangeSet& written = initialized[access.objectIdx];
            llvm::SmallVector<VaListField, 2> unwritten;
            for (const VaListField& field : hasRange ? fields : llvm::ArrayRef<VaListField>())
            {
                if (!isRangeCoveredRespectingNonPaddingLayout(
                        obj, written, access.begin + field.offset,
                        access.begin + field.offset + field.size))
                {
                    unwritten.push_back(field);
                }
            }
            const bool isInitialized =
                hasRange ? unwritten.empty()
                         : classifyInitState(written, getObjectFullRangeEnd(obj)) ==
                               InitLatticeState::Init;
            if (isInitialized)
                return;

            if (isAllocaObject(obj))
            {
                if (emittedIssues && shouldEmitAllocaIssue(obj))
                {
                    emittedIssues->push_back({I.getFunction()->getName().str(),
                                              getTrackedObjectName(obj), &I, 0, 0, "",
                                              UninitializedLocalIssueKind::ReadBeforeDefiniteInit});
                }
                if (readBeforeInitSeen && access.objectIdx < readBeforeInitSeen->size())
                    readBeforeInitSeen->set(access.objectIdx);
                return;
            }

            if (!currentSummary || !obj.param)
                return;
            PointerParamEffectSummary& effect = getParamEffect(*currentSummary, *obj.param);
            for (const VaListField& field : unwritten)
            {
                addRange(effect.readBeforeWriteRanges, access.begin + field.offset,
                         access.begin + field.offset + field.size);
            }
            if (!hasRange)
                effect.hasUnknownReadBeforeWrite = true;
        }

        // va_copy copies the bytes between the fields of the va_list at `source`, the reserved
        // bytes of 32-bit PowerPC, as they are: those of `destination` hold a value where those
        // of the source do.
        static void copyVaListGaps(const llvm::Instruction& copy, const llvm::Value* destination,
                                   const llvm::Value* source, llvm::ArrayRef<VaListField> fields,
                                   const TrackedObjectContext& tracked, const llvm::DataLayout& DL,
                                   InitRangeState& initialized, llvm::BitVector* writeSeen,
                                   FunctionSummary* currentSummary)
        {
            MemoryAccess from;
            if (fields.size() < 2 ||
                !resolveAccessFromPointer(source, fields.back().offset + fields.back().size,
                                          tracked, DL, from))
            {
                return;
            }
            const TrackedMemoryObject& obj = tracked.objects[from.objectIdx];
            for (std::size_t i = 1; i < fields.size(); ++i)
            {
                const std::uint64_t gapBegin = fields[i - 1].offset + fields[i - 1].size;
                const std::uint64_t gapEnd = fields[i].offset;
                if (gapBegin < gapEnd && isRangeCoveredRespectingNonPaddingLayout(
                                             obj, initialized[from.objectIdx],
                                             from.begin + gapBegin, from.begin + gapEnd))
                {
                    markKnownWriteOnPointerOperand(destination, tracked, DL, initialized, writeSeen,
                                                   currentSummary, gapEnd - gapBegin, gapBegin,
                                                   &copy);
                }
            }
        }

        static void
        transferInstruction(const llvm::Instruction& I, const TrackedObjectContext& tracked,
                            const llvm::DataLayout& DL, const FunctionSummaryMap& summaries,
                            const ExternalSummaryMapByName* externalSummariesByName,
                            const CalleeSymbolNameMap* calleeSymbolNames,
                            InitRangeState& initialized, llvm::BitVector* writeSeen,
                            llvm::BitVector* constructedSeen, llvm::BitVector* defaultCtorSeen,
                            llvm::BitVector* readBeforeInitSeen, FunctionSummary* currentSummary,
                            std::vector<UninitializedLocalReadIssue>* emittedIssues)
        {
            if (auto* LI = llvm::dyn_cast<llvm::LoadInst>(&I))
            {
                MemoryAccess access;
                std::uint64_t loadSize = getTypeStoreSizeBytes(LI->getType(), DL);
                if (resolveAccessFromPointer(LI->getPointerOperand(), loadSize, tracked, DL,
                                             access))
                {
                    const TrackedMemoryObject& obj = tracked.objects[access.objectIdx];
                    bool isDefInit = isRangeCoveredRespectingNonPaddingLayout(
                        obj, initialized[access.objectIdx], access.begin, access.end);
                    if (!isDefInit)
                    {
                        if (isLikelyBitfieldInitRmwLoad(*LI))
                            return;

                        if (isAllocaObject(obj))
                        {
                            if (emittedIssues && shouldEmitAllocaIssue(obj))
                            {
                                emittedIssues->push_back(
                                    {I.getFunction()->getName().str(), getTrackedObjectName(obj),
                                     LI, 0, 0, "",
                                     UninitializedLocalIssueKind::ReadBeforeDefiniteInit});
                            }
                            if (readBeforeInitSeen && access.objectIdx < readBeforeInitSeen->size())
                                readBeforeInitSeen->set(access.objectIdx);
                        }
                        else if (currentSummary && obj.param)
                        {
                            addRange(
                                getParamEffect(*currentSummary, *obj.param).readBeforeWriteRanges,
                                access.begin, access.end);
                        }
                    }
                    return;
                }

                unsigned objectIdx = 0;
                std::uint64_t offset = 0;
                bool hasConstOffset = false;
                if (!resolveTrackedObjectBase(LI->getPointerOperand(), tracked, DL, objectIdx,
                                              offset, hasConstOffset))
                {
                    return;
                }

                const TrackedMemoryObject& obj = tracked.objects[objectIdx];
                InitLatticeState stateKind =
                    classifyInitState(initialized[objectIdx], getObjectFullRangeEnd(obj));
                bool isDefInit = (stateKind == InitLatticeState::Init);
                if (!isDefInit)
                {
                    if (isLikelyBitfieldInitRmwLoad(*LI))
                        return;

                    if (isAllocaObject(obj))
                    {
                        if (emittedIssues && shouldEmitAllocaIssue(obj))
                        {
                            emittedIssues->push_back(
                                {I.getFunction()->getName().str(), getTrackedObjectName(obj), LI, 0,
                                 0, "", UninitializedLocalIssueKind::ReadBeforeDefiniteInit});
                        }
                        if (readBeforeInitSeen && objectIdx < readBeforeInitSeen->size())
                            readBeforeInitSeen->set(objectIdx);
                    }
                    else if (currentSummary && obj.param)
                    {
                        getParamEffect(*currentSummary, *obj.param).hasUnknownReadBeforeWrite =
                            true;
                    }
                }
                return;
            }

            if (auto* SI = llvm::dyn_cast<llvm::StoreInst>(&I))
            {
                if (llvm::isa<llvm::UndefValue>(SI->getValueOperand()) ||
                    llvm::isa<llvm::PoisonValue>(SI->getValueOperand()))
                {
                    return;
                }

                std::uint64_t storeSize =
                    getTypeStoreSizeBytes(SI->getValueOperand()->getType(), DL);
                MemoryAccess access;
                if (resolveAccessFromPointer(SI->getPointerOperand(), storeSize, tracked, DL,
                                             access))
                {
                    const TrackedMemoryObject& obj = tracked.objects[access.objectIdx];
                    addRange(initialized[access.objectIdx], access.begin, access.end);
                    if (isAllocaObject(obj))
                    {
                        if (writeSeen && access.objectIdx < writeSeen->size())
                            writeSeen->set(access.objectIdx);
                    }
                    else if (currentSummary && obj.param)
                    {
                        addRange(getParamEffect(*currentSummary, *obj.param).writeRanges,
                                 access.begin, access.end);
                    }
                    return;
                }

                unsigned objectIdx = 0;
                std::uint64_t offset = 0;
                bool hasConstOffset = false;
                if (!resolveTrackedObjectBase(SI->getPointerOperand(), tracked, DL, objectIdx,
                                              offset, hasConstOffset))
                {
                    // A store through the pointer that the object of a parameter holds writes,
                    // for the callers, where that pointer points.
                    std::int64_t pointeeOffset = 0;
                    const llvm::Value* base = llvm::GetPointerBaseWithConstantOffset(
                        SI->getPointerOperand(), pointeeOffset, DL);
                    if (currentSummary && base && pointeeOffset >= 0)
                    {
                        markKnownWriteOnPointerOperand(base, tracked, DL, initialized, writeSeen,
                                                       currentSummary, storeSize,
                                                       static_cast<std::uint64_t>(pointeeOffset));
                    }
                    return;
                }

                const TrackedMemoryObject& obj = tracked.objects[objectIdx];
                if (isAllocaObject(obj))
                {
                    if (writeSeen && objectIdx < writeSeen->size())
                        writeSeen->set(objectIdx);
                }
                else if (currentSummary && obj.param)
                {
                    getParamEffect(*currentSummary, *obj.param).hasUnknownWrite = true;
                }
                return;
            }

            // After llvm.lifetime.start a local holds an uninitialized value, and after
            // llvm.lifetime.end it is dead; through an address past its first byte, either fills
            // the whole object with poison (LangRef). What was written before is gone. Optimized
            // IR marks them where a local of a loop body is used again in the next round, as one
            // piece of code.
            if (const auto* lifetime = llvm::dyn_cast<llvm::LifetimeIntrinsic>(&I))
            {
                unsigned objectIdx = 0;
                std::uint64_t offset = 0;
                bool hasConstOffset = false;
                if (resolveTrackedObjectBase(lifetime->getArgOperand(1), tracked, DL, objectIdx,
                                             offset, hasConstOffset))
                {
                    initialized[objectIdx].clear();
                }
                return;
            }

            // va_start and va_copy fill the fields of the va_list they are given, va_copy from
            // the one it reads.
            if (const auto* II = llvm::dyn_cast<llvm::IntrinsicInst>(&I))
            {
                const llvm::Intrinsic::ID id = II->getIntrinsicID();
                if (id == llvm::Intrinsic::vastart || id == llvm::Intrinsic::vacopy)
                {
                    const auto fields = vaListFields(*I.getFunction(), id, DL);
                    const llvm::Value* list = II->getArgOperand(0);
                    if (id == llvm::Intrinsic::vacopy)
                    {
                        noteReadOfVaList(I, II->getArgOperand(1), fields, tracked, DL, initialized,
                                         readBeforeInitSeen, currentSummary, emittedIssues);
                        copyVaListGaps(I, list, II->getArgOperand(1), fields, tracked, DL,
                                       initialized, writeSeen, currentSummary);
                    }
                    for (const VaListField& field : fields)
                    {
                        markKnownWriteOnPointerOperand(list, tracked, DL, initialized, writeSeen,
                                                       currentSummary, field.size, field.offset,
                                                       &I);
                    }
                    return;
                }
            }

            // Where the target keeps va_arg as an instruction, it reads the va_list it advances.
            if (const auto* VA = llvm::dyn_cast<llvm::VAArgInst>(&I))
            {
                noteReadOfVaList(I, VA->getPointerOperand(),
                                 vaListFields(*I.getFunction(), llvm::Intrinsic::vastart, DL),
                                 tracked, DL, initialized, readBeforeInitSeen, currentSummary,
                                 emittedIssues);
                return;
            }

            auto* MI = llvm::dyn_cast<llvm::MemIntrinsic>(&I);
            if (MI)
            {
                auto* len = llvm::dyn_cast<llvm::ConstantInt>(MI->getLength());
                if (len && len->isZero())
                    return;

                const bool isMemTransfer = llvm::isa<llvm::MemTransferInst>(MI);
                const bool isInitWrite = llvm::isa<llvm::MemSetInst>(MI) || isMemTransfer;
                if (!isInitWrite)
                    return;

                if (auto* MTI = llvm::dyn_cast<llvm::MemTransferInst>(MI))
                {
                    if (len)
                    {
                        std::uint64_t readSize = len->getZExtValue();
                        MemoryAccess srcAccess;
                        if (resolveAccessFromPointer(MTI->getSource(), readSize, tracked, DL,
                                                     srcAccess))
                        {
                            const TrackedMemoryObject& srcObj =
                                tracked.objects[srcAccess.objectIdx];
                            bool srcDefInit = isRangeCoveredRespectingNonPaddingLayout(
                                srcObj, initialized[srcAccess.objectIdx], srcAccess.begin,
                                srcAccess.end);
                            if (!srcDefInit)
                            {
                                if (isAllocaObject(srcObj))
                                {
                                    if (emittedIssues && shouldEmitAllocaIssue(srcObj))
                                    {
                                        emittedIssues->push_back(
                                            {I.getFunction()->getName().str(),
                                             getTrackedObjectName(srcObj), MI, 0, 0, "",
                                             UninitializedLocalIssueKind::ReadBeforeDefiniteInit});
                                    }
                                    if (readBeforeInitSeen &&
                                        srcAccess.objectIdx < readBeforeInitSeen->size())
                                    {
                                        readBeforeInitSeen->set(srcAccess.objectIdx);
                                    }
                                }
                                else if (currentSummary && srcObj.param)
                                {
                                    addRange(getParamEffect(*currentSummary, *srcObj.param)
                                                 .readBeforeWriteRanges,
                                             srcAccess.begin, srcAccess.end);
                                }
                            }
                        }
                        else
                        {
                            unsigned srcObjectIdx = 0;
                            std::uint64_t srcOffset = 0;
                            bool srcHasConstOffset = false;
                            if (resolveTrackedObjectBase(MTI->getSource(), tracked, DL,
                                                         srcObjectIdx, srcOffset,
                                                         srcHasConstOffset))
                            {
                                const TrackedMemoryObject& srcObj = tracked.objects[srcObjectIdx];
                                InitLatticeState stateKind = classifyInitState(
                                    initialized[srcObjectIdx], getObjectFullRangeEnd(srcObj));
                                if (stateKind != InitLatticeState::Init)
                                {
                                    if (isAllocaObject(srcObj))
                                    {
                                        if (emittedIssues && shouldEmitAllocaIssue(srcObj))
                                        {
                                            emittedIssues->push_back(
                                                {I.getFunction()->getName().str(),
                                                 getTrackedObjectName(srcObj), MI, 0, 0, "",
                                                 UninitializedLocalIssueKind::
                                                     ReadBeforeDefiniteInit});
                                        }
                                        if (readBeforeInitSeen &&
                                            srcObjectIdx < readBeforeInitSeen->size())
                                        {
                                            readBeforeInitSeen->set(srcObjectIdx);
                                        }
                                    }
                                    else if (currentSummary && srcObj.param)
                                    {
                                        getParamEffect(*currentSummary, *srcObj.param)
                                            .hasUnknownReadBeforeWrite = true;
                                    }
                                }
                            }
                        }
                    }
                    else
                    {
                        unsigned srcObjectIdx = 0;
                        std::uint64_t srcOffset = 0;
                        bool srcHasConstOffset = false;
                        if (resolveTrackedObjectBase(MTI->getSource(), tracked, DL, srcObjectIdx,
                                                     srcOffset, srcHasConstOffset))
                        {
                            const TrackedMemoryObject& srcObj = tracked.objects[srcObjectIdx];
                            InitLatticeState stateKind = classifyInitState(
                                initialized[srcObjectIdx], getObjectFullRangeEnd(srcObj));
                            if (stateKind != InitLatticeState::Init)
                            {
                                if (isAllocaObject(srcObj))
                                {
                                    if (emittedIssues && shouldEmitAllocaIssue(srcObj))
                                    {
                                        emittedIssues->push_back(
                                            {I.getFunction()->getName().str(),
                                             getTrackedObjectName(srcObj), MI, 0, 0, "",
                                             UninitializedLocalIssueKind::ReadBeforeDefiniteInit});
                                    }
                                    if (readBeforeInitSeen &&
                                        srcObjectIdx < readBeforeInitSeen->size())
                                    {
                                        readBeforeInitSeen->set(srcObjectIdx);
                                    }
                                }
                                else if (currentSummary && srcObj.param)
                                {
                                    getParamEffect(*currentSummary, *srcObj.param)
                                        .hasUnknownReadBeforeWrite = true;
                                }
                            }
                        }
                    }
                }

                if (len)
                {
                    std::uint64_t writeSize = len->getZExtValue();
                    MemoryAccess access;
                    if (resolveAccessFromPointer(MI->getDest(), writeSize, tracked, DL, access))
                    {
                        const TrackedMemoryObject& obj = tracked.objects[access.objectIdx];
                        if (isMemTransfer && obj.sizeBytes > 0 &&
                            (access.end - access.begin) != writeSize)
                        {
                            // For memcpy/memmove, clipped ranges indicate a potential
                            // out-of-bounds length; do not mark full initialization from
                            // an unsafe transfer.
                            return;
                        }

                        addRange(initialized[access.objectIdx], access.begin, access.end);
                        if (isAllocaObject(obj))
                        {
                            if (writeSeen && access.objectIdx < writeSeen->size())
                                writeSeen->set(access.objectIdx);
                        }
                        else if (currentSummary && obj.param)
                        {
                            addRange(getParamEffect(*currentSummary, *obj.param).writeRanges,
                                     access.begin, access.end);
                        }
                        return;
                    }
                }

                if (isMemTransfer)
                {
                    // Unknown-size or unresolved memcpy/memmove destinations are not modeled
                    // as definitive initialization.
                    return;
                }

                unsigned objectIdx = 0;
                std::uint64_t offset = 0;
                bool hasConstOffset = false;
                if (!resolveTrackedObjectBase(MI->getDest(), tracked, DL, objectIdx, offset,
                                              hasConstOffset))
                {
                    return;
                }

                const TrackedMemoryObject& obj = tracked.objects[objectIdx];
                if (isAllocaObject(obj))
                {
                    if (writeSeen && objectIdx < writeSeen->size())
                        writeSeen->set(objectIdx);
                }
                else if (currentSummary && obj.param)
                {
                    getParamEffect(*currentSummary, *obj.param).hasUnknownWrite = true;
                }
                return;
            }

            auto* CB = llvm::dyn_cast<llvm::CallBase>(&I);
            if (!CB)
                return;

            const llvm::Function* callee = directCallee(*CB);
            const FunctionSummary* calleeSummary =
                callee ? findCalleeSummary(*callee,
                                           {&summaries, externalSummariesByName, calleeSymbolNames})
                       : nullptr;
            bool asDeclaration = callee && callee->isDeclaration();
            if (calleeSummary && !calleeSummary->complete)
            {
                // The caller is no more complete than what it used. Imported or defined in this
                // module, an incomplete summary counts as absent for its effects: the call gets
                // the presumption for declarations, exactly as an unknown function (#157, #168).
                if (currentSummary)
                    currentSummary->complete = false;
                calleeSummary = nullptr;
                asDeclaration = true;
            }
            const bool hasSummary = (calleeSummary != nullptr);
            if (!hasSummary)
            {
                applyKnownCallWriteEffects(*CB, callee, tracked, DL, initialized, writeSeen,
                                           constructedSeen, defaultCtorSeen, currentSummary);
                applyExternalDeclarationCallReadEffects(*CB, callee, tracked, DL, initialized,
                                                        readBeforeInitSeen, currentSummary,
                                                        emittedIssues, asDeclaration);
                applyExternalDeclarationCallWriteEffects(*CB, callee, tracked, DL, initialized,
                                                         writeSeen, currentSummary, asDeclaration);
                if (!asDeclaration)
                {
                    applyUnsummarizedDefinedCallWriteEffects(*CB, callee, tracked, DL, initialized,
                                                             writeSeen, currentSummary);
                }
            }
            if (!callee)
                return;

            if (!hasSummary)
                return;

            applyCalleeSummaryAtCall(*CB, *callee, *calleeSummary, tracked, DL, initialized,
                                     writeSeen, constructedSeen, defaultCtorSeen,
                                     readBeforeInitSeen, currentSummary, emittedIssues);

            if (!currentSummary)
            {
                applySummaryGapCallWriteFallbacks(*CB, callee, *calleeSummary, tracked, DL,
                                                  initialized, writeSeen, constructedSeen,
                                                  defaultCtorSeen, currentSummary);
            }
        }

        // Appends `issues` to `out`, one for each variable, kind and callee at one place of the
        // source: a read written once there may be several loads, as va_arg on x86_64 Linux,
        // which loads the offset of the next register, then the register save area or the area
        // of the arguments on the stack. The place is the whole debug location, which LLVM
        // uniques: its scope and inlining site keep apart reads at the same line and column of
        // two headers or of two inlined calls. An issue whose instruction has no location, or one
        // at line 0, is kept.
        static void appendIssuesOncePerPlace(const std::vector<UninitializedLocalReadIssue>& issues,
                                             std::vector<UninitializedLocalReadIssue>& out)
        {
            std::set<std::tuple<std::string, UninitializedLocalIssueKind, std::string,
                                const llvm::DILocation*>>
                places;
            for (const UninitializedLocalReadIssue& issue : issues)
            {
                const llvm::DebugLoc place =
                    issue.inst ? issue.inst->getDebugLoc() : llvm::DebugLoc();
                if (place && place.getLine() != 0 &&
                    !places.emplace(issue.varName, issue.kind, issue.calleeName, place.get())
                         .second)
                {
                    continue;
                }
                out.push_back(issue);
            }
        }

        static void analyzeFunction(const llvm::Function& F, const llvm::DataLayout& DL,
                                    const FunctionSummaryMap& summaries,
                                    const ExternalSummaryMapByName* externalSummariesByName,
                                    const CalleeSymbolNameMap* calleeSymbolNames,
                                    unsigned fixpointIterationLimit, FunctionSummary* outSummary,
                                    std::vector<UninitializedLocalReadIssue>* outIssues,
                                    const std::function<PromotedValues&()>& promotedValues)
        {
            TrackedObjectContext tracked;
            collectTrackedObjects(F, DL, tracked);
            if (tracked.objects.empty())
                return;
            const ValueFacts values(F, promotedValues);
            tracked.values = &values;
            const CalleeSummaries callees{&summaries, externalSummariesByName, calleeSymbolNames};
            tracked.callees = &callees;

            const unsigned trackedCount = static_cast<unsigned>(tracked.objects.size());

            llvm::DenseMap<const llvm::BasicBlock*, bool> reachable;
            computeReachableBlocks(F, reachable);

            llvm::DenseMap<const llvm::BasicBlock*, InitRangeState> inState;
            llvm::DenseMap<const llvm::BasicBlock*, InitRangeState> outState;

            for (const llvm::BasicBlock& BB : F)
            {
                if (!reachable.lookup(&BB))
                    continue;
                const bool isEntry = (&BB == &F.getEntryBlock());
                inState[&BB] = isEntry ? makeBottomState(trackedCount) : makeTopState(tracked);
                outState[&BB] = isEntry ? makeBottomState(trackedCount) : makeTopState(tracked);
            }

            const unsigned reachableBlocks = static_cast<unsigned>(outState.size());

            // Leaf function optimization: if no call in this function targets a
            // function in summaries or externalSummariesByName, the dataflow
            // converges in exactly 1 iteration (no interprocedural effects).
            bool isLeaf = true;
            for (const llvm::BasicBlock& BB : F)
            {
                if (!isLeaf)
                    break;
                if (!reachable.lookup(&BB))
                    continue;
                for (const llvm::Instruction& I : BB)
                {
                    const auto* CB = llvm::dyn_cast<llvm::CallBase>(&I);
                    if (!CB)
                        continue;
                    const llvm::Function* callee = directCallee(*CB);
                    if (!callee)
                        continue;
                    if (summaries.find(callee) != summaries.end())
                    {
                        isLeaf = false;
                        break;
                    }
                    if (externalSummariesByName && calleeSymbolNames)
                    {
                        auto nameIt = calleeSymbolNames->find(callee);
                        if (nameIt != calleeSymbolNames->end() &&
                            externalSummariesByName->find(nameIt->second) !=
                                externalSummariesByName->end())
                        {
                            isLeaf = false;
                            break;
                        }
                    }
                }
            }

            // Leaf functions have no inter-procedural deps so the *summary*
            // converges in one outer iteration, but the intra-function
            // dataflow (loops, phi-nodes) still needs the full BB iteration
            // budget to stabilize.
            const unsigned maxIterations = fixpointIterationLimit != 0
                                               ? fixpointIterationLimit
                                               : std::max(64u, reachableBlocks * 16u);

            // When in issue-collection mode (outSummary == nullptr), we fuse
            // the issue collection into the fixpoint loop. On each iteration
            // we collect issues opportunistically; if the fixpoint hasn't
            // converged yet, we reset and recollect on the next iteration.
            // When it converges, the collected issues are final, saving one
            // full function traversal.
            const bool fuseIssueCollection = (outSummary == nullptr && outIssues != nullptr);

            llvm::BitVector writeSeen(trackedCount, false);
            llvm::BitVector constructedSeen(trackedCount, false);
            llvm::BitVector defaultCtorSeen(trackedCount, false);
            llvm::BitVector readBeforeInitSeen(trackedCount, false);
            std::vector<UninitializedLocalReadIssue> pendingIssues;

            bool changed = true;
            unsigned iteration = 0;
            while (changed && iteration < maxIterations)
            {
                ++iteration;
                changed = false;

                if (fuseIssueCollection)
                {
                    writeSeen.reset();
                    constructedSeen.reset();
                    defaultCtorSeen.reset();
                    readBeforeInitSeen.reset();
                    pendingIssues.clear();
                }

                for (const llvm::BasicBlock& BB : F)
                {
                    if (!reachable.lookup(&BB))
                        continue;

                    InitRangeState newIn =
                        computeInState(BB, &F.getEntryBlock(), reachable, outState, tracked, DL);

                    InitRangeState state = newIn;
                    if (fuseIssueCollection)
                    {
                        for (const llvm::Instruction& I : BB)
                        {
                            transferInstruction(I, tracked, DL, summaries, externalSummariesByName,
                                                calleeSymbolNames, state, &writeSeen,
                                                &constructedSeen, &defaultCtorSeen,
                                                &readBeforeInitSeen, nullptr, &pendingIssues);
                        }
                    }
                    else
                    {
                        for (const llvm::Instruction& I : BB)
                        {
                            transferInstruction(I, tracked, DL, summaries, externalSummariesByName,
                                                calleeSymbolNames, state, nullptr, nullptr, nullptr,
                                                nullptr, nullptr, nullptr);
                        }
                    }

                    InitRangeState& oldIn = inState[&BB];
                    InitRangeState& oldOut = outState[&BB];
                    if (!statesEqual(oldIn, newIn))
                    {
                        oldIn = std::move(newIn);
                        changed = true;
                    }
                    if (!statesEqual(oldOut, state))
                    {
                        oldOut = std::move(state);
                        changed = true;
                    }
                }
            }

            // Non-entry blocks start at "everything initialized" and descend by
            // intersection, so states left above the fixpoint over-claim
            // initialization: reads found so far are valid, others may be missed.
            const bool converged = !changed;

            if (outSummary)
            {
                std::vector<PendingVaListWrite> vaListWrites;
                tracked.vaListWrites = &vaListWrites;
                for (const llvm::BasicBlock& BB : F)
                {
                    if (!reachable.lookup(&BB))
                        continue;

                    InitRangeState state = inState[&BB];
                    for (const llvm::Instruction& I : BB)
                    {
                        transferInstruction(I, tracked, DL, summaries, externalSummariesByName,
                                            calleeSymbolNames, state, nullptr, nullptr, nullptr,
                                            nullptr, outSummary, nullptr);
                    }
                }
                keepVaListWritesMadeOnEveryPath(F, vaListWrites, *outSummary);
                keepPointersLeftInSlots(F, tracked, DL, *outSummary);
                if (!converged)
                {
                    downgradeWriteClaims(*outSummary);
                    outSummary->complete = false;
                }
                return;
            }

            if (!converged && outIssues)
            {
                outIssues->push_back(
                    {F.getName().str(), "", nullptr, 0, 0,
                     std::to_string(iteration) + "/" + std::to_string(reachableBlocks),
                     UninitializedLocalIssueKind::AnalysisIncomplete});
            }

            if (!fuseIssueCollection)
            {
                // Fallback: separate issue collection traversal
                // (only reached if outIssues == nullptr, i.e. no-op mode)
                return;
            }

            // Issues were collected during the last fixpoint iteration.
            // Transfer pendingIssues to the output.
            if (outIssues)
                appendIssuesOncePerPlace(pendingIssues, *outIssues);

            for (unsigned idx = 0; idx < trackedCount; ++idx)
            {
                const TrackedMemoryObject& obj = tracked.objects[idx];
                if (!isAllocaObject(obj))
                    continue;
                if (writeSeen.test(idx))
                    continue;
                if (readBeforeInitSeen.test(idx))
                    continue;

                const llvm::AllocaInst* AI = obj.alloca;
                if (!AI)
                    continue;
                if (shouldSuppressDeadAggregateNeverInit(*AI))
                    continue;

                const std::string varName = deriveAllocaName(AI);
                const bool hasDefaultCtor = defaultCtorSeen.test(idx);

                if (obj.hasNonPaddingLayout && obj.nonPaddingRanges.empty())
                {
                    coretrace::log(coretrace::Level::Debug,
                                   "[uninit][ctor] func={} local={} default_ctor_detected={} "
                                   "action=suppress_never_initialized\n",
                                   F.getName().str(), varName, hasDefaultCtor ? "yes" : "no");
                    continue;
                }

                if (varName.empty() || varName == "<unnamed>")
                    continue;
                if (isLikelyCompilerTemporaryName(varName))
                    continue;

                if (constructedSeen.test(idx))
                {
                    coretrace::log(coretrace::Level::Debug,
                                   "[uninit][ctor] func={} local={} default_ctor_detected={} "
                                   "action=suppress_never_initialized\n",
                                   F.getName().str(), varName, hasDefaultCtor ? "yes" : "no");
                    continue;
                }

                coretrace::log(coretrace::Level::Debug,
                               "[uninit][ctor] func={} local={} default_ctor_detected={} "
                               "action=emit_never_initialized\n",
                               F.getName().str(), varName, hasDefaultCtor ? "yes" : "no");

                unsigned line = 0;
                unsigned column = 0;
                getAllocaDeclarationLocation(AI, varName, line, column);
                if (outIssues)
                {
                    outIssues->push_back({F.getName().str(), varName, getAllocaDebugAnchor(AI),
                                          line, column, "",
                                          UninitializedLocalIssueKind::NeverInitialized});
                }
            }
        }

        static FunctionSummaryMap computeFunctionSummaries(
            llvm::Module& mod, const std::function<bool(const llvm::Function&)>& shouldAnalyze,
            const ExternalSummaryMapByName* externalSummariesByName,
            const CalleeSymbolNameMap* calleeSymbolNames, unsigned fixpointIterationLimit,
            const std::function<PromotedValues&()>& promotedValues)
        {
            FunctionSummaryMap summaries;
            llvm::SmallVector<const llvm::Function*, 64> analysisFunctions;
            for (const llvm::Function& F : mod)
            {
                if (F.isDeclaration())
                    continue;
                if (!shouldAnalyze(F))
                    continue;
                summaries[&F] = makeEmptySummary(F);
                analysisFunctions.push_back(&F);
            }

            // Build reverse call graph: callerOf[callee] = {callers...}
            llvm::DenseMap<const llvm::Function*, llvm::SmallVector<const llvm::Function*, 4>>
                callerOf;
            for (const llvm::Function* func : analysisFunctions)
            {
                for (const llvm::BasicBlock& BB : *func)
                {
                    for (const llvm::Instruction& I : BB)
                    {
                        const auto* CB = llvm::dyn_cast<llvm::CallBase>(&I);
                        if (!CB)
                            continue;
                        const llvm::Function* callee = directCallee(*CB);
                        if (callee && summaries.find(callee) != summaries.end())
                            callerOf[callee].push_back(func);
                    }
                }
            }

            // Track which functions need re-analysis.
            llvm::DenseSet<const llvm::Function*> dirtyFunctions;
            for (const llvm::Function* func : analysisFunctions)
                dirtyFunctions.insert(func);

            bool changed = true;
            unsigned guard = 0;
            while (changed && guard < 64)
            {
                changed = false;
                ++guard;

                llvm::DenseSet<const llvm::Function*> nextDirty;
                for (const llvm::Function* func : analysisFunctions)
                {
                    if (dirtyFunctions.find(func) == dirtyFunctions.end())
                        continue;

                    FunctionSummary next = makeEmptySummary(*func);
                    analyzeFunction(*func, mod.getDataLayout(), summaries, externalSummariesByName,
                                    calleeSymbolNames, fixpointIterationLimit, &next, nullptr,
                                    promotedValues);
                    FunctionSummary& cur = summaries[func];
                    if (!(cur == next))
                    {
                        cur = std::move(next);
                        changed = true;
                        // Mark callers as dirty for the next iteration.
                        auto callersIt = callerOf.find(func);
                        if (callersIt != callerOf.end())
                        {
                            for (const llvm::Function* caller : callersIt->second)
                                nextDirty.insert(caller);
                        }
                    }
                }
                dirtyFunctions = std::move(nextDirty);
            }

            // Summaries still moving at the round cap are no fixpoint: none is complete (#157).
            if (changed)
                for (auto& entry : summaries)
                    entry.second.complete = false;
            return summaries;
        }

        static llvm::DenseSet<const llvm::Function*>
        collectSummaryScope(llvm::Module& mod,
                            const std::function<bool(const llvm::Function&)>& shouldAnalyze)
        {
            llvm::DenseSet<const llvm::Function*> inScope;
            llvm::SmallVector<const llvm::Function*, 64> worklist;

            for (const llvm::Function& F : mod)
            {
                if (F.isDeclaration())
                    continue;
                if (!shouldAnalyze(F))
                    continue;
                if (inScope.insert(&F).second)
                    worklist.push_back(&F);
            }

            while (!worklist.empty())
            {
                const llvm::Function* current = worklist.pop_back_val();
                for (const llvm::BasicBlock& BB : *current)
                {
                    for (const llvm::Instruction& I : BB)
                    {
                        const auto* CB = llvm::dyn_cast<llvm::CallBase>(&I);
                        if (!CB)
                            continue;
                        const llvm::Function* callee = directCallee(*CB);
                        if (!callee || callee->isDeclaration())
                            continue;
                        if (!shouldIncludeInSummaryScope(*callee, shouldAnalyze))
                            continue;
                        if (!inScope.insert(callee).second)
                            continue;
                        worklist.push_back(callee);
                    }
                }
            }

            return inScope;
        }

        static CalleeSymbolNameMap
        buildCalleeSymbolNameMap(llvm::Module& mod,
                                 const llvm::DenseSet<const llvm::Function*>& summaryScope)
        {
            CalleeSymbolNameMap names;
            for (const llvm::Function& F : mod)
            {
                if (summaryScope.find(&F) == summaryScope.end())
                    continue;
                for (const llvm::BasicBlock& BB : F)
                {
                    for (const llvm::Instruction& I : BB)
                    {
                        const auto* CB = llvm::dyn_cast<llvm::CallBase>(&I);
                        if (!CB)
                            continue;
                        const llvm::Function* callee = directCallee(*CB);
                        if (!callee)
                            continue;
                        if (!callee->hasName() || callee->getName().empty())
                            continue;
                        names.try_emplace(callee, linkerSymbolName(*callee));
                    }
                }
            }
            return names;
        }

        static FunctionSummary
        importPublicFunctionSummary(const UninitializedSummaryFunction& publicSummary)
        {
            FunctionSummary out;
            out.paramEffects.resize(publicSummary.paramEffects.size());
            for (std::size_t paramIdx = 0; paramIdx < publicSummary.paramEffects.size(); ++paramIdx)
            {
                const UninitializedSummaryParamEffect& src = publicSummary.paramEffects[paramIdx];
                PointerParamEffectSummary& dst = out.paramEffects[paramIdx];
                for (const UninitializedSummaryRange& rr : src.readBeforeWriteRanges)
                    addRange(dst.readBeforeWriteRanges, rr.begin, rr.end);
                for (const UninitializedSummaryRange& wr : src.writeRanges)
                    addRange(dst.writeRanges, wr.begin, wr.end);
                for (const UninitializedSummaryRange& wr : src.vaListWriteRanges)
                    addRange(dst.vaListWriteRanges, wr.begin, wr.end);
                for (const UninitializedSummaryPointerSlotWrite& slotWrite : src.pointerSlotWrites)
                {
                    addPointerSlotWriteEffect(dst, slotWrite.slotOffset, slotWrite.writeSizeBytes,
                                              slotWrite.pointeeOffset, slotWrite.vaList);
                }
                for (const UninitializedSummaryPointerSlotStore& slotStore : src.pointerSlotStores)
                    addPointerSlotStoreEffect(dst, slotStore.slotOffset, slotStore.valueArgNo);
                dst.hasUnknownReadBeforeWrite = src.hasUnknownReadBeforeWrite;
                dst.hasUnknownWrite = src.hasUnknownWrite;
                dst.hasWriteSizedByParam = src.hasWriteSizedByParam;
                dst.writeSizeParam = src.writeSizeParam;
            }
            trimTrailingEmptyParamEffects(out);
            out.complete = publicSummary.complete;
            return out;
        }

        static UninitializedSummaryFunction
        exportPublicFunctionSummary(const FunctionSummary& summary)
        {
            UninitializedSummaryFunction out;
            out.paramEffects.reserve(summary.paramEffects.size());
            for (const PointerParamEffectSummary& effect : summary.paramEffects)
            {
                UninitializedSummaryParamEffect exported;
                exported.readBeforeWriteRanges.reserve(effect.readBeforeWriteRanges.size());
                for (const ByteRange& rr : effect.readBeforeWriteRanges)
                {
                    exported.readBeforeWriteRanges.push_back({rr.begin, rr.end});
                }
                exported.writeRanges.reserve(effect.writeRanges.size());
                for (const ByteRange& wr : effect.writeRanges)
                {
                    exported.writeRanges.push_back({wr.begin, wr.end});
                }
                exported.vaListWriteRanges.reserve(effect.vaListWriteRanges.size());
                for (const ByteRange& wr : effect.vaListWriteRanges)
                {
                    exported.vaListWriteRanges.push_back({wr.begin, wr.end});
                }
                exported.pointerSlotWrites.reserve(effect.pointerSlotWrites.size());
                for (const PointerSlotWriteEffect& slotWrite : effect.pointerSlotWrites)
                {
                    exported.pointerSlotWrites.push_back(
                        {slotWrite.slotOffset, slotWrite.writeSizeBytes, slotWrite.pointeeOffset,
                         slotWrite.vaList});
                }
                exported.pointerSlotStores.reserve(effect.pointerSlotStores.size());
                for (const PointerSlotStoreEffect& slotStore : effect.pointerSlotStores)
                    exported.pointerSlotStores.push_back(
                        {slotStore.slotOffset, slotStore.valueArgNo});
                exported.hasUnknownReadBeforeWrite = effect.hasUnknownReadBeforeWrite;
                exported.hasUnknownWrite = effect.hasUnknownWrite;
                // It counts when the write is not one of unknown size: left out otherwise.
                exported.hasWriteSizedByParam =
                    effect.hasWriteSizedByParam && !effect.hasUnknownWrite;
                exported.writeSizeParam = exported.hasWriteSizedByParam ? effect.writeSizeParam : 0;
                out.paramEffects.push_back(std::move(exported));
            }

            while (!out.paramEffects.empty())
            {
                const UninitializedSummaryParamEffect& tail = out.paramEffects.back();
                if (tail.hasUnknownReadBeforeWrite || tail.hasUnknownWrite ||
                    tail.hasWriteSizedByParam || !tail.readBeforeWriteRanges.empty() ||
                    !tail.writeRanges.empty() || !tail.vaListWriteRanges.empty() ||
                    !tail.pointerSlotWrites.empty() || !tail.pointerSlotStores.empty())
                {
                    break;
                }
                out.paramEffects.pop_back();
            }

            out.complete = summary.complete;
            return out;
        }

        static bool addPublicRange(std::vector<UninitializedSummaryRange>& ranges,
                                   std::uint64_t begin, std::uint64_t end)
        {
            if (begin >= end)
                return false;

            auto it = std::lower_bound(ranges.begin(), ranges.end(), begin,
                                       [](const UninitializedSummaryRange& r, std::uint64_t value)
                                       { return r.end < value; });

            if (it == ranges.end())
            {
                ranges.push_back({begin, end});
                return true;
            }

            if (end < it->begin)
            {
                ranges.insert(it, {begin, end});
                return true;
            }

            bool changed = false;
            const std::uint64_t beforeBegin = it->begin;
            const std::uint64_t beforeEnd = it->end;
            it->begin = std::min(it->begin, begin);
            it->end = std::max(it->end, end);
            changed = (it->begin != beforeBegin) || (it->end != beforeEnd);

            auto next = it + 1;
            while (next != ranges.end() && next->begin <= it->end)
            {
                it->end = std::max(it->end, next->end);
                ++next;
                changed = true;
            }
            if (next != it + 1)
            {
                ranges.erase(it + 1, next);
                changed = true;
            }
            return changed;
        }

        static bool isEmptyPublicParamEffect(const UninitializedSummaryParamEffect& effect)
        {
            return !effect.hasUnknownReadBeforeWrite && !effect.hasUnknownWrite &&
                   !effect.hasWriteSizedByParam && effect.readBeforeWriteRanges.empty() &&
                   effect.writeRanges.empty() && effect.vaListWriteRanges.empty() &&
                   effect.pointerSlotWrites.empty() && effect.pointerSlotStores.empty();
        }

        static std::size_t effectivePublicParamEffectCount(const UninitializedSummaryFunction& fn)
        {
            std::size_t size = fn.paramEffects.size();
            while (size > 0 && isEmptyPublicParamEffect(fn.paramEffects[size - 1]))
                --size;
            return size;
        }

        static void trimTrailingEmptyPublicParamEffects(UninitializedSummaryFunction& fn)
        {
            fn.paramEffects.resize(effectivePublicParamEffectCount(fn));
        }

        static bool rangesEqual(const std::vector<UninitializedSummaryRange>& lhs,
                                const std::vector<UninitializedSummaryRange>& rhs)
        {
            if (lhs.size() != rhs.size())
                return false;
            for (std::size_t i = 0; i < lhs.size(); ++i)
            {
                if (lhs[i].begin != rhs[i].begin || lhs[i].end != rhs[i].end)
                    return false;
            }
            return true;
        }

        static bool
        pointerSlotWritesEqual(const std::vector<UninitializedSummaryPointerSlotWrite>& lhs,
                               const std::vector<UninitializedSummaryPointerSlotWrite>& rhs)
        {
            if (lhs.size() != rhs.size())
                return false;
            for (std::size_t i = 0; i < lhs.size(); ++i)
            {
                if (lhs[i].slotOffset != rhs[i].slotOffset ||
                    lhs[i].writeSizeBytes != rhs[i].writeSizeBytes ||
                    lhs[i].pointeeOffset != rhs[i].pointeeOffset || lhs[i].vaList != rhs[i].vaList)
                {
                    return false;
                }
            }
            return true;
        }

        static bool
        pointerSlotStoresEqual(const std::vector<UninitializedSummaryPointerSlotStore>& lhs,
                               const std::vector<UninitializedSummaryPointerSlotStore>& rhs)
        {
            return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                              [](const UninitializedSummaryPointerSlotStore& left,
                                 const UninitializedSummaryPointerSlotStore& right)
                              {
                                  return left.slotOffset == right.slotOffset &&
                                         left.valueArgNo == right.valueArgNo;
                              });
        }

        static bool publicParamEffectEquals(const UninitializedSummaryParamEffect& lhs,
                                            const UninitializedSummaryParamEffect& rhs)
        {
            return lhs.hasUnknownReadBeforeWrite == rhs.hasUnknownReadBeforeWrite &&
                   lhs.hasUnknownWrite == rhs.hasUnknownWrite &&
                   lhs.hasWriteSizedByParam == rhs.hasWriteSizedByParam &&
                   lhs.writeSizeParam == rhs.writeSizeParam &&
                   rangesEqual(lhs.readBeforeWriteRanges, rhs.readBeforeWriteRanges) &&
                   rangesEqual(lhs.writeRanges, rhs.writeRanges) &&
                   rangesEqual(lhs.vaListWriteRanges, rhs.vaListWriteRanges) &&
                   pointerSlotWritesEqual(lhs.pointerSlotWrites, rhs.pointerSlotWrites) &&
                   pointerSlotStoresEqual(lhs.pointerSlotStores, rhs.pointerSlotStores);
        }

        static bool publicFunctionSummaryEquals(const UninitializedSummaryFunction& lhs,
                                                const UninitializedSummaryFunction& rhs)
        {
            if (lhs.complete != rhs.complete)
                return false;
            const std::size_t lhsSize = effectivePublicParamEffectCount(lhs);
            const std::size_t rhsSize = effectivePublicParamEffectCount(rhs);
            if (lhsSize != rhsSize)
                return false;
            for (std::size_t i = 0; i < lhsSize; ++i)
            {
                if (!publicParamEffectEquals(lhs.paramEffects[i], rhs.paramEffects[i]))
                    return false;
            }
            return true;
        }

        static bool mergePublicParamEffect(UninitializedSummaryParamEffect& dst,
                                           const UninitializedSummaryParamEffect& src)
        {
            bool changed = false;
            for (const UninitializedSummaryRange& rr : src.readBeforeWriteRanges)
                changed |= addPublicRange(dst.readBeforeWriteRanges, rr.begin, rr.end);
            for (const UninitializedSummaryRange& wr : src.writeRanges)
                changed |= addPublicRange(dst.writeRanges, wr.begin, wr.end);
            for (const UninitializedSummaryRange& wr : src.vaListWriteRanges)
                changed |= addPublicRange(dst.vaListWriteRanges, wr.begin, wr.end);
            for (const UninitializedSummaryPointerSlotWrite& slotWrite : src.pointerSlotWrites)
            {
                auto it =
                    std::find_if(dst.pointerSlotWrites.begin(), dst.pointerSlotWrites.end(),
                                 [&](const UninitializedSummaryPointerSlotWrite& existing)
                                 {
                                     return existing.slotOffset == slotWrite.slotOffset &&
                                            existing.writeSizeBytes == slotWrite.writeSizeBytes &&
                                            existing.pointeeOffset == slotWrite.pointeeOffset &&
                                            existing.vaList == slotWrite.vaList;
                                 });
                if (it == dst.pointerSlotWrites.end())
                {
                    dst.pointerSlotWrites.push_back(slotWrite);
                    changed = true;
                }
            }
            for (const UninitializedSummaryPointerSlotStore& slotStore : src.pointerSlotStores)
            {
                const bool known =
                    std::any_of(dst.pointerSlotStores.begin(), dst.pointerSlotStores.end(),
                                [&](const UninitializedSummaryPointerSlotStore& existing)
                                {
                                    return existing.slotOffset == slotStore.slotOffset &&
                                           existing.valueArgNo == slotStore.valueArgNo;
                                });
                if (!known)
                {
                    dst.pointerSlotStores.push_back(slotStore);
                    changed = true;
                }
            }
            if (src.hasUnknownReadBeforeWrite && !dst.hasUnknownReadBeforeWrite)
            {
                dst.hasUnknownReadBeforeWrite = true;
                changed = true;
            }
            if (src.hasUnknownWrite && !dst.hasUnknownWrite)
            {
                dst.hasUnknownWrite = true;
                changed = true;
            }
            // A write sized by a parameter gives way to one of unknown size, and so do two
            // that are sized by different parameters.
            if (dst.hasUnknownWrite)
            {
                changed |= dst.hasWriteSizedByParam;
                dst.hasWriteSizedByParam = false;
                dst.writeSizeParam = 0;
            }
            else if (src.hasWriteSizedByParam && !dst.hasWriteSizedByParam)
            {
                dst.hasWriteSizedByParam = true;
                dst.writeSizeParam = src.writeSizeParam;
                changed = true;
            }
            else if (src.hasWriteSizedByParam && dst.writeSizeParam != src.writeSizeParam)
            {
                dst.hasUnknownWrite = true;
                dst.hasWriteSizedByParam = false;
                dst.writeSizeParam = 0;
                changed = true;
            }
            return changed;
        }

        static bool mergePublicFunctionSummary(UninitializedSummaryFunction& dst,
                                               const UninitializedSummaryFunction& src)
        {
            bool changed = false;
            const std::size_t srcSize = effectivePublicParamEffectCount(src);
            if (dst.paramEffects.size() < srcSize)
            {
                dst.paramEffects.resize(srcSize);
                changed = true;
            }
            for (std::size_t i = 0; i < srcSize; ++i)
                changed |= mergePublicParamEffect(dst.paramEffects[i], src.paramEffects[i]);

            const std::size_t beforeTrim = dst.paramEffects.size();
            trimTrailingEmptyPublicParamEffects(dst);
            if (dst.paramEffects.size() != beforeTrim)
                changed = true;
            if (!src.complete && dst.complete)
            {
                dst.complete = false;
                changed = true;
            }
            return changed;
        }

        static UninitializedSummaryIndex
        exportSummaryIndexForModule(llvm::Module& mod, const FunctionSummaryMap& summaries)
        {
            UninitializedSummaryIndex out;
            for (llvm::Function& F : mod)
            {
                if (!shouldExportFunctionSummary(F))
                    continue;

                const auto it = summaries.find(&F);
                if (it == summaries.end())
                    continue;

                FunctionSummary normalized = it->second;
                trimTrailingEmptyParamEffects(normalized);
                // An empty summary says "writes nothing" only from an exact definition: the
                // linker may replace any other one (#157).
                if (normalized.paramEffects.empty() && !F.hasExactDefinition())
                    continue;

                out.functions[linkerSymbolName(F)] = exportPublicFunctionSummary(normalized);
            }
            return out;
        }
    } // namespace

    struct PreparedUninitializedExternalSummariesOpaque
    {
        ExternalSummaryMapByName summariesByName;
    };

    struct PreparedUninitializedModuleContextOpaque
    {
        llvm::DenseSet<const llvm::Function*> summaryScope;
        CalleeSymbolNameMap calleeSymbolNames;
    };

    PreparedUninitializedExternalSummaries
    prepareUninitializedExternalSummaries(const UninitializedSummaryIndex* externalSummaries)
    {
        PreparedUninitializedExternalSummaries prepared;
        auto opaque = std::make_shared<PreparedUninitializedExternalSummariesOpaque>();
        opaque->summariesByName = importExternalSummaryMap(externalSummaries);
        prepared.opaque = std::move(opaque);
        return prepared;
    }

    PreparedUninitializedModuleContext prepareUninitializedModuleContext(
        llvm::Module& mod, const std::function<bool(const llvm::Function&)>& shouldAnalyze)
    {
        PreparedUninitializedModuleContext prepared;
        auto opaque = std::make_shared<PreparedUninitializedModuleContextOpaque>();
        opaque->summaryScope = collectSummaryScope(mod, shouldAnalyze);
        opaque->calleeSymbolNames = buildCalleeSymbolNameMap(mod, opaque->summaryScope);
        prepared.opaque = std::move(opaque);
        return prepared;
    }

    static UninitializedSummaryIndex
    buildPreparedSummaryIndex(llvm::Module& mod,
                              const PreparedUninitializedModuleContext* preparedModule,
                              const PreparedUninitializedExternalSummaries* preparedExternal,
                              unsigned fixpointIterationLimit);

    UninitializedSummaryIndex buildUninitializedSummaryIndex(
        llvm::Module& mod, const std::function<bool(const llvm::Function&)>& shouldAnalyze,
        const UninitializedSummaryIndex* externalSummaries, unsigned fixpointIterationLimit)
    {
        const PreparedUninitializedModuleContext preparedModule =
            prepareUninitializedModuleContext(mod, shouldAnalyze);
        const PreparedUninitializedExternalSummaries prepared =
            prepareUninitializedExternalSummaries(externalSummaries);
        return buildPreparedSummaryIndex(mod, &preparedModule, &prepared, fixpointIterationLimit);
    }

    UninitializedSummaryIndex
    buildUninitializedSummaryIndex(llvm::Module& mod,
                                   const std::function<bool(const llvm::Function&)>& shouldAnalyze,
                                   const PreparedUninitializedExternalSummaries* preparedExternal)
    {
        const PreparedUninitializedModuleContext preparedModule =
            prepareUninitializedModuleContext(mod, shouldAnalyze);
        return buildUninitializedSummaryIndex(mod, &preparedModule, preparedExternal);
    }

    static UninitializedSummaryIndex
    buildPreparedSummaryIndex(llvm::Module& mod,
                              const PreparedUninitializedModuleContext* preparedModule,
                              const PreparedUninitializedExternalSummaries* preparedExternal,
                              unsigned fixpointIterationLimit)
    {
        assert(preparedModule && preparedModule->opaque && "prepared module context is required");
        if (!preparedModule || !preparedModule->opaque)
        {
            return {};
        }
        const llvm::DenseSet<const llvm::Function*>& summaryScope =
            preparedModule->opaque->summaryScope;
        const CalleeSymbolNameMap* calleeSymbolNames = &preparedModule->opaque->calleeSymbolNames;

        auto shouldSummarize = [&](const llvm::Function& F) -> bool
        { return summaryScope.find(&F) != summaryScope.end(); };
        const ExternalSummaryMapByName* externalMap = nullptr;
        if (preparedExternal && preparedExternal->opaque &&
            !preparedExternal->opaque->summariesByName.empty())
        {
            externalMap = &preparedExternal->opaque->summariesByName;
        }
        const LazyPromotedValues promotedValues(mod);
        FunctionSummaryMap summaries =
            computeFunctionSummaries(mod, shouldSummarize, externalMap, calleeSymbolNames,
                                     fixpointIterationLimit, promotedValues.get);
        return exportSummaryIndexForModule(mod, summaries);
    }

    UninitializedSummaryIndex
    buildUninitializedSummaryIndex(llvm::Module& mod,
                                   const PreparedUninitializedModuleContext* preparedModule,
                                   const PreparedUninitializedExternalSummaries* preparedExternal)
    {
        return buildPreparedSummaryIndex(mod, preparedModule, preparedExternal, 0u);
    }

    bool mergeUninitializedSummaryIndex(UninitializedSummaryIndex& dst,
                                        const UninitializedSummaryIndex& src)
    {
        bool changed = false;
        for (const auto& entry : src.functions)
        {
            auto it = dst.functions.find(entry.first);
            if (it == dst.functions.end())
            {
                UninitializedSummaryFunction normalized = entry.second;
                trimTrailingEmptyPublicParamEffects(normalized);
                dst.functions.emplace(entry.first, std::move(normalized));
                changed = true;
                continue;
            }

            if (mergePublicFunctionSummary(it->second, entry.second))
            {
                changed = true;
            }
        }
        return changed;
    }

    bool uninitializedSummaryIndexEquals(const UninitializedSummaryIndex& lhs,
                                         const UninitializedSummaryIndex& rhs)
    {
        if (lhs.functions.size() != rhs.functions.size())
            return false;

        for (const auto& entry : lhs.functions)
        {
            auto rhsIt = rhs.functions.find(entry.first);
            if (rhsIt == rhs.functions.end())
                return false;

            if (!publicFunctionSummaryEquals(entry.second, rhsIt->second))
                return false;
        }

        return true;
    }

    std::unordered_set<std::string>
    computeChangedUninitializedFunctionNames(const UninitializedSummaryIndex& prev,
                                             const UninitializedSummaryIndex& next)
    {
        std::unordered_set<std::string> changed;

        for (const auto& entry : next.functions)
        {
            auto prevIt = prev.functions.find(entry.first);
            if (prevIt == prev.functions.end())
            {
                changed.insert(entry.first);
                continue;
            }
            if (!publicFunctionSummaryEquals(entry.second, prevIt->second))
                changed.insert(entry.first);
        }

        for (const auto& entry : prev.functions)
        {
            if (next.functions.find(entry.first) == next.functions.end())
                changed.insert(entry.first);
        }

        return changed;
    }

    std::unordered_set<std::string>
    getCalleeSymbolNames(const PreparedUninitializedModuleContext& prepared)
    {
        std::unordered_set<std::string> result;
        if (!prepared.opaque)
            return result;
        for (const auto& entry : prepared.opaque->calleeSymbolNames)
            result.insert(entry.second);
        return result;
    }

    std::vector<UninitializedLocalReadIssue> analyzeUninitializedLocalReads(
        llvm::Module& mod, const std::function<bool(const llvm::Function&)>& shouldAnalyze,
        const UninitializedSummaryIndex* externalSummaries, unsigned fixpointIterationLimit)
    {
        std::vector<UninitializedLocalReadIssue> issues;

        const llvm::DenseSet<const llvm::Function*> summaryScope =
            collectSummaryScope(mod, shouldAnalyze);
        auto shouldSummarize = [&](const llvm::Function& F) -> bool
        { return summaryScope.find(&F) != summaryScope.end(); };
        const CalleeSymbolNameMap calleeSymbolNames = buildCalleeSymbolNameMap(mod, summaryScope);
        const ExternalSummaryMapByName externalMap = importExternalSummaryMap(externalSummaries);
        const LazyPromotedValues promotedValues(mod);
        FunctionSummaryMap summaries = computeFunctionSummaries(
            mod, shouldSummarize, externalMap.empty() ? nullptr : &externalMap, &calleeSymbolNames,
            fixpointIterationLimit, promotedValues.get);

        for (const llvm::Function& F : mod)
        {
            if (F.isDeclaration())
                continue;
            if (!shouldAnalyze(F))
                continue;

            analyzeFunction(F, mod.getDataLayout(), summaries,
                            externalMap.empty() ? nullptr : &externalMap, &calleeSymbolNames,
                            fixpointIterationLimit, nullptr, &issues, promotedValues.get);
        }

        return issues;
    }
} // namespace ctrace::stack::analysis
