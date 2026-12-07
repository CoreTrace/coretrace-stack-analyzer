// SPDX-License-Identifier: Apache-2.0
#include "analysis/FunctionFacts.hpp"

#include <llvm/Analysis/AliasAnalysis.h>
#include <llvm/Analysis/AssumptionCache.h>
#include <llvm/Analysis/BasicAliasAnalysis.h>
#include <llvm/Analysis/ConstantFolding.h>
#include <llvm/Analysis/LazyValueInfo.h>
#include <llvm/Analysis/MemoryBuiltins.h>
#include <llvm/Analysis/MemorySSA.h>
#include <llvm/Analysis/TargetLibraryInfo.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/ConstantRange.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/TargetParser/Triple.h>
#include <llvm/Transforms/Utils/GlobalStatus.h>
#include <llvm/Transforms/Utils/VNCoercion.h>

namespace ctrace::stack::analysis
{
    namespace
    {
        /// IntRange stores bounds as long long, so wider integers cannot be represented.
        constexpr unsigned kMaxRangeBitWidth = 64;

        std::optional<IntRange> toIntRange(const llvm::ConstantRange& range)
        {
            if (range.isFullSet() || range.isEmptySet() || range.getBitWidth() > kMaxRangeBitWidth)
                return std::nullopt;

            IntRange out;
            out.hasLower = true;
            out.lower = range.getSignedMin().getSExtValue();
            out.hasUpper = true;
            out.upper = range.getSignedMax().getSExtValue();
            return out;
        }

        /// BasicAA and the MemorySSA built on it. MemorySSA keeps a pointer to the AA, so both
        /// live together.
        struct MemoryModel final
        {
            MemoryModel(llvm::Function& function, const llvm::DataLayout& dataLayout,
                        const llvm::TargetLibraryInfo& libraryInfo,
                        llvm::AssumptionCache& assumptions, llvm::DominatorTree& dominators)
                : basicAA(dataLayout, function, libraryInfo, assumptions, &dominators),
                  aliasAnalysis(libraryInfo)
            {
                aliasAnalysis.addAAResult(basicAA);
                memorySSA =
                    std::make_unique<llvm::MemorySSA>(function, &aliasAnalysis, &dominators);
            }

            llvm::BasicAAResult basicAA;
            llvm::AAResults aliasAnalysis;
            std::unique_ptr<llvm::MemorySSA> memorySSA;
        };

        /// The value that @p load reads from a global that still holds what it starts with:
        /// one of the module alone, that nothing stores to and whose address goes nowhere
        /// that LLVM does not follow. Null otherwise.
        const llvm::Constant* startingValueReadBy(const llvm::LoadInst& load,
                                                  const llvm::DataLayout& dataLayout)
        {
            llvm::APInt offset(dataLayout.getIndexTypeSizeInBits(load.getPointerOperandType()), 0);
            const auto* global = llvm::dyn_cast<llvm::GlobalVariable>(
                load.getPointerOperand()->stripAndAccumulateConstantOffsets(
                    dataLayout, offset, /*AllowNonInbounds=*/true));
            if (!global || !global->hasLocalLinkage() || !global->hasDefinitiveInitializer())
                return nullptr;

            llvm::GlobalStatus status;
            if (llvm::GlobalStatus::analyzeGlobal(global, status) ||
                status.StoredType > llvm::GlobalStatus::InitializerStored)
            {
                return nullptr;
            }
            return llvm::ConstantFoldLoadFromConst(
                const_cast<llvm::Constant*>(global->getInitializer()), load.getType(), offset,
                dataLayout);
        }
    } // namespace

    struct FunctionFacts::Impl final
    {
        explicit Impl(llvm::Function& f)
            : function(f), dataLayout(f.getParent()->getDataLayout()), assumptionCache(f),
              dominatorTree(f), libraryInfoImpl(llvm::Triple(f.getParent()->getTargetTriple())),
              targetLibraryInfo(libraryInfoImpl, &f), lazyValueInfo(&assumptionCache, &dataLayout)
        {
        }

