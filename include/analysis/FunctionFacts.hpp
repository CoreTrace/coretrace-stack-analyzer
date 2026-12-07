// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "analysis/IntRanges.hpp"

#include <cstdint>
#include <memory>
#include <optional>

namespace llvm
{
    class Constant;
    class DominatorTree;
    class Function;
    class Instruction;
    class LazyValueInfo;
    class LoadInst;
    class MemoryAccess;
    template <typename T> class SmallVectorImpl;
    class StoreInst;
    class TargetLibraryInfo;
    class Value;
} // namespace llvm

namespace ctrace::stack::analysis
{
    /// @brief Per-function bundle of upstream LLVM analyses, built once and shared.
    ///
    /// LazyValueInfo needs an AssumptionCache, ObjectSizeOffsetVisitor needs a
    /// TargetLibraryInfo, and both want a DominatorTree. Owning them together keeps that
    /// wiring in one place instead of re-deriving it in every analysis that wants a fact
    /// about a value.
    ///
    /// ScalarEvolution is deliberately absent. The analyzer reads -O0 IR, where a loop
    /// counter lives in a multiply-assigned alloca that SCEV cannot see through, and the
    /// arithmetic it would bound carries nsw, which @ref computeIntRanges refuses on purpose.
    /// @ref PromotedValues runs it on a promoted, sanitized copy of the module instead.
    class FunctionFacts final
    {
      public:
        explicit FunctionFacts(llvm::Function& function);
        ~FunctionFacts();

        FunctionFacts(const FunctionFacts&) = delete;
        FunctionFacts& operator=(const FunctionFacts&) = delete;
        FunctionFacts(FunctionFacts&&) = delete;
        FunctionFacts& operator=(FunctionFacts&&) = delete;

        [[nodiscard]] const llvm::DominatorTree& dominatorTree() const;
        [[nodiscard]] llvm::LazyValueInfo& lazyValueInfo() const;
        [[nodiscard]] const llvm::TargetLibraryInfo& targetLibraryInfo() const;

        /// @brief Signed range of @p value provable at program point @p at.
        /// @param value Integer value to bound; non-integer values yield no range.
        /// @param at Context instruction, or nullptr to only use context-free facts.
        /// @return The range, or nullopt when nothing narrower than the full type is known.
        [[nodiscard]] std::optional<IntRange> signedRangeAt(const llvm::Value* value,
                                                            const llvm::Instruction* at) const;

        /// @brief Signed range of @p value provable wherever it is live.
        ///
        /// Queried at the definition of @p value: the set of values a definition can take is
        /// fixed there, and dominating guards can only narrow it further downstream, so the
        /// result stays valid at every use. This is what makes the range safe to publish in a
        /// program-point-free map such as the one returned by @ref computeIntRanges.
        [[nodiscard]] std::optional<IntRange> signedRange(const llvm::Value* value) const;

        /// @brief Allocation size, in bytes, of the object @p pointer points into.
        ///
        /// Backed by ObjectSizeOffsetVisitor, so it covers allocas, globals, byval arguments
        /// and TargetLibraryInfo-recognised allocators (malloc/calloc/realloc/new/...).
        /// Merge points keep the smallest candidate, so the size holds on every path.
        [[nodiscard]] std::optional<std::uint64_t>
        objectSizeBytes(const llvm::Value* pointer) const;

        /// @brief Access that may last have written the memory read by @p load (MemorySSA
        /// clobber).
        ///
        /// BasicAA and MemorySSA are built on the first call, so functions that never ask pay
        /// nothing. Loads of one pointer with one clobber read the same value; a clobber that
        /// stores to that pointer is the value they read.
        [[nodiscard]] const llvm::MemoryAccess* clobberingAccess(const llvm::LoadInst& load) const;

        /// @brief Constant that @p load reads, when the write that last reaches its memory is
        /// a store of a constant, or a memory intrinsic with a constant content, that covers
        /// the whole value read, or when it reads a global that nothing ever stores to.
        ///
        /// The write is the MemorySSA clobber of @p load, and what it gives the load is worked
        /// out as GVN does (VNCoercion). Null when the clobber is anything else, a merge of
        /// several writes included, or when it covers a part of the value only. The global is
        /// one of the module alone, whose every use LLVM follows (GlobalStatus): it still
        /// holds the value it starts with.
        [[nodiscard]] const llvm::Constant* constantReadBy(const llvm::LoadInst& load) const;

        /// @brief Appends to @p loads the simple loads, of the stored type and from the stored
        /// pointer, that read exactly the value @p store writes.
        ///
        /// A load reads it when its clobber is @p store. A local slot that @p store alone
        /// writes, whose address is only loaded from, needs no MemorySSA: no other store, call
        /// or alias can change it, so a load reads the stored value wherever @p store dominates
        /// it. A slot written elsewhere, or whose address goes anywhere else, takes the clobber.
        void loadsReadingStore(const llvm::StoreInst& store,
                               llvm::SmallVectorImpl<llvm::LoadInst*>& loads) const;

      private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };
} // namespace ctrace::stack::analysis
