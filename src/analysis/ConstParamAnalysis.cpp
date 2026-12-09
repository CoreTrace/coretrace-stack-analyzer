// SPDX-License-Identifier: Apache-2.0
#include "analysis/ConstParamAnalysis.hpp"
#include "analysis/IRValueUtils.hpp"
#include "analysis/AnalyzerUtils.hpp"

#include <algorithm>
#include <cctype>

#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/IR/Argument.h>
#include <llvm/IR/Attributes.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Operator.h>

namespace ctrace::stack::analysis
{
    namespace
    {
        struct TypeQualifiers
        {
            std::uint64_t isConst : 1 = false;
            std::uint64_t isVolatile : 1 = false;
            std::uint64_t isRestrict : 1 = false;
            std::uint64_t reservedFlags : 61 = 0;
        };

        struct StrippedDIType
        {
            const llvm::DIType* type = nullptr;
            TypeQualifiers quals;
        };

        struct ParamTypeInfo
        {
            const llvm::DIType* originalType = nullptr;
            const llvm::DIType* pointeeType = nullptr;        // unqualified, typedefs stripped
            const llvm::DIType* pointeeDisplayType = nullptr; // unqualified, typedefs preserved
            std::uint64_t isPointer : 1 = false;
            std::uint64_t isReference : 1 = false;
            std::uint64_t isRvalueReference : 1 = false;
            std::uint64_t pointerConst : 1 = false;
            std::uint64_t pointerVolatile : 1 = false;
            std::uint64_t pointerRestrict : 1 = false;
            std::uint64_t pointeeConst : 1 = false;
            std::uint64_t pointeeVolatile : 1 = false;
            std::uint64_t pointeeRestrict : 1 = false;
            std::uint64_t isDoublePointer : 1 = false;
            std::uint64_t isVoid : 1 = false;
            std::uint64_t isFunctionPointer : 1 = false;
            std::uint64_t reservedFlags : 52 = 0;
        };

        static const llvm::DIType* stripTypedefs(const llvm::DIType* type)
        {
            using namespace llvm;
            const DIType* cur = type;
            while (cur)
            {
                auto* DT = dyn_cast<DIDerivedType>(cur);
                if (!DT)
                    break;
                auto tag = DT->getTag();
                if (tag == dwarf::DW_TAG_typedef)
                {
                    cur = DT->getBaseType();
                    continue;
                }
                break;
            }
            return cur;
        }

        static StrippedDIType stripQualifiers(const llvm::DIType* type)
        {
            using namespace llvm;
            StrippedDIType out;
            out.type = type;

            while (out.type)
            {
                auto* DT = dyn_cast<DIDerivedType>(out.type);
                if (!DT)
                    break;
                auto tag = DT->getTag();
                if (tag == dwarf::DW_TAG_const_type)
                {
                    out.quals.isConst = true;
                    out.type = DT->getBaseType();
                    continue;
                }
                if (tag == dwarf::DW_TAG_volatile_type)
                {
                    out.quals.isVolatile = true;
                    out.type = DT->getBaseType();
                    continue;
                }
                if (tag == dwarf::DW_TAG_restrict_type)
                {
                    out.quals.isRestrict = true;
                    out.type = DT->getBaseType();
                    continue;
                }
                break;
            }

            return out;
        }

        static std::string formatDITypeName(const llvm::DIType* type)
        {
            using namespace llvm;
            if (!type)
                return std::string("<unknown type>");

            if (auto* BT = dyn_cast<DIBasicType>(type))
            {
                if (!BT->getName().empty())
                    return BT->getName().str();
            }

            if (auto* CT = dyn_cast<DICompositeType>(type))
            {
                if (!CT->getName().empty())
                    return CT->getName().str();
                if (!CT->getIdentifier().empty())
                    return CT->getIdentifier().str();
            }

            if (auto* DT = dyn_cast<DIDerivedType>(type))
            {
                auto tag = DT->getTag();
                if (tag == dwarf::DW_TAG_typedef && !DT->getName().empty())
                {
                    return DT->getName().str();
                }
                if ((tag == dwarf::DW_TAG_const_type) || (tag == dwarf::DW_TAG_volatile_type) ||
                    (tag == dwarf::DW_TAG_restrict_type))
                {
                    return formatDITypeName(DT->getBaseType());
                }
                if (!DT->getName().empty())
                    return DT->getName().str();
            }

            if (auto* ST = dyn_cast<DISubroutineType>(type))
            {
                (void)ST;
                return std::string("<function>");
            }

            return std::string("<anonymous type>");
        }