        llvm::Function& function;
        const llvm::DataLayout& dataLayout;
        llvm::AssumptionCache assumptionCache;
        llvm::DominatorTree dominatorTree;
        llvm::TargetLibraryInfoImpl libraryInfoImpl;
        llvm::TargetLibraryInfo targetLibraryInfo;
        llvm::LazyValueInfo lazyValueInfo;
        // Last, so it is destroyed before the analyses it references.
        std::unique_ptr<MemoryModel> memoryModel;
    };

    FunctionFacts::FunctionFacts(llvm::Function& function) : impl_(std::make_unique<Impl>(function))
    {
    }

    FunctionFacts::~FunctionFacts() = default;

    const llvm::DominatorTree& FunctionFacts::dominatorTree() const
    {
        return impl_->dominatorTree;
    }

    llvm::LazyValueInfo& FunctionFacts::lazyValueInfo() const
    {
        return impl_->lazyValueInfo;
    }

    const llvm::TargetLibraryInfo& FunctionFacts::targetLibraryInfo() const
    {
        return impl_->targetLibraryInfo;
    }

    std::optional<IntRange> FunctionFacts::signedRangeAt(const llvm::Value* value,
                                                         const llvm::Instruction* at) const
    {
        if (!value || !value->getType()->isIntegerTy())
            return std::nullopt;

        const unsigned bitWidth = value->getType()->getIntegerBitWidth();
        if (bitWidth == 0 || bitWidth > kMaxRangeBitWidth)
            return std::nullopt;

        // Values defined in unreachable code have no meaningful range and confuse LVI.
        const auto* definition = llvm::dyn_cast<llvm::Instruction>(value);
        if (definition && !impl_->dominatorTree.isReachableFromEntry(definition->getParent()))
            return std::nullopt;

        auto* mutableValue = const_cast<llvm::Value*>(value);
        llvm::ConstantRange combined = llvm::ConstantRange::getFull(bitWidth);

        // LazyValueInfo: branch conditions and llvm.assume dominating the query point.
        if (at && impl_->dominatorTree.isReachableFromEntry(at->getParent()))
        {
            combined = combined.intersectWith(impl_->lazyValueInfo.getConstantRange(
                mutableValue, const_cast<llvm::Instruction*>(at), /*UndefAllowed=*/false));
        }

        // ValueTracking: KnownBits-derived bounds (masks, shifts, zext, urem, ...) plus
        // !range metadata, which LazyValueInfo does not always fold in on its own.
        combined = combined.intersectWith(
            llvm::computeConstantRange(value, /*ForSigned=*/true, /*UseInstrInfo=*/true,
                                       &impl_->assumptionCache, at, &impl_->dominatorTree));

        return toIntRange(combined);
    }

    std::optional<IntRange> FunctionFacts::signedRange(const llvm::Value* value) const
    {
        if (!value)
            return std::nullopt;

        const llvm::Instruction* definitionPoint = llvm::dyn_cast<llvm::Instruction>(value);
        if (!definitionPoint && llvm::isa<llvm::Argument>(value) &&
            !impl_->function.isDeclaration())
        {
            definitionPoint = &impl_->function.getEntryBlock().front();
        }

        return signedRangeAt(value, definitionPoint);
    }

    std::optional<std::uint64_t> FunctionFacts::objectSizeBytes(const llvm::Value* pointer) const
    {
        if (!pointer || !pointer->getType()->isPointerTy())
            return std::nullopt;

        llvm::ObjectSizeOpts options;
        options.RoundToAlign = false;
        options.NullIsUnknownSize = true;
        // Keep the smallest candidate when a phi or select merges differently sized objects,
        // so any bound derived from the result holds on every incoming path.
        options.EvalMode = llvm::ObjectSizeOpts::Mode::Min;

        llvm::ObjectSizeOffsetVisitor visitor(impl_->dataLayout, &impl_->targetLibraryInfo,
                                              impl_->function.getContext(), options);
        const llvm::SizeOffsetAPInt result = visitor.compute(const_cast<llvm::Value*>(pointer));
        if (!result.bothKnown() || result.Size.getActiveBits() > kMaxRangeBitWidth)
            return std::nullopt;

        return result.Size.getZExtValue();
    }