        // A va_list is a type of its own, whatever the target makes of it: clang declares it as
        // the typedef __builtin_va_list, of a pointer or of a structure, or of an array of one
        // __va_list_tag, which a parameter turns into a pointer to it. No const form of it stays a
        // va_list, and va_copy refuses a pointer to const. A type of the program that is only
        // named va_list, such as a C++ alias in a namespace, is not one.
        static bool isVaList(const llvm::DIType* type)
        {
            using namespace llvm;
            for (const DIType* cur = stripQualifiers(type).type; cur;)
            {
                const auto* DT = dyn_cast<DIDerivedType>(cur);
                if (!DT)
                    return false;
                if (DT->getTag() == dwarf::DW_TAG_typedef)
                {
                    if (DT->getName() == "__builtin_va_list")
                        return true;
                    cur = DT->getBaseType();
                    continue;
                }
                if (DT->getTag() != dwarf::DW_TAG_pointer_type)
                    return false;
                const auto* pointee =
                    dyn_cast_or_null<DICompositeType>(stripTypedefs(DT->getBaseType()));
                return pointee && pointee->getName() == "__va_list_tag";
            }
            return false;
        }

        static bool buildParamTypeInfo(const llvm::DIType* type, ParamTypeInfo& info)
        {
            using namespace llvm;
            if (!type || isVaList(type))
                return false;

            info.originalType = type;

            StrippedDIType top = stripQualifiers(type);
            info.pointerConst = top.quals.isConst;
            info.pointerVolatile = top.quals.isVolatile;
            info.pointerRestrict = top.quals.isRestrict;

            const DIType* topType = stripTypedefs(top.type);
            auto* derived = dyn_cast<DIDerivedType>(topType);
            if (!derived)
                return false;

            auto tag = derived->getTag();
            if (tag == dwarf::DW_TAG_pointer_type)
            {
                info.isPointer = true;
            }
            else if (tag == dwarf::DW_TAG_reference_type)
            {
                info.isReference = true;
            }
            else if (tag == dwarf::DW_TAG_rvalue_reference_type)
            {
                info.isReference = true;
                info.isRvalueReference = true;
            }
            else
            {
                return false;
            }

            const DIType* baseType = derived->getBaseType();
            StrippedDIType base = stripQualifiers(baseType);
            info.pointeeConst = base.quals.isConst;
            info.pointeeVolatile = base.quals.isVolatile;
            info.pointeeRestrict = base.quals.isRestrict;
            info.pointeeDisplayType = base.type ? base.type : baseType;

            const DIType* baseNoTypedef = stripTypedefs(base.type);
            info.pointeeType = baseNoTypedef;

            if (!baseNoTypedef)
                return true;

            if (auto* baseDerived = dyn_cast<DIDerivedType>(baseNoTypedef))
            {
                auto baseTag = baseDerived->getTag();
                if (baseTag == dwarf::DW_TAG_pointer_type ||
                    baseTag == dwarf::DW_TAG_reference_type ||
                    baseTag == dwarf::DW_TAG_rvalue_reference_type)
                {
                    info.isDoublePointer = true;
                }
            }

            if (isa<DISubroutineType>(baseNoTypedef))
                info.isFunctionPointer = true;

            if (auto* basic = dyn_cast<DIBasicType>(baseNoTypedef))
            {
                if (basic->getName() == "void")
                    info.isVoid = true;
            }

            return true;
        }

        static std::string buildTypeString(const ParamTypeInfo& info, const std::string& baseName,
                                           bool addPointeeConst, bool includePointerConst,
                                           const std::string& paramName)
        {
            std::string out;
            if (info.pointeeConst || addPointeeConst)
                out += "const ";
            if (info.pointeeVolatile)
                out += "volatile ";
            out += baseName.empty() ? std::string("<unknown type>") : baseName;

            if (info.isReference)
            {
                out += info.isRvalueReference ? " &&" : " &";
                if (!paramName.empty())
                {
                    out += paramName;
                }
                return out;
            }

            if (info.isPointer)
            {
                out += " *";
                if (includePointerConst && info.pointerConst)
                    out += " const";
                if (info.pointerVolatile)
                    out += " volatile";
                if (info.pointerRestrict)
                    out += " restrict";
            }

            if (!paramName.empty())
            {
                if (!out.empty() && (out.back() == '*' || out.back() == '&'))
                    out += paramName;
                else
                    out += " " + paramName;
            }

            return out;
        }

        static std::string buildPointeeQualPrefix(const ParamTypeInfo& info, bool addConst)
        {
            std::string out;
            if (addConst)
                out += "const ";
            if (info.pointeeVolatile)
                out += "volatile ";
            if (info.pointeeRestrict)
                out += "restrict ";
            return out;
        }

        enum class ParamWriteState : std::uint8_t
        {
            NoWrite = 0,
            // No write, as far as the callees' declared const parameters say: their bodies are
            // not read, and one may cast the qualifier away (#167).
            NoWriteByContract = 1,
            Unknown = 2,
            MayWrite = 3
        };

        static bool writesNothing(ParamWriteState state)
        {
            return state == ParamWriteState::NoWrite || state == ParamWriteState::NoWriteByContract;
        }

        // The least certain of both.
        static ParamWriteState mergeParamWriteState(ParamWriteState lhs, ParamWriteState rhs)
        {
            return std::max(lhs, rhs);
        }

        static bool calleeParamIsReadOnly(const llvm::Function* callee, unsigned argIndex)
        {
            if (!callee || argIndex >= callee->arg_size())
                return false;

            const llvm::Argument& param = *callee->getArg(argIndex);
            const ParameterDebugBinding binding = resolveParameterDebugBinding(*callee, param);
            if (!binding.type)
                return false;

            ParamTypeInfo typeInfo;
            if (!buildParamTypeInfo(binding.type, typeInfo))
                return false;

            if (typeInfo.isDoublePointer || typeInfo.isVoid || typeInfo.isFunctionPointer)
                return false;

            if (!typeInfo.isPointer && !typeInfo.isReference)
                return false;

            return typeInfo.pointeeConst;
        }

        static ParamWriteState callArgWriteState(const llvm::CallBase& CB, unsigned argIndex,
                                                 const ConstPointeeParamIndex* otherModules)
        {
            using namespace llvm;

            const Function* callee = directCallee(CB);

            if (!callee)
                return ParamWriteState::Unknown;

            if (auto* MI = dyn_cast<MemIntrinsic>(&CB))
            {
                if (isa<MemSetInst>(MI))
                    return argIndex == 0 ? ParamWriteState::MayWrite : ParamWriteState::NoWrite;
                if (isa<MemTransferInst>(MI))
                    return argIndex == 0 ? ParamWriteState::MayWrite : ParamWriteState::NoWrite;
            }

            if (callee->isIntrinsic())
            {
                switch (callee->getIntrinsicID())
                {
                case Intrinsic::dbg_declare:
                case Intrinsic::dbg_value:
                case Intrinsic::dbg_label:
                case Intrinsic::lifetime_start:
                case Intrinsic::lifetime_end:
                case Intrinsic::invariant_start:
                case Intrinsic::invariant_end:
                case Intrinsic::assume:
                    return ParamWriteState::NoWrite;
                default:
                    break;
                }
            }

            if (callee->doesNotAccessMemory())
                return ParamWriteState::NoWrite;
            if (callee->onlyReadsMemory())
                return ParamWriteState::NoWrite;

            // Defined in another module: its parameter types, when the call passes one argument per
            // parameter (#157). A declaration without a prototype is variadic in the IR, and still
            // qualifies.
            if (otherModules && callee->isDeclaration())
            {
                const auto it = otherModules->functions.find(linkerSymbolName(*callee));
                if (it != otherModules->functions.end() && it->second.size() == CB.arg_size() &&
                    it->second[argIndex])
                {
                    return ParamWriteState::NoWriteByContract;
                }
            }

            if (argIndex >= callee->arg_size())
                return ParamWriteState::Unknown; // varargs or unknown

            const AttributeList& attrs = callee->getAttributes();
            if (attrs.hasParamAttr(argIndex, Attribute::ReadOnly) ||
                attrs.hasParamAttr(argIndex, Attribute::ReadNone))
            {
                return ParamWriteState::NoWrite;
            }
            if (attrs.hasParamAttr(argIndex, Attribute::WriteOnly))
                return ParamWriteState::MayWrite;

            if (const auto* calleeArg = callee->getArg(argIndex))
            {
                if (calleeArg->onlyReadsMemory())
                    return ParamWriteState::NoWrite;
            }

            if (calleeParamIsReadOnly(callee, argIndex))
                return ParamWriteState::NoWriteByContract;

            return ParamWriteState::Unknown;
        }