    const llvm::MemoryAccess* FunctionFacts::clobberingAccess(const llvm::LoadInst& load) const
    {
        Impl& impl = *impl_;
        if (!impl.memoryModel)
        {
            impl.memoryModel = std::make_unique<MemoryModel>(
                impl.function, impl.dataLayout, impl.targetLibraryInfo, impl.assumptionCache,
                impl.dominatorTree);
        }
        return impl.memoryModel->memorySSA->getWalker()->getClobberingMemoryAccess(&load);
    }

    const llvm::Constant* FunctionFacts::constantReadBy(const llvm::LoadInst& load) const
    {
        if (!load.isSimple())
            return nullptr;
        const llvm::DataLayout& dataLayout = impl_->dataLayout;
        if (const llvm::Constant* starting = startingValueReadBy(load, dataLayout))
            return starting;

        const auto* write = llvm::dyn_cast_or_null<llvm::MemoryDef>(clobberingAccess(load));
        llvm::Instruction* writer = write ? write->getMemoryInst() : nullptr;
        if (!writer)
            return nullptr;

        llvm::Type* type = load.getType();
        auto* pointer = const_cast<llvm::Value*>(load.getPointerOperand());
        if (auto* store = llvm::dyn_cast<llvm::StoreInst>(writer))
        {
            auto* stored = llvm::dyn_cast<llvm::Constant>(store->getValueOperand());
            if (!stored)
                return nullptr;
            const int offset =
                llvm::VNCoercion::analyzeLoadFromClobberingStore(type, pointer, store, dataLayout);
            return offset < 0 ? nullptr
                              : llvm::VNCoercion::getConstantValueForLoad(
                                    stored, static_cast<unsigned>(offset), type, dataLayout);
        }
        if (auto* intrinsic = llvm::dyn_cast<llvm::MemIntrinsic>(writer))
        {
            const int offset = llvm::VNCoercion::analyzeLoadFromClobberingMemInst(
                type, pointer, intrinsic, dataLayout);
            return offset < 0 ? nullptr
                              : llvm::VNCoercion::getConstantMemInstValueForLoad(
                                    intrinsic, static_cast<unsigned>(offset), type, dataLayout);
        }
        return nullptr;
    }

    void FunctionFacts::loadsReadingStore(const llvm::StoreInst& store,
                                          llvm::SmallVectorImpl<llvm::LoadInst*>& loads) const
    {
        using namespace llvm;
        if (!store.isSimple())
            return;
        const Value* slot = store.getPointerOperand();
        const Type* type = store.getValueOperand()->getType();

        SmallVector<LoadInst*, 4> candidates;
        const auto* alloca = dyn_cast<AllocaInst>(slot);
        bool onlyThisStore = alloca && alloca->getFunction() == &impl_->function;
        for (const Use& use : slot->uses())
        {
            if (auto* load = dyn_cast<LoadInst>(use.getUser()))
            {
                if (load->isSimple() && load->getType() == type)
                    candidates.push_back(load);
                continue;
            }
            // Any other use but this store writing the slot may write it, or let an alias or a
            // call write it.
            if (use.getUser() != &store || use.getOperandNo() != store.getPointerOperandIndex())
                onlyThisStore = false;
        }

        for (LoadInst* load : candidates)
        {
            if (onlyThisStore)
            {
                if (impl_->dominatorTree.dominates(&store, load))
                    loads.push_back(load);
                continue;
            }
            const auto* def = dyn_cast_or_null<MemoryDef>(clobberingAccess(*load));
            if (def && def->getMemoryInst() == &store)
                loads.push_back(load);
        }
    }
} // namespace ctrace::stack::analysis