        static ParamWriteState argumentWriteStateFromMetadata(const llvm::Argument& Arg)
        {
            using namespace llvm;

            if (Arg.hasAttribute(Attribute::WriteOnly))
                return ParamWriteState::MayWrite;

            if (Arg.onlyReadsMemory() || Arg.hasAttribute(Attribute::ReadOnly) ||
                Arg.hasAttribute(Attribute::ReadNone))
            {
                return ParamWriteState::NoWrite;
            }

            return ParamWriteState::Unknown;
        }

        static ParamWriteState valueWriteState(const llvm::Value* root, const llvm::Function& F,
                                               const ConstPointeeParamIndex* otherModules)
        {
            using namespace llvm;
            (void)F;

            SmallPtrSet<const Value*, 32> visited;
            SmallVector<const Value*, 16> worklist;
            worklist.push_back(root);
            ParamWriteState aggregate = ParamWriteState::NoWrite;

            while (!worklist.empty())
            {
                const Value* V = worklist.pop_back_val();
                if (!visited.insert(V).second)
                    continue;

                for (const Use& U : V->uses())
                {
                    const User* Usr = U.getUser();

                    if (auto* SI = dyn_cast<StoreInst>(Usr))
                    {
                        if (SI->getPointerOperand() == V)
                            return ParamWriteState::MayWrite;
                        if (SI->getValueOperand() == V)
                        {
                            const Value* dst = SI->getPointerOperand()->stripPointerCasts();
                            if (auto* AI = dyn_cast<AllocaInst>(dst))
                            {
                                for (const Use& AU : AI->uses())
                                {
                                    if (auto* LI = dyn_cast<LoadInst>(AU.getUser()))
                                    {
                                        if (LI->getPointerOperand()->stripPointerCasts() == AI)
                                            worklist.push_back(LI);
                                    }
                                }
                            }
                            else
                            {
                                aggregate =
                                    mergeParamWriteState(aggregate, ParamWriteState::Unknown);
                            }
                        }
                        continue;
                    }

                    if (auto* AI = dyn_cast<AtomicRMWInst>(Usr))
                    {
                        if (AI->getPointerOperand() == V)
                            return ParamWriteState::MayWrite;
                        continue;
                    }

                    if (auto* CX = dyn_cast<AtomicCmpXchgInst>(Usr))
                    {
                        if (CX->getPointerOperand() == V)
                            return ParamWriteState::MayWrite;
                        continue;
                    }

                    if (auto* CB = dyn_cast<CallBase>(Usr))
                    {
                        for (unsigned i = 0; i < CB->arg_size(); ++i)
                        {
                            if (CB->getArgOperand(i) == V)
                            {
                                const ParamWriteState callWriteState =
                                    callArgWriteState(*CB, i, otherModules);
                                if (callWriteState == ParamWriteState::MayWrite)
                                    return ParamWriteState::MayWrite;
                                aggregate = mergeParamWriteState(aggregate, callWriteState);
                            }
                        }
                        continue;
                    }

                    if (auto* GEP = dyn_cast<GetElementPtrInst>(Usr))
                    {
                        worklist.push_back(GEP);
                        continue;
                    }
                    if (auto* BC = dyn_cast<BitCastInst>(Usr))
                    {
                        worklist.push_back(BC);
                        continue;
                    }
                    if (auto* ASC = dyn_cast<AddrSpaceCastInst>(Usr))
                    {
                        worklist.push_back(ASC);
                        continue;
                    }
                    if (auto* PN = dyn_cast<PHINode>(Usr))
                    {
                        if (PN->getType()->isPointerTy())
                            worklist.push_back(PN);
                        continue;
                    }
                    if (auto* Sel = dyn_cast<SelectInst>(Usr))
                    {
                        if (Sel->getType()->isPointerTy())
                            worklist.push_back(Sel);
                        continue;
                    }
                    if (auto* CI = dyn_cast<CastInst>(Usr))
                    {
                        if (CI->getType()->isPointerTy())
                            worklist.push_back(CI);
                        continue;
                    }
                    if (isa<PtrToIntInst>(Usr))
                    {
                        aggregate = mergeParamWriteState(aggregate, ParamWriteState::Unknown);
                        continue;
                    }
                }
            }

            return aggregate;
        }

        static bool isAnonymousTypeName(llvm::StringRef typeName)
        {
            return typeName.empty() || typeName == "<unknown type>" ||
                   typeName == "<anonymous type>";
        }

        static bool isLikelyForwardingTypeName(llvm::StringRef typeName)
        {
            if (typeName.empty())
                return false;
            if (typeName.size() == 1)
            {
                const unsigned char c = static_cast<unsigned char>(typeName.front());
                if (std::isalpha(c) && std::isupper(c))
                    return true;
            }
            if (typeName.contains("type-parameter-"))
                return true;
            if (typeName.ends_with("_Tp"))
                return true;
            return false;
        }

        static bool argumentLooksCallable(const llvm::Argument& Arg)
        {
            for (const llvm::Use& use : Arg.uses())
            {
                const auto* CB = llvm::dyn_cast<llvm::CallBase>(use.getUser());
                if (!CB)
                    continue;
                if (CB->isCallee(&use))
                    return true;
                const llvm::Function* callee = directCallee(*CB);
                if (!callee)
                    continue;
                if (const llvm::DISubprogram* SP = callee->getSubprogram())
                {
                    if (SP->getName().contains("operator()"))
                        return true;
                }
            }
            return false;
        }

        static bool shouldSuppressConstParamIssue(const llvm::Argument& Arg,
                                                  const ParameterDebugBinding& binding,
                                                  const ParamTypeInfo& typeInfo,
                                                  llvm::StringRef baseTypeName)
        {
            if (binding.isArtificial)
                return true;

            if (typeInfo.isRvalueReference)
            {
                if (isLikelyForwardingTypeName(baseTypeName))
                    return true;
                if (argumentLooksCallable(Arg))
                    return true;
            }

            return false;
        }

        static double computeIssueConfidence(const ParameterDebugBinding& binding,
                                             bool provenReadOnlyByMetadata, bool anonymousType)
        {
            double confidence = 0.58;
            switch (binding.confidence)
            {
            case ParameterBindingConfidence::High:
                confidence = 0.85;
                break;
            case ParameterBindingConfidence::Medium:
                confidence = 0.72;
                break;
            case ParameterBindingConfidence::Low:
                confidence = 0.58;
                break;
            }
            if (provenReadOnlyByMetadata)
                confidence += 0.07;
            if (anonymousType && confidence > 0.50)
                confidence = 0.50;
            if (confidence > 0.95)
                confidence = 0.95;
            return confidence;
        }

        static bool hasDtorToken(llvm::StringRef symbol, llvm::StringRef token)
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

        static bool isLikelyCppDestructor(const llvm::Function& F)
        {
            const llvm::StringRef symbol = F.getName();
            if (symbol.starts_with("_Z"))
            {
                return hasDtorToken(symbol, "D0") || hasDtorToken(symbol, "D1") ||
                       hasDtorToken(symbol, "D2");
            }

            if (const llvm::DISubprogram* SP = F.getSubprogram())
            {
                if (SP->getName().contains("~"))
                    return true;
            }

            return false;
        }

        // Whether the address of @F goes where it can be called from later: to a call as an
        // argument, into memory, out of a function, or into the initializer of a variable. A
        // constant that holds the address is followed to its own users.
        static bool addressIsGivenAway(const llvm::Function& F)
        {
            using namespace llvm;

            SmallVector<const Constant*, 8> holders{&F};
            SmallPtrSet<const Constant*, 8> seen{&F};
            while (!holders.empty())
            {
                const Constant* holder = holders.pop_back_val();
                for (const Use& use : holder->uses())
                {
                    const User* user = use.getUser();
                    if (const auto* instruction = dyn_cast<Instruction>(user))
                    {
                        const auto* call = dyn_cast<CallBase>(instruction);
                        if ((call && call->isCallee(&use)) || isa<CmpInst>(instruction))
                            continue;
                        return true;
                    }
                    if (const auto* variable = dyn_cast<GlobalVariable>(user))
                    {
                        // llvm.used and its like list functions: nothing calls them from there.
                        if (!variable->getName().starts_with("llvm."))
                            return true;
                        continue;
                    }
                    // An alias is another name of the function, a function holds the address of
                    // its personality routine, and the address of a label names its function:
                    // none is a pointer to call the function through.
                    if (isa<GlobalValue>(user) || isa<BlockAddress>(user))
                        continue;
                    if (const auto* constant = dyn_cast<Constant>(user))
                    {
                        if (seen.insert(constant).second)
                            holders.push_back(constant);
                    }
                }
            }
            return false;
        }

        // A virtual function is in the table of its class, where its type follows the function it
        // overrides: that is not the use of a callback.
        static bool isVirtual(const llvm::Function& F)
        {
            const llvm::DISubprogram* subprogram = F.getSubprogram();
            if (!subprogram)
                return false;
            const llvm::DISubprogram* declaration = subprogram->getDeclaration();
            return subprogram->getVirtuality() != llvm::dwarf::DW_VIRTUALITY_none ||
                   (declaration && declaration->getVirtuality() != llvm::dwarf::DW_VIRTUALITY_none);
        }

        // A lambda converted to a pointer to function: the pointer holds a function that the
        // compiler writes in the lambda's class, and that function calls the lambda's body, @F.
        static bool calledFromGeneratedCallback(const llvm::Function& F)
        {
            using namespace llvm;

            const DISubprogram* subprogram = F.getSubprogram();
            if (!subprogram)
                return false;
            for (const User* user : F.users())
            {
                const auto* call = dyn_cast<CallBase>(user);
                if (!call || call->getCalledOperand() != &F)
                    continue;
                const Function* caller = call->getFunction();
                const DISubprogram* callerSubprogram = caller->getSubprogram();
                if (callerSubprogram && callerSubprogram->isArtificial() &&
                    callerSubprogram->getScope() == subprogram->getScope() &&
                    addressIsGivenAway(*caller))
                {
                    return true;
                }
            }
            return false;
        }

        // A function used as a callback is called through a pointer to function, and the type of
        // that pointer sets the types of its parameters: const cannot be added to them (#217).
        static bool signatureSetByCallbackUse(const llvm::Function& F,
                                              const ConstPointeeParamIndex* otherModules)
        {
            if (isVirtual(F))
                return false;
            if (addressIsGivenAway(F) || calledFromGeneratedCallback(F))
                return true;
            return otherModules && !F.hasLocalLinkage() &&
                   otherModules->callbacks.contains(linkerSymbolName(F));
        }

        static void analyzeConstParamsInFunction(llvm::Function& F,
                                                 std::vector<ConstParamIssue>& out,
                                                 const ConstPointeeParamIndex* otherModules)
        {
            using namespace llvm;

            if (F.isDeclaration())
                return;
            if (isLikelyCppDestructor(F))
                return;
            if (signatureSetByCallbackUse(F, otherModules))
                return;

            for (Argument& Arg : F.args())
            {
                const ParameterDebugBinding binding = resolveParameterDebugBinding(F, Arg);
                if (!binding.type)
                    continue;

                ParamTypeInfo typeInfo;
                if (!buildParamTypeInfo(binding.type, typeInfo))
                    continue;

                if (!typeInfo.isPointer && !typeInfo.isReference)
                    continue;
                if (typeInfo.isDoublePointer || typeInfo.isVoid || typeInfo.isFunctionPointer)
                    continue;
                if (typeInfo.pointeeConst)
                    continue;

                const ParamWriteState metadataWriteState = argumentWriteStateFromMetadata(Arg);
                if (metadataWriteState == ParamWriteState::MayWrite)
                    continue;
                const bool readOnlyByMetadata = metadataWriteState == ParamWriteState::NoWrite;

                const ParamWriteState writeState = readOnlyByMetadata
                                                       ? ParamWriteState::NoWrite
                                                       : valueWriteState(&Arg, F, otherModules);
                if (!writesNothing(writeState))
                    continue;

                const std::string paramName =
                    binding.name.empty() ? Arg.getName().str() : binding.name;
                const std::string baseName = formatDITypeName(typeInfo.pointeeDisplayType);
                const bool anonymousType = isAnonymousTypeName(baseName);
                if (shouldSuppressConstParamIssue(Arg, binding, typeInfo, baseName))
                    continue;

                ConstParamIssue issue;
                issue.funcName = F.getName().str();
                issue.binding = binding;
                issue.confidence =
                    computeIssueConfidence(binding, readOnlyByMetadata, anonymousType);
                issue.pointerConstOnly =
                    typeInfo.isPointer && typeInfo.pointerConst && !typeInfo.pointeeConst;
                issue.isReference = typeInfo.isReference;
                issue.isRvalueRef = typeInfo.isRvalueReference;
                issue.reliesOnCalleeConst = writeState == ParamWriteState::NoWriteByContract;

                issue.currentType = buildTypeString(typeInfo, baseName, false, true, paramName);
                if (typeInfo.isRvalueReference)
                {
                    std::string valuePrefix = buildPointeeQualPrefix(typeInfo, false);
                    std::string constRefPrefix = buildPointeeQualPrefix(typeInfo, true);
                    issue.suggestedType = valuePrefix + baseName + " " + paramName;
                    issue.suggestedTypeAlt = constRefPrefix + baseName + " &" + paramName;
                }
                else
                {
                    issue.suggestedType =
                        buildTypeString(typeInfo, baseName, true, false, paramName);
                }

                out.push_back(std::move(issue));
            }
        }
    } // namespace

    ConstPointeeParamIndex collectConstPointeeParams(const llvm::Module& mod)
    {
        ConstPointeeParamIndex index;
        for (const llvm::Function& F : mod)
        {
            if (F.isDeclaration() || F.hasLocalLinkage())
                continue;
            const bool declaresParams = F.hasExactDefinition() && !F.isVarArg();
            std::vector<bool> params(F.arg_size(), false);
            for (unsigned i = 0; declaresParams && i < F.arg_size(); ++i)
                params[i] = calleeParamIsReadOnly(&F, i);
            index.functions[linkerSymbolName(F)] = std::move(params);
        }
        // A module may give away the address of a function that another one defines.
        for (const llvm::Function& F : mod)
        {
            if (!F.hasLocalLinkage() && addressIsGivenAway(F))
                index.callbacks.insert(linkerSymbolName(F));
        }
        return index;
    }

    std::vector<ConstParamIssue>
    analyzeConstParams(llvm::Module& mod,
                       const std::function<bool(const llvm::Function&)>& shouldAnalyze,
                       const ConstPointeeParamIndex* otherModules)
    {
        std::vector<ConstParamIssue> out;

        for (llvm::Function& F : mod)
        {
            if (F.isDeclaration())
                continue;
            if (!shouldAnalyze(F))
                continue;
            analyzeConstParamsInFunction(F, out, otherModules);
        }

        return out;
    }
} // namespace ctrace::stack::analysis
