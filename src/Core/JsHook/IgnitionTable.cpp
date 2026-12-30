#include <CloverNT/Core/JsHook/IgnitionTable.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/API/Shim/Shim.hpp>
#endif

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #include <Windows.h>
#elif defined(CloverNT_SYSTEM_LINUX)
    #include <dlfcn.h>
    #include <elf.h>
    #include <link.h>
#elif defined(CloverNT_SYSTEM_MACOS)
    #include <dlfcn.h>
    #include <mach-o/dyld.h>
    #include <mach-o/loader.h>
#endif

namespace CloverNT::Core::JsHook {

namespace {

    using Addr = v8::internal::Address;

    [[nodiscard]] auto MakeIgnitionError(std::string message) -> Error {
        return Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(CommonErrorCode::OperationFailed),
                .message  = std::move(message),
        };
    }

    struct ProbeBytecode {
        std::vector<std::uint8_t> bytes;
        Addr                      fnAddr{0};
        std::vector<std::int64_t> cpSmis;
    };

    [[nodiscard]] auto ExtractProbeBytecode(const V8AbiLayout&            abi,
                                            const v8::Local<v8::Function> fn,
                                            const bool captureCpSmis = false) -> std::optional<ProbeBytecode> {
        const Addr fnAddr = V8AbiLayout::unwrapLocal(fn);
        const Addr sfi    = abi.readJsFunctionSfi(fnAddr);
        const Addr bc     = abi.readSfiBytecodeArray(sfi);
        if (bc == 0) {
            return std::nullopt;
        }
        const std::int32_t  len = abi.readBytecodeLength(bc);
        const std::uint8_t* ptr = abi.readBytecodeBytes(bc);
        if (len <= 0 || len > 131072 || ptr == nullptr) {
            return std::nullopt;
        }
        ProbeBytecode out{};
        out.fnAddr = fnAddr;
        out.bytes.assign(ptr, ptr + len);
        if (captureCpSmis) {
            if (const Addr cp = abi.readBytecodeConstantPool(bc); cp != 0) {
                const std::int32_t cpLen = abi.readConstantPoolLength(cp);
                if (cpLen > 0 && cpLen <= 4096) {
                    out.cpSmis.resize(static_cast<std::size_t>(cpLen), INT64_MIN);
                    for (std::int32_t i = 0; i < cpLen; ++i) {
                        const Addr elem = abi.readConstantPoolElement(cp, i);
                        if (V8AbiLayout::isSmi(elem)) {
                            out.cpSmis[static_cast<std::size_t>(i)] = V8AbiLayout::smiToInt(elem);
                        }
                    }
                }
            }
        }
        return out;
    }

    [[nodiscard]] auto CompileBatchProbes(v8::Isolate*                            isolate,
                                          const v8::Local<v8::Context>            context,
                                          const V8AbiLayout&                      abi,
                                          const std::span<const std::string_view> exprs,
                                          const bool                              captureCpSmis = false)
            -> std::vector<std::optional<ProbeBytecode>> {
        std::vector<std::optional<ProbeBytecode>> results(exprs.size());
        if (exprs.empty()) {
            return results;
        }
        std::string batch = "[\n";
        for (std::size_t i = 0; i < exprs.size(); ++i) {
            if (i > 0) {
                batch += ",\n";
            }
            batch += '(';
            batch += exprs[i];
            batch += ')';
        }
        batch += "\n]";

        v8::Local<v8::String> src;
        if (!v8::String::NewFromUtf8(isolate, batch.data(), v8::NewStringType::kNormal, static_cast<int>(batch.size()))
                     .ToLocal(&src)) {
            return results;
        }
        v8::TryCatch               tc(isolate);
        v8::ScriptCompiler::Source compilerSource(src);
        v8::Local<v8::Script>      script;
        if (!v8::ScriptCompiler::Compile(context, &compilerSource, v8::ScriptCompiler::kEagerCompile)
                     .ToLocal(&script)) {
            return results;
        }
        v8::Local<v8::Value> arrVal;
        if (!script->Run(context).ToLocal(&arrVal) || !arrVal->IsArray()) {
            return results;
        }
        const auto arr = arrVal.As<v8::Array>();
        for (std::size_t i = 0; i < exprs.size(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(context, static_cast<std::uint32_t>(i)).ToLocal(&elem) && elem->IsFunction()) {
                results[i] = ExtractProbeBytecode(abi, elem.As<v8::Function>(), captureCpSmis);
            }
        }
        return results;
    }

    [[nodiscard]] auto CompileProbeFunction(v8::Isolate*                 isolate,
                                            const v8::Local<v8::Context> context,
                                            const V8AbiLayout&           abi,
                                            const std::string_view       fnExpr,
                                            const bool captureCpSmis = false) -> std::optional<ProbeBytecode> {
        const std::string_view single[1] = {fnExpr};
        auto                   batch     = CompileBatchProbes(isolate, context, abi, single, captureCpSmis);
        return batch.empty() ? std::nullopt : std::move(batch[0]);
    }

    struct ReadOnlySection {
        const std::uint8_t* data{nullptr};
        std::size_t         size{0};
    };

    [[nodiscard]] auto GetV8ModuleReadOnlySections() -> std::vector<ReadOnlySection> {
        std::vector<ReadOnlySection> sections;
        const void*                  anchor = nullptr;
#if !defined(CloverNT_HEADLESS_MODE)
        anchor = Shim::Resolve("v8::Isolate::GetCurrent()");
#endif
#if defined(CloverNT_SYSTEM_WINDOWS)
        HMODULE mod = nullptr;
        if (anchor != nullptr) {
            (void) GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      static_cast<LPCWSTR>(anchor),
                                      &mod);
        }
        if (mod == nullptr) {
            for (const wchar_t* name: {L"QQNT.dll", L"libnode.dll", L"node.dll"}) {
                if (HMODULE candidate = GetModuleHandleW(name); candidate != nullptr) {
                    mod = candidate;
                    break;
                }
            }
        }
        if (mod == nullptr) {
            const void* fallback = reinterpret_cast<const void*>(&v8::Isolate::GetCurrent);
            (void) GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      static_cast<LPCWSTR>(fallback),
                                      &mod);
        }
        if (mod == nullptr) {
            return sections;
        }
        const auto* base = reinterpret_cast<const std::uint8_t*>(mod);
        const auto* dos  = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew >= 0x10000) {
            return sections;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) {
            return sections;
        }
        const std::size_t imageSize = nt->OptionalHeader.SizeOfImage;
        const auto*       sec       = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
            if (const DWORD ch = sec->Characteristics;
                (ch & IMAGE_SCN_MEM_READ) != 0 && (ch & IMAGE_SCN_MEM_WRITE) == 0 &&
                (ch & IMAGE_SCN_MEM_EXECUTE) == 0 && sec->VirtualAddress < imageSize) {
                const std::size_t rawSize = sec->Misc.VirtualSize > 0 ? sec->Misc.VirtualSize : sec->SizeOfRawData;
                if (const std::size_t clampedSize = std::min<std::size_t>(rawSize, imageSize - sec->VirtualAddress);
                    clampedSize > 0) {
                    sections.push_back(ReadOnlySection{
                            .data = base + sec->VirtualAddress,
                            .size = clampedSize,
                    });
                }
            }
        }
#elif defined(CloverNT_SYSTEM_LINUX)
        if (anchor == nullptr) {
            anchor = reinterpret_cast<const void*>(&v8::Isolate::GetCurrent);
        }
        Dl_info info{};
        if (dladdr(anchor, &info) != 0 && info.dli_fbase != nullptr) {
            const auto* base = static_cast<const std::uint8_t*>(info.dli_fbase);
            const auto* ehdr = reinterpret_cast<const ElfW(Ehdr)*>(base);
            const auto* phdr = reinterpret_cast<const ElfW(Phdr)*>(base + ehdr->e_phoff);
            for (ElfW(Half) i = 0; i < ehdr->e_phnum; ++i) {
                if (phdr[i].p_type == PT_LOAD && (phdr[i].p_flags & PF_R) != 0 && (phdr[i].p_flags & PF_W) == 0 &&
                    (phdr[i].p_flags & PF_X) == 0 && phdr[i].p_memsz > 0) {
                    sections.push_back(ReadOnlySection{
                            .data = base + phdr[i].p_vaddr,
                            .size = phdr[i].p_memsz,
                    });
                }
            }
        }
#elif defined(CloverNT_SYSTEM_MACOS)
        if (anchor == nullptr) {
            anchor = reinterpret_cast<const void*>(&v8::Isolate::GetCurrent);
        }
        Dl_info info{};
        if (dladdr(anchor, &info) != 0 && info.dli_fbase != nullptr) {
            const auto*    mh         = static_cast<const mach_header_64*>(info.dli_fbase);
            const auto*    cmd        = reinterpret_cast<const load_command*>(mh + 1);
            std::uintptr_t textVmAddr = 0;
            for (uint32_t i = 0; i < mh->ncmds; ++i) {
                if (cmd->cmd == LC_SEGMENT_64) {
                    const auto* seg = reinterpret_cast<const segment_command_64*>(cmd);
                    if (std::strncmp(seg->segname, "__TEXT", 16) == 0) {
                        textVmAddr = seg->vmaddr;
                        break;
                    }
                }
                cmd = reinterpret_cast<const load_command*>(reinterpret_cast<const std::uint8_t*>(cmd) + cmd->cmdsize);
            }
            const std::intptr_t aslrSlide = static_cast<std::intptr_t>(reinterpret_cast<std::uintptr_t>(mh)) -
                                            static_cast<std::intptr_t>(textVmAddr);
            cmd                           = reinterpret_cast<const load_command*>(mh + 1);
            for (uint32_t i = 0; i < mh->ncmds; ++i) {
                if (cmd->cmd == LC_SEGMENT_64) {
                    const auto* seg = reinterpret_cast<const segment_command_64*>(cmd);
                    const auto* sec = reinterpret_cast<const section_64*>(seg + 1);
                    for (uint32_t s = 0; s < seg->nsects; ++s) {
                        if (std::strncmp(sec[s].sectname, "__const", 16) == 0 && sec[s].size > 0) {
                            sections.push_back(ReadOnlySection{
                                    .data = reinterpret_cast<const std::uint8_t*>(
                                            static_cast<std::uintptr_t>(sec[s].addr + aslrSlide)),
                                    .size = static_cast<std::size_t>(sec[s].size),
                            });
                        }
                    }
                }
                cmd = reinterpret_cast<const load_command*>(reinterpret_cast<const std::uint8_t*>(cmd) + cmd->cmdsize);
            }
        }
#endif
        return sections;
    }

    [[nodiscard]] auto ComputeSizeForScale(const std::array<OperandKind, 5>& kinds,
                                           const std::uint8_t                count,
                                           const OperandScale                scale) noexcept -> std::uint8_t {
        std::uint8_t sz = 1;
        for (std::uint8_t i = 0; i < count; ++i) {
            sz = static_cast<std::uint8_t>(sz + IgnitionTable::operandByteSize(kinds[i], scale));
        }
        return sz;
    }

    [[nodiscard]] bool
    IsValidIgnitionSizeTriplet(const std::uint8_t s1, const std::uint8_t s2, const std::uint8_t s4) noexcept {
        if (s1 < 1 || s1 > 12 || s2 < s1 || s4 < s2) {
            return false;
        }
        const int k = static_cast<int>(s2) - static_cast<int>(s1);
        if (k < 0 || k > 5) {
            return false;
        }
        if (static_cast<int>(s4) - static_cast<int>(s2) != 2 * k) {
            return false;
        }
        const int unscalable = static_cast<int>(s1) - 1 - k;
        return unscalable >= 0 && unscalable <= 3;
    }

} // namespace

bool DecodedInstruction::isConstantJump() const noexcept {
    switch (semantic) {
    case SemanticOpcode::JumpConstant:
    case SemanticOpcode::JumpIfTrueConstant:
    case SemanticOpcode::JumpIfFalseConstant:
    case SemanticOpcode::JumpIfToBooleanTrueConstant:
    case SemanticOpcode::JumpIfToBooleanFalseConstant:
    case SemanticOpcode::JumpIfNullConstant:
    case SemanticOpcode::JumpIfNotNullConstant:
    case SemanticOpcode::JumpIfUndefinedConstant:
    case SemanticOpcode::JumpIfNotUndefinedConstant:
    case SemanticOpcode::JumpIfUndefinedOrNullConstant:
    case SemanticOpcode::JumpIfJSReceiverConstant:
        return true;
    default:
        return false;
    }
}

bool DecodedInstruction::isTerminator() const noexcept {
    return semantic == SemanticOpcode::Return || semantic == SemanticOpcode::Throw ||
           semantic == SemanticOpcode::ReThrow;
}

auto IgnitionTable::operandByteSize(const OperandKind kind, const OperandScale scale) noexcept -> std::uint8_t {
    switch (kind) {
    case OperandKind::None:
        return 0;
    case OperandKind::Flag8:
    case OperandKind::IntrinsicId:
        return 1;
    case OperandKind::Flag16:
    case OperandKind::RuntimeId:
        return 2;
    default:
        return static_cast<std::uint8_t>(scale);
    }
}

bool IgnitionTable::isScalableOperand(const OperandKind kind) noexcept {
    switch (kind) {
    case OperandKind::None:
    case OperandKind::Flag8:
    case OperandKind::Flag16:
    case OperandKind::IntrinsicId:
    case OperandKind::RuntimeId:
        return false;
    default:
        return true;
    }
}

bool IgnitionTable::isSignedOperand(const OperandKind kind) noexcept {
    switch (kind) {
    case OperandKind::Imm:
    case OperandKind::Reg:
    case OperandKind::RegList:
    case OperandKind::RegPair:
    case OperandKind::RegOut:
    case OperandKind::RegOutList:
    case OperandKind::RegOutPair:
    case OperandKind::RegOutTriple:
    case OperandKind::RegInOut:
        return true;
    default:
        return false;
    }
}

auto IgnitionTable::semanticName(const SemanticOpcode sem) noexcept -> std::string_view {
    switch (sem) {
    case SemanticOpcode::Wide:
        return "Wide";
    case SemanticOpcode::ExtraWide:
        return "ExtraWide";
    case SemanticOpcode::Nop:
        return "Nop";
    case SemanticOpcode::Illegal:
        return "Illegal";
    case SemanticOpcode::Debugger:
        return "Debugger";
    case SemanticOpcode::Return:
        return "Return";
    case SemanticOpcode::Throw:
        return "Throw";
    case SemanticOpcode::ReThrow:
        return "ReThrow";
    case SemanticOpcode::LdaZero:
        return "LdaZero";
    case SemanticOpcode::LdaSmi:
        return "LdaSmi";
    case SemanticOpcode::LdaUndefined:
        return "LdaUndefined";
    case SemanticOpcode::LdaNull:
        return "LdaNull";
    case SemanticOpcode::LdaTheHole:
        return "LdaTheHole";
    case SemanticOpcode::LdaTrue:
        return "LdaTrue";
    case SemanticOpcode::LdaFalse:
        return "LdaFalse";
    case SemanticOpcode::LdaConstant:
        return "LdaConstant";
    case SemanticOpcode::Ldar:
        return "Ldar";
    case SemanticOpcode::Star:
        return "Star";
    case SemanticOpcode::Star0:
        return "Star0";
    case SemanticOpcode::Star1:
        return "Star1";
    case SemanticOpcode::Star2:
        return "Star2";
    case SemanticOpcode::Star3:
        return "Star3";
    case SemanticOpcode::Star4:
        return "Star4";
    case SemanticOpcode::Star5:
        return "Star5";
    case SemanticOpcode::Star6:
        return "Star6";
    case SemanticOpcode::Star7:
        return "Star7";
    case SemanticOpcode::Star8:
        return "Star8";
    case SemanticOpcode::Star9:
        return "Star9";
    case SemanticOpcode::Star10:
        return "Star10";
    case SemanticOpcode::Star11:
        return "Star11";
    case SemanticOpcode::Star12:
        return "Star12";
    case SemanticOpcode::Star13:
        return "Star13";
    case SemanticOpcode::Star14:
        return "Star14";
    case SemanticOpcode::Star15:
        return "Star15";
    case SemanticOpcode::Mov:
        return "Mov";
    case SemanticOpcode::GetNamedProperty:
        return "GetNamedProperty";
    case SemanticOpcode::GetNamedPropertyFromSuper:
        return "GetNamedPropertyFromSuper";
    case SemanticOpcode::GetKeyedProperty:
        return "GetKeyedProperty";
    case SemanticOpcode::SetNamedProperty:
        return "SetNamedProperty";
    case SemanticOpcode::DefineNamedOwnProperty:
        return "DefineNamedOwnProperty";
    case SemanticOpcode::SetKeyedProperty:
        return "SetKeyedProperty";
    case SemanticOpcode::DefineKeyedOwnProperty:
        return "DefineKeyedOwnProperty";
    case SemanticOpcode::DefineKeyedOwnPropertyInLiteral:
        return "DefineKeyedOwnPropertyInLiteral";
    case SemanticOpcode::DeletePropertyStrict:
        return "DeletePropertyStrict";
    case SemanticOpcode::DeletePropertySloppy:
        return "DeletePropertySloppy";
    case SemanticOpcode::LdaGlobal:
        return "LdaGlobal";
    case SemanticOpcode::LdaGlobalInsideTypeof:
        return "LdaGlobalInsideTypeof";
    case SemanticOpcode::StaGlobal:
        return "StaGlobal";
    case SemanticOpcode::LdaCurrentContextSlot:
        return "LdaCurrentContextSlot";
    case SemanticOpcode::LdaImmutableCurrentContextSlot:
        return "LdaImmutableCurrentContextSlot";
    case SemanticOpcode::LdaContextSlot:
        return "LdaContextSlot";
    case SemanticOpcode::LdaImmutableContextSlot:
        return "LdaImmutableContextSlot";
    case SemanticOpcode::StaCurrentContextSlot:
        return "StaCurrentContextSlot";
    case SemanticOpcode::StaContextSlot:
        return "StaContextSlot";
    case SemanticOpcode::CreateFunctionContext:
        return "CreateFunctionContext";
    case SemanticOpcode::CreateBlockContext:
        return "CreateBlockContext";
    case SemanticOpcode::CreateCatchContext:
        return "CreateCatchContext";
    case SemanticOpcode::PushContext:
        return "PushContext";
    case SemanticOpcode::PopContext:
        return "PopContext";
    case SemanticOpcode::CreateClosure:
        return "CreateClosure";
    case SemanticOpcode::CreateObjectLiteral:
        return "CreateObjectLiteral";
    case SemanticOpcode::CreateEmptyObjectLiteral:
        return "CreateEmptyObjectLiteral";
    case SemanticOpcode::CreateArrayLiteral:
        return "CreateArrayLiteral";
    case SemanticOpcode::CreateEmptyArrayLiteral:
        return "CreateEmptyArrayLiteral";
    case SemanticOpcode::CreateRegExpLiteral:
        return "CreateRegExpLiteral";
    case SemanticOpcode::CloneObject:
        return "CloneObject";
    case SemanticOpcode::CreateUnmappedArguments:
        return "CreateUnmappedArguments";
    case SemanticOpcode::CreateMappedArguments:
        return "CreateMappedArguments";
    case SemanticOpcode::CreateRestParameter:
        return "CreateRestParameter";
    case SemanticOpcode::CallAnyReceiver:
        return "CallAnyReceiver";
    case SemanticOpcode::CallProperty:
        return "CallProperty";
    case SemanticOpcode::CallProperty0:
        return "CallProperty0";
    case SemanticOpcode::CallProperty1:
        return "CallProperty1";
    case SemanticOpcode::CallProperty2:
        return "CallProperty2";
    case SemanticOpcode::CallUndefinedReceiver:
        return "CallUndefinedReceiver";
    case SemanticOpcode::CallUndefinedReceiver0:
        return "CallUndefinedReceiver0";
    case SemanticOpcode::CallUndefinedReceiver1:
        return "CallUndefinedReceiver1";
    case SemanticOpcode::CallUndefinedReceiver2:
        return "CallUndefinedReceiver2";
    case SemanticOpcode::CallWithSpread:
        return "CallWithSpread";
    case SemanticOpcode::CallRuntime:
        return "CallRuntime";
    case SemanticOpcode::CallJSRuntime:
        return "CallJSRuntime";
    case SemanticOpcode::Construct:
        return "Construct";
    case SemanticOpcode::ConstructWithSpread:
        return "ConstructWithSpread";
    case SemanticOpcode::Jump:
        return "Jump";
    case SemanticOpcode::JumpConstant:
        return "JumpConstant";
    case SemanticOpcode::JumpLoop:
        return "JumpLoop";
    case SemanticOpcode::JumpIfTrue:
        return "JumpIfTrue";
    case SemanticOpcode::JumpIfTrueConstant:
        return "JumpIfTrueConstant";
    case SemanticOpcode::JumpIfFalse:
        return "JumpIfFalse";
    case SemanticOpcode::JumpIfFalseConstant:
        return "JumpIfFalseConstant";
    case SemanticOpcode::JumpIfToBooleanTrue:
        return "JumpIfToBooleanTrue";
    case SemanticOpcode::JumpIfToBooleanTrueConstant:
        return "JumpIfToBooleanTrueConstant";
    case SemanticOpcode::JumpIfToBooleanFalse:
        return "JumpIfToBooleanFalse";
    case SemanticOpcode::JumpIfToBooleanFalseConstant:
        return "JumpIfToBooleanFalseConstant";
    case SemanticOpcode::JumpIfNull:
        return "JumpIfNull";
    case SemanticOpcode::JumpIfNullConstant:
        return "JumpIfNullConstant";
    case SemanticOpcode::JumpIfNotNull:
        return "JumpIfNotNull";
    case SemanticOpcode::JumpIfNotNullConstant:
        return "JumpIfNotNullConstant";
    case SemanticOpcode::JumpIfUndefined:
        return "JumpIfUndefined";
    case SemanticOpcode::JumpIfUndefinedConstant:
        return "JumpIfUndefinedConstant";
    case SemanticOpcode::JumpIfNotUndefined:
        return "JumpIfNotUndefined";
    case SemanticOpcode::JumpIfNotUndefinedConstant:
        return "JumpIfNotUndefinedConstant";
    case SemanticOpcode::JumpIfUndefinedOrNull:
        return "JumpIfUndefinedOrNull";
    case SemanticOpcode::JumpIfUndefinedOrNullConstant:
        return "JumpIfUndefinedOrNullConstant";
    case SemanticOpcode::JumpIfJSReceiver:
        return "JumpIfJSReceiver";
    case SemanticOpcode::JumpIfJSReceiverConstant:
        return "JumpIfJSReceiverConstant";
    case SemanticOpcode::JumpIfForInDone:
        return "JumpIfForInDone";
    case SemanticOpcode::SwitchOnSmiNoFeedback:
        return "SwitchOnSmiNoFeedback";
    case SemanticOpcode::Add:
        return "Add";
    case SemanticOpcode::Sub:
        return "Sub";
    case SemanticOpcode::Mul:
        return "Mul";
    case SemanticOpcode::Div:
        return "Div";
    case SemanticOpcode::Mod:
        return "Mod";
    case SemanticOpcode::Exp:
        return "Exp";
    case SemanticOpcode::BitwiseOr:
        return "BitwiseOr";
    case SemanticOpcode::BitwiseXor:
        return "BitwiseXor";
    case SemanticOpcode::BitwiseAnd:
        return "BitwiseAnd";
    case SemanticOpcode::ShiftLeft:
        return "ShiftLeft";
    case SemanticOpcode::ShiftRight:
        return "ShiftRight";
    case SemanticOpcode::ShiftRightLogical:
        return "ShiftRightLogical";
    case SemanticOpcode::AddSmi:
        return "AddSmi";
    case SemanticOpcode::SubSmi:
        return "SubSmi";
    case SemanticOpcode::MulSmi:
        return "MulSmi";
    case SemanticOpcode::DivSmi:
        return "DivSmi";
    case SemanticOpcode::ModSmi:
        return "ModSmi";
    case SemanticOpcode::BitwiseOrSmi:
        return "BitwiseOrSmi";
    case SemanticOpcode::BitwiseXorSmi:
        return "BitwiseXorSmi";
    case SemanticOpcode::BitwiseAndSmi:
        return "BitwiseAndSmi";
    case SemanticOpcode::ShiftLeftSmi:
        return "ShiftLeftSmi";
    case SemanticOpcode::ShiftRightSmi:
        return "ShiftRightSmi";
    case SemanticOpcode::ShiftRightLogicalSmi:
        return "ShiftRightLogicalSmi";
    case SemanticOpcode::Inc:
        return "Inc";
    case SemanticOpcode::Dec:
        return "Dec";
    case SemanticOpcode::Negate:
        return "Negate";
    case SemanticOpcode::BitwiseNot:
        return "BitwiseNot";
    case SemanticOpcode::ToBooleanLogicalNot:
        return "ToBooleanLogicalNot";
    case SemanticOpcode::LogicalNot:
        return "LogicalNot";
    case SemanticOpcode::TypeOf:
        return "TypeOf";
    case SemanticOpcode::TestEqual:
        return "TestEqual";
    case SemanticOpcode::TestEqualStrict:
        return "TestEqualStrict";
    case SemanticOpcode::TestLessThan:
        return "TestLessThan";
    case SemanticOpcode::TestGreaterThan:
        return "TestGreaterThan";
    case SemanticOpcode::TestLessThanOrEqual:
        return "TestLessThanOrEqual";
    case SemanticOpcode::TestGreaterThanOrEqual:
        return "TestGreaterThanOrEqual";
    case SemanticOpcode::TestReferenceEqual:
        return "TestReferenceEqual";
    case SemanticOpcode::TestInstanceOf:
        return "TestInstanceOf";
    case SemanticOpcode::TestIn:
        return "TestIn";
    case SemanticOpcode::TestNull:
        return "TestNull";
    case SemanticOpcode::TestUndefined:
        return "TestUndefined";
    case SemanticOpcode::TestTypeOf:
        return "TestTypeOf";
    case SemanticOpcode::AsyncFunctionEnter:
        return "AsyncFunctionEnter";
    case SemanticOpcode::AsyncFunctionAwait:
        return "AsyncFunctionAwait";
    case SemanticOpcode::AsyncFunctionResolve:
        return "AsyncFunctionResolve";
    case SemanticOpcode::AsyncFunctionReject:
        return "AsyncFunctionReject";
    case SemanticOpcode::CreateGeneratorObject:
        return "CreateGeneratorObject";
    case SemanticOpcode::SuspendGenerator:
        return "SuspendGenerator";
    case SemanticOpcode::ResumeGenerator:
        return "ResumeGenerator";
    case SemanticOpcode::SwitchOnGeneratorState:
        return "SwitchOnGeneratorState";
    case SemanticOpcode::ForInEnumerate:
        return "ForInEnumerate";
    case SemanticOpcode::ForInPrepare:
        return "ForInPrepare";
    case SemanticOpcode::ForInNext:
        return "ForInNext";
    case SemanticOpcode::ForInStep:
        return "ForInStep";
    default:
        return "Unknown";
    }
}

auto IgnitionTable::opcodeByte(const SemanticOpcode sem) const noexcept -> std::optional<std::uint8_t> {
    const auto idx = static_cast<std::size_t>(sem);
    if (idx >= mBySemantic.size() || mBySemantic[idx] < 0) {
        return std::nullopt;
    }
    return static_cast<std::uint8_t>(mBySemantic[idx]);
}

auto IgnitionTable::describe(const std::uint8_t rawOpcode) const noexcept -> const OpcodeDescriptor& {
    return mByRaw[rawOpcode];
}

auto IgnitionTable::invertBranch(const SemanticOpcode sem) const noexcept -> std::optional<SemanticOpcode> {
    auto has = [&](SemanticOpcode s) -> std::optional<SemanticOpcode> {
        return opcodeByte(s).has_value() ? std::optional{s} : std::nullopt;
    };
    switch (sem) {
    case SemanticOpcode::JumpIfTrue:
        return has(SemanticOpcode::JumpIfFalse);
    case SemanticOpcode::JumpIfFalse:
        return has(SemanticOpcode::JumpIfTrue);
    case SemanticOpcode::JumpIfTrueConstant:
        return has(SemanticOpcode::JumpIfFalseConstant);
    case SemanticOpcode::JumpIfFalseConstant:
        return has(SemanticOpcode::JumpIfTrueConstant);
    case SemanticOpcode::JumpIfToBooleanTrue:
        return has(SemanticOpcode::JumpIfToBooleanFalse);
    case SemanticOpcode::JumpIfToBooleanFalse:
        return has(SemanticOpcode::JumpIfToBooleanTrue);
    case SemanticOpcode::JumpIfToBooleanTrueConstant:
        return has(SemanticOpcode::JumpIfToBooleanFalseConstant);
    case SemanticOpcode::JumpIfToBooleanFalseConstant:
        return has(SemanticOpcode::JumpIfToBooleanTrueConstant);
    case SemanticOpcode::JumpIfNull:
        return has(SemanticOpcode::JumpIfNotNull);
    case SemanticOpcode::JumpIfNotNull:
        return has(SemanticOpcode::JumpIfNull);
    case SemanticOpcode::JumpIfNullConstant:
        return has(SemanticOpcode::JumpIfNotNullConstant);
    case SemanticOpcode::JumpIfNotNullConstant:
        return has(SemanticOpcode::JumpIfNullConstant);
    case SemanticOpcode::JumpIfUndefined:
        return has(SemanticOpcode::JumpIfNotUndefined);
    case SemanticOpcode::JumpIfNotUndefined:
        return has(SemanticOpcode::JumpIfUndefined);
    case SemanticOpcode::JumpIfUndefinedConstant:
        return has(SemanticOpcode::JumpIfNotUndefinedConstant);
    case SemanticOpcode::JumpIfNotUndefinedConstant:
        return has(SemanticOpcode::JumpIfUndefinedConstant);
    default:
        return std::nullopt;
    }
}

auto IgnitionTable::decodeOne(const std::uint8_t* bytes,
                              const std::uint32_t totalLen,
                              const std::uint32_t offset) const noexcept -> std::optional<DecodedInstruction> {
    if (bytes == nullptr || offset >= totalLen) {
        return std::nullopt;
    }

    std::uint32_t cur   = offset;
    OperandScale  scale = OperandScale::Single;

    if (bytes[cur] == mWidePrefix) {
        scale = OperandScale::Double;
        ++cur;
    } else if (bytes[cur] == mExtraWidePrefix) {
        scale = OperandScale::Quadruple;
        ++cur;
    }
    if (cur >= totalLen) {
        return std::nullopt;
    }

    const std::uint8_t rawOp = bytes[cur++];
    const auto&        desc  = mByRaw[rawOp];
    if (!desc.known) {
        return std::nullopt;
    }

    const int           scaleIdx    = scale == OperandScale::Single ? 0 : (scale == OperandScale::Double ? 1 : 2);
    const std::uint32_t prefixBytes = cur - offset - 1;
    const std::uint32_t bodyBytes   = desc.sizeByScale[scaleIdx];
    if (bodyBytes == 0 || offset + prefixBytes + bodyBytes > totalLen) {
        return std::nullopt;
    }

    DecodedInstruction insn{};
    insn.offset       = offset;
    insn.byteLength   = prefixBytes + bodyBytes;
    insn.scale        = scale;
    insn.rawOpcode    = rawOp;
    insn.semantic     = desc.semantic;
    insn.operandCount = desc.operandCount;
    insn.operandKinds = desc.operandKinds;

    std::uint32_t opPos = cur;
    for (std::uint8_t i = 0; i < desc.operandCount; ++i) {
        const auto kind = desc.operandKinds[i];
        const auto sz   = operandByteSize(kind, scale);
        if (opPos + sz > offset + insn.byteLength) {
            break;
        }
        std::int64_t val = 0;
        if (isSignedOperand(kind)) {
            if (sz == 1) {
                val = static_cast<std::int8_t>(bytes[opPos]);
            } else if (sz == 2) {
                std::int16_t v = 0;
                std::memcpy(&v, bytes + opPos, 2);
                val = v;
            } else if (sz == 4) {
                std::int32_t v = 0;
                std::memcpy(&v, bytes + opPos, 4);
                val = v;
            }
        } else {
            if (sz == 1) {
                val = bytes[opPos];
            } else if (sz == 2) {
                std::uint16_t v = 0;
                std::memcpy(&v, bytes + opPos, 2);
                val = v;
            } else if (sz == 4) {
                std::uint32_t v = 0;
                std::memcpy(&v, bytes + opPos, 4);
                val = v;
            }
        }
        insn.operands[i] = val;
        opPos += sz;
    }

    return insn;
}

auto IgnitionTable::decodeAll(const std::uint8_t* bytes, const std::uint32_t totalLen) const
        -> Expected<std::vector<DecodedInstruction>> {
    std::vector<DecodedInstruction> out;
    if (bytes == nullptr || totalLen == 0) {
        return out;
    }
    out.reserve(totalLen / 2);
    std::uint32_t off = 0;
    while (off < totalLen) {
        auto insn = decodeOne(bytes, totalLen, off);
        if (!insn) {
            return Unexpected(MakeIgnitionError(
                    std::format("IgnitionTable::decodeAll: unknown or truncated bytecode 0x{:02x} at offset {}/{}",
                                bytes[off],
                                off,
                                totalLen)));
        }
        off += insn->byteLength;
        out.push_back(*insn);
    }
    return out;
}

bool IgnitionTable::encodeOne(const SemanticOpcode       sem,
                              const OperandScale         scale,
                              const std::int64_t*        operands,
                              const std::uint8_t         operandCount,
                              std::vector<std::uint8_t>& out) const {
    const auto opOpt = opcodeByte(sem);
    if (!opOpt) {
        return false;
    }
    const auto& desc = mByRaw[*opOpt];
    if (!desc.known || operandCount != desc.operandCount) {
        return false;
    }
    if (scale == OperandScale::Double) {
        out.push_back(mWidePrefix);
    } else if (scale == OperandScale::Quadruple) {
        out.push_back(mExtraWidePrefix);
    }
    out.push_back(*opOpt);
    for (std::uint8_t i = 0; i < operandCount; ++i) {
        const auto kind = desc.operandKinds[i];
        const auto sz   = operandByteSize(kind, scale);
        const auto val  = operands[i];
        if (sz == 1) {
            out.push_back(static_cast<std::uint8_t>(val & 0xFF));
        } else if (sz == 2) {
            const auto u16 = static_cast<std::uint16_t>(val & 0xFFFF);
            out.push_back(static_cast<std::uint8_t>(u16 & 0xFF));
            out.push_back(static_cast<std::uint8_t>((u16 >> 8) & 0xFF));
        } else if (sz == 4) {
            const auto u32 = static_cast<std::uint32_t>(val & 0xFFFFFFFFULL);
            out.push_back(static_cast<std::uint8_t>(u32 & 0xFF));
            out.push_back(static_cast<std::uint8_t>((u32 >> 8) & 0xFF));
            out.push_back(static_cast<std::uint8_t>((u32 >> 16) & 0xFF));
            out.push_back(static_cast<std::uint8_t>((u32 >> 24) & 0xFF));
        }
    }
    return true;
}

auto IgnitionTable::minScaleFor(const SemanticOpcode sem,
                                const std::int64_t*  operands,
                                const std::uint8_t   operandCount) const noexcept -> std::optional<OperandScale> {
    const auto opOpt = opcodeByte(sem);
    if (!opOpt) {
        return std::nullopt;
    }
    const auto& desc = mByRaw[*opOpt];
    if (!desc.known || operandCount != desc.operandCount) {
        return std::nullopt;
    }
    auto scale = OperandScale::Single;
    for (std::uint8_t i = 0; i < operandCount; ++i) {
        const auto kind = desc.operandKinds[i];
        if (!isScalableOperand(kind)) {
            continue;
        }
        const auto v = operands[i];
        if (isSignedOperand(kind)) {
            if (v < -32768 || v > 32767) {
                scale = OperandScale::Quadruple;
            } else if ((v < -128 || v > 127) && scale == OperandScale::Single) {
                scale = OperandScale::Double;
            }
        } else {
            if (v < 0) {
                return std::nullopt;
            }
            if (v > 65535) {
                scale = OperandScale::Quadruple;
            } else if (v > 255 && scale == OperandScale::Single) {
                scale = OperandScale::Double;
            }
        }
    }
    return scale;
}

bool IgnitionTable::encodeAutoScale(const SemanticOpcode       sem,
                                    const std::int64_t*        operands,
                                    const std::uint8_t         operandCount,
                                    std::vector<std::uint8_t>& out) const {
    const auto sc = minScaleFor(sem, operands, operandCount);
    if (!sc) {
        return false;
    }
    return encodeOne(sem, *sc, operands, operandCount, out);
}

auto IgnitionTable::calibrate(v8::Isolate* isolate, const v8::Local<v8::Context> context, const V8AbiLayout& abi)
        -> Expected<IgnitionTable> {
    if (isolate == nullptr || context.IsEmpty() || !abi.valid) {
        return Unexpected(MakeIgnitionError("IgnitionTable::calibrate: invalid isolate/context/abi"));
    }

    const v8::HandleScope    handleScope(isolate);
    const v8::Context::Scope contextScope(context);

    IgnitionTable tbl{};
    tbl.mBySemantic.fill(-1);

    auto registerOp = [&](const std::uint8_t raw, SemanticOpcode sem, const std::initializer_list<OperandKind> ops) {
        OpcodeDescriptor d{};
        d.known        = true;
        d.rawOpcode    = raw;
        d.semantic     = sem;
        d.operandCount = static_cast<std::uint8_t>(ops.size());
        std::uint8_t i = 0;
        for (const auto k: ops) {
            if (i < d.operandKinds.size()) {
                d.operandKinds[i++] = k;
            }
        }
        d.sizeByScale[0] = ComputeSizeForScale(d.operandKinds, d.operandCount, OperandScale::Single);
        d.sizeByScale[1] = ComputeSizeForScale(d.operandKinds, d.operandCount, OperandScale::Double);
        d.sizeByScale[2] = ComputeSizeForScale(d.operandKinds, d.operandCount, OperandScale::Quadruple);
        tbl.mByRaw[raw]  = d;
        tbl.mBySemantic[static_cast<std::size_t>(sem)] = static_cast<std::int16_t>(raw);
    };

    std::string starsSrc = "function(c){ ";
    for (int i = 0; i < 18; ++i) {
        starsSrc += std::format("let v{}={};", i, i % 2 == 0 ? "true" : "false");
    }
    starsSrc += "return c ? v17 : v0; }";

    enum ProbeIdx : std::size_t {
        P_Undef,
        P_Zero,
        P_True,
        P_False,
        P_Null,
        P_Smi,
        P_Const,
        P_This,
        P_Self,
        P_Loc,
        P_Stars,
        P_ExtraWide,
        P_WideSmi,
        P_GetNamed,
        P_LdaGlobal,
        P_LdaGlobalTypeof,
        P_SetNamed,
        P_DefOwn,
        P_GetKeyed,
        P_SetKeyed,
        P_StaGlobal,
        P_ArgsUnmapped,
        P_ArgsMapped,
        P_Rest,
        P_EmptyObj,
        P_EmptyArr,
        P_ObjLit,
        P_ArrLit,
        P_RegExp,
        P_Closure,
        P_CallUndef0,
        P_CallUndef1,
        P_CallUndef2,
        P_CallUndefN,
        P_CallProp0,
        P_CallProp1,
        P_CallProp2,
        P_CallPropN,
        P_Construct,
        P_CallSpread,
        P_Add,
        P_Sub,
        P_Mul,
        P_Div,
        P_Mod,
        P_Exp,
        P_BitOr,
        P_BitXor,
        P_BitAnd,
        P_Shl,
        P_Sar,
        P_Shr,
        P_Eq,
        P_EqStrict,
        P_Lt,
        P_Gt,
        P_Le,
        P_Ge,
        P_InstanceOf,
        P_In,
        P_AddSmi,
        P_SubSmi,
        P_MulSmi,
        P_DivSmi,
        P_ModSmi,
        P_BitOrSmi,
        P_BitXorSmi,
        P_BitAndSmi,
        P_ShlSmi,
        P_SarSmi,
        P_ShrSmi,
        P_Negate,
        P_BitNot,
        P_Not,
        P_TestNull,
        P_TestUndef,
        P_Throw,
        P_JmpToBoolF,
        P_JmpToBoolT,
        P_JmpF,
        P_JmpT,
        P_JmpNotNull,
        P_JmpNull,
        P_JmpNotUndef,
        P_JmpUndef,
        P_Jump,
        P_JumpLoop,
        P_Switch,
        P_Debugger,
        P_Inc,
        P_Dec,
        P_CtxRead,
        P_CtxReadConst,
        P_CtxWrite,
        P_CallJSRuntime,
        P_Async,
        P_Count,
    };

    const std::array<std::string_view, P_Count> probeExprs = {{
            "function(){}",
            "function(){ return 0; }",
            "function(){ return true; }",
            "function(){ return false; }",
            "function(){ return null; }",
            "function(){ return 42; }",
            "function(){ return '__cl_c__'; }",
            "function(){ 'use strict'; return this; }",
            "function __s__(){ return __s__; }",
            "function(c){ let x = true; if (c) return x; return false; }",
            starsSrc,
            "function(){ return 100000; }",
            "function(){ return 1000; }",
            "function(a){ return a.foo; }",
            "function(){ return __cl_glob__; }",
            "function(){ return typeof __cl_glob__; }",
            "function(a,b){ 'use strict'; a.foo = b; }",
            "function(a){ return { k: a }; }",
            "function(a,b){ return a[b]; }",
            "function(a,b,c){ 'use strict'; a[b] = c; }",
            "function(a){ 'use strict'; __cl_g__ = a; }",
            "function(){ 'use strict'; return arguments; }",
            "function(){ return arguments; }",
            "function(...r){ return r; }",
            "function(){ return {}; }",
            "function(){ return []; }",
            "function(){ return { a: 1, b: 2 }; }",
            "function(){ return [1, 2, 3]; }",
            "function(){ return /abc/g; }",
            "function(){ return () => 1; }",
            "function(f){ return f(); }",
            "function(f,a){ return f(a); }",
            "function(f,a,b){ return f(a,b); }",
            "function(f,a,b,c){ return f(a,b,c); }",
            "function(o){ return o.m(); }",
            "function(o,a){ return o.m(a); }",
            "function(o,a,b){ return o.m(a,b); }",
            "function(o,a,b,c){ return o.m(a,b,c); }",
            "function(C,a){ return new C(a); }",
            "function(f,a){ return f(...a); }",
            "function(a,b){ return a + b; }",
            "function(a,b){ return a - b; }",
            "function(a,b){ return a * b; }",
            "function(a,b){ return a / b; }",
            "function(a,b){ return a % b; }",
            "function(a,b){ return a ** b; }",
            "function(a,b){ return a | b; }",
            "function(a,b){ return a ^ b; }",
            "function(a,b){ return a & b; }",
            "function(a,b){ return a << b; }",
            "function(a,b){ return a >> b; }",
            "function(a,b){ return a >>> b; }",
            "function(a,b){ return a == b; }",
            "function(a,b){ return a === b; }",
            "function(a,b){ return a < b; }",
            "function(a,b){ return a > b; }",
            "function(a,b){ return a <= b; }",
            "function(a,b){ return a >= b; }",
            "function(a,b){ return a instanceof b; }",
            "function(a,b){ return a in b; }",
            "function(a){ return a + 3; }",
            "function(a){ return a - 3; }",
            "function(a){ return a * 3; }",
            "function(a){ return a / 3; }",
            "function(a){ return a % 3; }",
            "function(a){ return a | 3; }",
            "function(a){ return a ^ 3; }",
            "function(a){ return a & 3; }",
            "function(a){ return a << 3; }",
            "function(a){ return a >> 3; }",
            "function(a){ return a >>> 3; }",
            "function(a){ return -a; }",
            "function(a){ return ~a; }",
            "function(a){ return !a; }",
            "function(a){ return a === null; }",
            "function(a){ return a === undefined; }",
            "function(a){ throw a; }",
            "function(a){ if (a) return 1; return 2; }",
            "function(a){ if (!a) return 1; return 2; }",
            "function(a,b){ if (a === b) return 1; return 2; }",
            "function(a,b){ if (!(a === b)) return 1; return 2; }",
            "function(a){ if (a === null) return 1; return 2; }",
            "function(a){ if (a !== null) return 1; return 2; }",
            "function(a){ if (a === undefined) return 1; return 2; }",
            "function(a){ if (a !== undefined) return 1; return 2; }",
            "function(a){ let r = 0; if (a) { r = 1; } else { r = 2; } return r; }",
            "function(a){ while (a) { a = a - 1; } return a; }",
            "function(a){ switch(a){ case 0: return 1; case 1: return 2; case 2: return 3; } }",
            "function(){ debugger; }",
            "function(a){ a++; return a; }",
            "function(a){ a--; return a; }",
            "(function(){ let x = 1; return function(){ return x; }; })()",
            "(function(){ const x = 1; return function(){ return x; }; })()",
            "(function(){ let x = 1; return function(v){ x = v; return x; }; })()",
            "function(f, a){ return f(...a, 0); }",
            "async function(x){ return await x; }",
    }};

    const auto probes = CompileBatchProbes(isolate, context, abi, probeExprs, false);

    const auto& pUndef = probes[P_Undef];
    const auto& pZero  = probes[P_Zero];
    const auto& pTrue  = probes[P_True];
    const auto& pFalse = probes[P_False];
    const auto& pNull  = probes[P_Null];
    const auto& pSmi   = probes[P_Smi];
    const auto& pConst = probes[P_Const];

    if (!pUndef || pUndef->bytes.size() != 2 || !pZero || pZero->bytes.size() != 2 || !pTrue ||
        pTrue->bytes.size() != 2 || !pFalse || pFalse->bytes.size() != 2 || !pNull || pNull->bytes.size() != 2 ||
        !pSmi || pSmi->bytes.size() != 3 || !pConst || pConst->bytes.size() != 3) {
        return Unexpected(MakeIgnitionError("IgnitionTable: fundamental literal probes did not match expected sizes"));
    }

    const std::uint8_t opReturn = pUndef->bytes[1];
    registerOp(opReturn, SemanticOpcode::Return, {});
    registerOp(pUndef->bytes[0], SemanticOpcode::LdaUndefined, {});
    registerOp(pZero->bytes[0], SemanticOpcode::LdaZero, {});
    registerOp(pTrue->bytes[0], SemanticOpcode::LdaTrue, {});
    registerOp(pFalse->bytes[0], SemanticOpcode::LdaFalse, {});
    registerOp(pNull->bytes[0], SemanticOpcode::LdaNull, {});
    registerOp(pSmi->bytes[0], SemanticOpcode::LdaSmi, {OperandKind::Imm});
    registerOp(pConst->bytes[0], SemanticOpcode::LdaConstant, {OperandKind::Idx});

    if (const auto& pThis = probes[P_This]; pThis && pThis->bytes.size() == 3) {
        registerOp(pThis->bytes[0], SemanticOpcode::Ldar, {OperandKind::Reg});
        tbl.mReceiverReg = static_cast<std::int8_t>(pThis->bytes[1]);
    }
    const auto ldarOpt = tbl.opcodeByte(SemanticOpcode::Ldar);
    if (!ldarOpt) {
        return Unexpected(MakeIgnitionError("IgnitionTable: failed to calibrate Ldar opcode"));
    }
    const std::uint8_t opLdar = *ldarOpt;

    if (const auto& pSelf = probes[P_Self]; pSelf && pSelf->bytes.size() == 3) {
        tbl.mClosureReg = static_cast<std::int8_t>(pSelf->bytes[1]);
    }

    if (const auto& pLoc = probes[P_Loc]; pLoc) {
        for (std::size_t i = 0; i + 2 < pLoc->bytes.size(); ++i) {
            if (pLoc->bytes[i] == opLdar && pLoc->bytes[i + 2] == opReturn) {
                if (const auto reg = static_cast<std::int8_t>(pLoc->bytes[i + 1]); reg < 0) {
                    tbl.mFirstLocalReg = reg;
                    break;
                }
            }
        }
    }

    if (const auto& pStars = probes[P_Stars]; pStars) {
        const auto&        b        = pStars->bytes;
        const std::uint8_t ldaTrue  = *tbl.opcodeByte(SemanticOpcode::LdaTrue);
        const std::uint8_t ldaFalse = *tbl.opcodeByte(SemanticOpcode::LdaFalse);
        std::size_t        pos      = 0;
        int                sIdx     = 0;
        while (pos + 2 < b.size() && sIdx < 18) {
            const std::uint8_t expectedLda = (sIdx % 2 == 0) ? ldaTrue : ldaFalse;
            const std::uint8_t nextLda     = (sIdx % 2 == 0) ? ldaFalse : ldaTrue;
            if (b[pos] == expectedLda) {
                pos += 1;
                if (pos >= b.size()) {
                    break;
                }
                if (sIdx < 16 && pos + 1 < b.size() && b[pos + 1] == nextLda) {
                    const auto sem =
                            static_cast<SemanticOpcode>(static_cast<std::uint16_t>(SemanticOpcode::Star0) + sIdx);
                    registerOp(b[pos], sem, {});
                    pos += 1;
                } else if (sIdx >= 16 && pos + 2 < b.size()) {
                    registerOp(b[pos], SemanticOpcode::Star, {OperandKind::RegOut});
                    pos += 2;
                } else {
                    break;
                }
                ++sIdx;
            } else {
                ++pos;
            }
        }
    }

    {
        const std::uint8_t ldaSmi = *tbl.opcodeByte(SemanticOpcode::LdaSmi);
        if (const auto& pEW = probes[P_ExtraWide];
            pEW && pEW->bytes.size() == 7 && pEW->bytes[1] == ldaSmi && pEW->bytes[6] == opReturn) {
            tbl.mExtraWidePrefix = pEW->bytes[0];
            registerOp(tbl.mExtraWidePrefix, SemanticOpcode::ExtraWide, {});
        }
        if (const auto& pWSmi = probes[P_WideSmi];
            pWSmi && pWSmi->bytes.size() == 5 && pWSmi->bytes[1] == ldaSmi && pWSmi->bytes[4] == opReturn) {
            tbl.mWidePrefix = pWSmi->bytes[0];
            registerOp(tbl.mWidePrefix, SemanticOpcode::Wide, {});
        }
    }

    auto regFirstOp = [&](const ProbeIdx                     idx,
                          SemanticOpcode                     sem,
                          std::initializer_list<OperandKind> ops,
                          std::size_t                        expectedTotalLen) {
        if (const auto& p = probes[idx]; p && p->bytes.size() == expectedTotalLen && p->bytes.back() == opReturn) {
            registerOp(p->bytes[0], sem, ops);
        }
    };

    regFirstOp(P_GetNamed, SemanticOpcode::GetNamedProperty, {OperandKind::Reg, OperandKind::Idx, OperandKind::Idx}, 5);
    regFirstOp(P_LdaGlobal, SemanticOpcode::LdaGlobal, {OperandKind::Idx, OperandKind::Idx}, 4);
    if (const auto& p = probes[P_LdaGlobalTypeof]; p && p->bytes.size() == 5 && p->bytes[4] == opReturn) {
        registerOp(p->bytes[0], SemanticOpcode::LdaGlobalInsideTypeof, {OperandKind::Idx, OperandKind::Idx});
        registerOp(p->bytes[3], SemanticOpcode::TypeOf, {});
    }
    if (const auto& p = probes[P_SetNamed]; p && p->bytes.size() == 8) {
        registerOp(
                p->bytes[2], SemanticOpcode::SetNamedProperty, {OperandKind::Reg, OperandKind::Idx, OperandKind::Idx});
    }
    if (const auto& p = probes[P_DefOwn]; p && p->bytes.size() >= 9) {
        if (const std::size_t n = p->bytes.size(); p->bytes[n - 1] == opReturn && p->bytes[n - 3] == opLdar &&
                                                   static_cast<std::int8_t>(p->bytes[n - 2]) == tbl.mFirstLocalReg &&
                                                   static_cast<std::int8_t>(p->bytes[n - 6]) == tbl.mFirstLocalReg) {
            registerOp(p->bytes[n - 7],
                       SemanticOpcode::DefineNamedOwnProperty,
                       {OperandKind::Reg, OperandKind::Idx, OperandKind::Idx});
        }
    }
    if (const auto& p = probes[P_GetKeyed]; p && p->bytes.size() == 6) {
        registerOp(p->bytes[2], SemanticOpcode::GetKeyedProperty, {OperandKind::Reg, OperandKind::Idx});
    }
    if (const auto& p = probes[P_SetKeyed]; p && p->bytes.size() == 8) {
        registerOp(
                p->bytes[2], SemanticOpcode::SetKeyedProperty, {OperandKind::Reg, OperandKind::Reg, OperandKind::Idx});
    }
    if (const auto& p = probes[P_StaGlobal]; p && p->bytes.size() == 7) {
        registerOp(p->bytes[2], SemanticOpcode::StaGlobal, {OperandKind::Idx, OperandKind::Idx});
    }

    auto regZeroOpPrefix = [&](const ProbeIdx idx, const SemanticOpcode sem) {
        if (const auto& p = probes[idx];
            p && p->bytes.size() >= 2 && p->bytes.size() <= 6 && p->bytes.back() == opReturn) {
            registerOp(p->bytes[0], sem, {});
        }
    };
    regZeroOpPrefix(P_ArgsUnmapped, SemanticOpcode::CreateUnmappedArguments);
    regZeroOpPrefix(P_ArgsMapped, SemanticOpcode::CreateMappedArguments);
    regZeroOpPrefix(P_Rest, SemanticOpcode::CreateRestParameter);
    regFirstOp(P_EmptyObj, SemanticOpcode::CreateEmptyObjectLiteral, {}, 2);
    regFirstOp(P_EmptyArr, SemanticOpcode::CreateEmptyArrayLiteral, {OperandKind::Idx}, 3);
    if (!tbl.opcodeByte(SemanticOpcode::CreateEmptyArrayLiteral)) {
        regFirstOp(P_EmptyArr, SemanticOpcode::CreateEmptyArrayLiteral, {}, 2);
    }
    regFirstOp(
            P_ObjLit, SemanticOpcode::CreateObjectLiteral, {OperandKind::Idx, OperandKind::Idx, OperandKind::Flag8}, 5);
    regFirstOp(
            P_ArrLit, SemanticOpcode::CreateArrayLiteral, {OperandKind::Idx, OperandKind::Idx, OperandKind::Flag8}, 5);
    regFirstOp(P_RegExp,
               SemanticOpcode::CreateRegExpLiteral,
               {OperandKind::Idx, OperandKind::Idx, OperandKind::Flag16},
               6);
    regFirstOp(P_Closure, SemanticOpcode::CreateClosure, {OperandKind::Idx, OperandKind::Idx, OperandKind::Flag8}, 5);

    regFirstOp(P_CallUndef0, SemanticOpcode::CallUndefinedReceiver0, {OperandKind::Reg, OperandKind::Idx}, 4);
    regFirstOp(P_CallUndef1,
               SemanticOpcode::CallUndefinedReceiver1,
               {OperandKind::Reg, OperandKind::Reg, OperandKind::Idx},
               5);
    regFirstOp(P_CallUndef2,
               SemanticOpcode::CallUndefinedReceiver2,
               {OperandKind::Reg, OperandKind::Reg, OperandKind::Reg, OperandKind::Idx},
               6);
    if (const auto& p = probes[P_CallUndefN]; p && p->bytes.size() >= 6) {
        registerOp(p->bytes[p->bytes.size() - 6],
                   SemanticOpcode::CallUndefinedReceiver,
                   {OperandKind::Reg, OperandKind::RegList, OperandKind::RegCount, OperandKind::Idx});
        if (p->bytes.size() >= 12) {
            const auto regA0 = static_cast<std::int8_t>(tbl.paramRegister(1));
            const auto regA1 = static_cast<std::int8_t>(tbl.paramRegister(2));
            const auto regA2 = static_cast<std::int8_t>(tbl.paramRegister(3));
            for (std::size_t i = 0; i + 8 < p->bytes.size(); ++i) {
                if (static_cast<std::int8_t>(p->bytes[i + 1]) == regA0 && p->bytes[i + 3] == p->bytes[i] &&
                    static_cast<std::int8_t>(p->bytes[i + 4]) == regA1 && p->bytes[i + 6] == p->bytes[i] &&
                    static_cast<std::int8_t>(p->bytes[i + 7]) == regA2) {
                    registerOp(p->bytes[i], SemanticOpcode::Mov, {OperandKind::Reg, OperandKind::RegOut});
                    break;
                }
            }
        }
    }
    if (const auto& p = probes[P_CallProp0]; p && p->bytes.size() >= 8) {
        registerOp(p->bytes[p->bytes.size() - 5],
                   SemanticOpcode::CallProperty0,
                   {OperandKind::Reg, OperandKind::Reg, OperandKind::Idx});
    }
    if (const auto& p = probes[P_CallProp1]; p && p->bytes.size() >= 9) {
        registerOp(p->bytes[p->bytes.size() - 6],
                   SemanticOpcode::CallProperty1,
                   {OperandKind::Reg, OperandKind::Reg, OperandKind::Reg, OperandKind::Idx});
    }
    if (const auto& p = probes[P_CallProp2]; p && p->bytes.size() >= 10) {
        registerOp(p->bytes[p->bytes.size() - 7],
                   SemanticOpcode::CallProperty2,
                   {OperandKind::Reg, OperandKind::Reg, OperandKind::Reg, OperandKind::Reg, OperandKind::Idx});
    }
    if (const auto& p = probes[P_CallPropN]; p && p->bytes.size() >= 10) {
        registerOp(p->bytes[p->bytes.size() - 6],
                   SemanticOpcode::CallProperty,
                   {OperandKind::Reg, OperandKind::RegList, OperandKind::RegCount, OperandKind::Idx});
    }
    if (const auto& p = probes[P_Construct]; p && p->bytes.size() >= 6) {
        registerOp(p->bytes[p->bytes.size() - 6],
                   SemanticOpcode::Construct,
                   {OperandKind::Reg, OperandKind::RegList, OperandKind::RegCount, OperandKind::Idx});
    }
    if (const auto& p = probes[P_CallSpread]; p && p->bytes.size() >= 6) {
        registerOp(p->bytes[p->bytes.size() - 6],
                   SemanticOpcode::CallWithSpread,
                   {OperandKind::Reg, OperandKind::RegList, OperandKind::RegCount, OperandKind::Idx});
    }

    auto regBinOp = [&](const ProbeIdx idx, SemanticOpcode sem) {
        if (const auto& p = probes[idx]; p && p->bytes.back() == opReturn) {
            if (p->bytes.size() == 6) {
                registerOp(p->bytes[2], sem, {OperandKind::Reg, OperandKind::Idx});
            } else if (p->bytes.size() == 7) {
                registerOp(p->bytes[2], sem, {OperandKind::Reg, OperandKind::Idx, OperandKind::Flag8});
            }
        }
    };
    regBinOp(P_Add, SemanticOpcode::Add);
    regBinOp(P_Sub, SemanticOpcode::Sub);
    regBinOp(P_Mul, SemanticOpcode::Mul);
    regBinOp(P_Div, SemanticOpcode::Div);
    regBinOp(P_Mod, SemanticOpcode::Mod);
    regBinOp(P_Exp, SemanticOpcode::Exp);
    regBinOp(P_BitOr, SemanticOpcode::BitwiseOr);
    regBinOp(P_BitXor, SemanticOpcode::BitwiseXor);
    regBinOp(P_BitAnd, SemanticOpcode::BitwiseAnd);
    regBinOp(P_Shl, SemanticOpcode::ShiftLeft);
    regBinOp(P_Sar, SemanticOpcode::ShiftRight);
    regBinOp(P_Shr, SemanticOpcode::ShiftRightLogical);
    regBinOp(P_Eq, SemanticOpcode::TestEqual);
    regBinOp(P_EqStrict, SemanticOpcode::TestEqualStrict);
    regBinOp(P_Lt, SemanticOpcode::TestLessThan);
    regBinOp(P_Gt, SemanticOpcode::TestGreaterThan);
    regBinOp(P_Le, SemanticOpcode::TestLessThanOrEqual);
    regBinOp(P_Ge, SemanticOpcode::TestGreaterThanOrEqual);
    regBinOp(P_InstanceOf, SemanticOpcode::TestInstanceOf);
    regBinOp(P_In, SemanticOpcode::TestIn);

    auto regSmiOp = [&](const ProbeIdx idx, SemanticOpcode sem) {
        if (const auto& p = probes[idx]; p && p->bytes.size() == 6 && p->bytes[3] == 3 && p->bytes[5] == opReturn) {
            registerOp(p->bytes[2], sem, {OperandKind::Imm, OperandKind::Idx});
        }
    };
    regSmiOp(P_AddSmi, SemanticOpcode::AddSmi);
    regSmiOp(P_SubSmi, SemanticOpcode::SubSmi);
    regSmiOp(P_MulSmi, SemanticOpcode::MulSmi);
    regSmiOp(P_DivSmi, SemanticOpcode::DivSmi);
    regSmiOp(P_ModSmi, SemanticOpcode::ModSmi);
    regSmiOp(P_BitOrSmi, SemanticOpcode::BitwiseOrSmi);
    regSmiOp(P_BitXorSmi, SemanticOpcode::BitwiseXorSmi);
    regSmiOp(P_BitAndSmi, SemanticOpcode::BitwiseAndSmi);
    regSmiOp(P_ShlSmi, SemanticOpcode::ShiftLeftSmi);
    regSmiOp(P_SarSmi, SemanticOpcode::ShiftRightSmi);
    regSmiOp(P_ShrSmi, SemanticOpcode::ShiftRightLogicalSmi);

    if (const auto& p = probes[P_Negate]; p && p->bytes.size() == 5) {
        registerOp(p->bytes[2], SemanticOpcode::Negate, {OperandKind::Idx});
    }
    if (const auto& p = probes[P_BitNot]; p && p->bytes.size() == 5) {
        registerOp(p->bytes[2], SemanticOpcode::BitwiseNot, {OperandKind::Idx});
    }
    if (const auto& p = probes[P_Not]; p && p->bytes.size() == 4) {
        registerOp(p->bytes[2], SemanticOpcode::ToBooleanLogicalNot, {});
    }
    if (const auto& p = probes[P_TestNull]; p && p->bytes.size() == 4) {
        registerOp(p->bytes[2], SemanticOpcode::TestNull, {});
    }
    if (const auto& p = probes[P_TestUndef]; p && p->bytes.size() == 4) {
        registerOp(p->bytes[2], SemanticOpcode::TestUndefined, {});
    }
    if (const auto& p = probes[P_Throw]; p && p->bytes.size() >= 3) {
        registerOp(p->bytes[2], SemanticOpcode::Throw, {});
    }

    if (const auto& p = probes[P_JmpToBoolF]; p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfToBooleanFalse, {OperandKind::UImm});
    }
    if (const auto& p = probes[P_JmpToBoolT]; p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfToBooleanTrue, {OperandKind::UImm});
    }
    if (const auto& p = probes[P_JmpF]; p && p->bytes.size() >= 11) {
        const auto pos = p->bytes.size() - 8;
        if (p->bytes[pos + 1] == 4 || p->bytes[pos + 1] == 5) {
            registerOp(p->bytes[pos], SemanticOpcode::JumpIfFalse, {OperandKind::UImm});
        }
    }
    if (const auto& p = probes[P_JmpT]; p && p->bytes.size() >= 11) {
        const auto pos = p->bytes.size() - 8;
        if (p->bytes[pos + 1] == 4 || p->bytes[pos + 1] == 5) {
            registerOp(p->bytes[pos], SemanticOpcode::JumpIfTrue, {OperandKind::UImm});
        }
    }
    if (const auto& p = probes[P_JmpNotNull]; p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfNotNull, {OperandKind::UImm});
    }
    if (const auto& p = probes[P_JmpNull]; p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfNull, {OperandKind::UImm});
    }
    if (const auto& p = probes[P_JmpNotUndef]; p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfNotUndefined, {OperandKind::UImm});
    }
    if (const auto& p = probes[P_JmpUndef]; p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfUndefined, {OperandKind::UImm});
    }
    if (const auto& p = probes[P_Jump]; p && p->bytes.size() >= 10) {
        const auto&        b      = p->bytes;
        const std::size_t  n      = b.size();
        const std::uint8_t ldaSmi = *tbl.opcodeByte(SemanticOpcode::LdaSmi);
        if (const auto star0 = tbl.opcodeByte(SemanticOpcode::Star0);
            star0 && b[n - 1] == opReturn && b[n - 3] == opLdar && b[n - 4] == *star0 && b[n - 5] == 2 &&
            b[n - 6] == ldaSmi && b[n - 7] == 5) {
            registerOp(b[n - 8], SemanticOpcode::Jump, {OperandKind::UImm});
        }
    }
    if (const auto& p = probes[P_JumpLoop]; p && p->bytes.size() >= 14) {
        const auto jlPos = p->bytes.size() - 7;
        if (p->bytes[jlPos + 1] > 4 && p->bytes[jlPos + 1] <= jlPos) {
            registerOp(
                    p->bytes[jlPos], SemanticOpcode::JumpLoop, {OperandKind::UImm, OperandKind::Imm, OperandKind::Idx});
        }
    }
    if (const auto& p = probes[P_Switch]; p && p->bytes.size() >= 8 && p->bytes[4] == 3 && p->bytes[5] == 0) {
        registerOp(p->bytes[2],
                   SemanticOpcode::SwitchOnSmiNoFeedback,
                   {OperandKind::Idx, OperandKind::UImm, OperandKind::Imm});
    }
    if (const auto& p = probes[P_Debugger]; p && p->bytes.size() == 3 && p->bytes[2] == opReturn) {
        registerOp(p->bytes[0], SemanticOpcode::Debugger, {});
    }
    if (const auto& p = probes[P_Inc]; p && p->bytes.size() == 7 && p->bytes[0] == opLdar) {
        registerOp(p->bytes[2], SemanticOpcode::Inc, {OperandKind::Idx});
    }
    if (const auto& p = probes[P_Dec]; p && p->bytes.size() == 7 && p->bytes[0] == opLdar) {
        registerOp(p->bytes[2], SemanticOpcode::Dec, {OperandKind::Idx});
    }
    if (const auto& pInner = probes[P_CtxRead]; pInner && pInner->bytes.size() == 3 && pInner->bytes[2] == opReturn) {
        registerOp(pInner->bytes[0], SemanticOpcode::LdaCurrentContextSlot, {OperandKind::Idx});
    }
    if (const auto& pInnerConst = probes[P_CtxReadConst];
        pInnerConst && pInnerConst->bytes.size() == 3 && pInnerConst->bytes[2] == opReturn &&
        pInnerConst->bytes[0] != tbl.opcodeByte(SemanticOpcode::LdaCurrentContextSlot).value_or(0xFF)) {
        registerOp(pInnerConst->bytes[0], SemanticOpcode::LdaImmutableCurrentContextSlot, {OperandKind::Idx});
    }
    if (const auto& pInnerSet = probes[P_CtxWrite];
        pInnerSet && pInnerSet->bytes.size() == 5 && pInnerSet->bytes[4] == opReturn && pInnerSet->bytes[0] == opLdar) {
        registerOp(pInnerSet->bytes[2], SemanticOpcode::StaCurrentContextSlot, {OperandKind::Idx});
    }

    {
        const auto           global = context->Global();
        v8::Local<v8::Value> reflectVal, reflectApplyVal, arrayVal;
        if (global->Get(context, v8::String::NewFromUtf8Literal(isolate, "Reflect")).ToLocal(&reflectVal) &&
            reflectVal->IsObject() &&
            reflectVal.As<v8::Object>()
                    ->Get(context, v8::String::NewFromUtf8Literal(isolate, "apply"))
                    .ToLocal(&reflectApplyVal) &&
            reflectApplyVal->IsFunction() &&
            global->Get(context, v8::String::NewFromUtf8Literal(isolate, "Array")).ToLocal(&arrayVal) &&
            arrayVal->IsFunction()) {
            if (const auto& p = probes[P_CallJSRuntime]; p && p->bytes.size() >= 5) {
                const auto&  b       = p->bytes;
                const auto   n       = b.size();
                std::uint8_t candOp  = 0;
                std::int32_t candIdx = -1;
                if (n >= 9 && b[n - 1] == opReturn && b[n - 9] == tbl.mWidePrefix && b[n - 3] == 3 && b[n - 2] == 0) {
                    candOp  = b[n - 8];
                    candIdx = static_cast<std::int32_t>(static_cast<std::uint16_t>(b[n - 7]) |
                                                        (static_cast<std::uint16_t>(b[n - 6]) << 8));
                } else if (b[n - 1] == opReturn && b[n - 2] == 3) {
                    candOp  = b[n - 5];
                    candIdx = static_cast<std::int32_t>(b[n - 4]);
                }
                const Addr         reflectApplyAddr = V8AbiLayout::unwrapLocal(reflectApplyVal);
                const Addr         arrayFnAddr      = V8AbiLayout::unwrapLocal(arrayVal);
                const Addr         nativeCtx        = abi.readJsFunctionContext(p->fnAddr);
                const auto         tagged           = static_cast<std::int32_t>(abi.taggedSize);
                const std::int32_t baseOff          = 2 * tagged;
                const std::int32_t rawLen =
                        V8AbiLayout::isHeapObject(nativeCtx) ? abi.readFixedArrayLength(nativeCtx) : 0;
                if (candIdx > 0 && rawLen > candIdx && rawLen <= 4096 &&
                    abi.readTaggedMain(nativeCtx, baseOff + candIdx * tagged) == reflectApplyAddr) {
                    registerOp(candOp,
                               SemanticOpcode::CallJSRuntime,
                               {OperandKind::NativeContextIndex, OperandKind::RegList, OperandKind::RegCount});
                    tbl.mReflectApplyContextIndex = candIdx;
                    for (std::int32_t idx = 0; idx < rawLen; ++idx) {
                        if (abi.readTaggedMain(nativeCtx, baseOff + idx * tagged) == arrayFnAddr) {
                            tbl.mArrayFunctionContextIndex = idx;
                            break;
                        }
                    }
                }
            }
        }
    }

    if (const auto& p = probes[P_Async]; p && p->bytes.size() >= 6) {
        registerOp(p->bytes[0], SemanticOpcode::AsyncFunctionEnter, {OperandKind::Reg, OperandKind::Reg});
    }

    struct AnchorConstraint {
        std::uint8_t op;
        std::uint8_t s1;
        std::uint8_t s2;
        std::uint8_t s4;
    };
    std::vector<AnchorConstraint> constraints;
    std::uint8_t                  maxKnownOp = 0;
    auto                          addAnchor  = [&](SemanticOpcode sem) {
        if (const auto op = tbl.opcodeByte(sem)) {
            const auto& d = tbl.mByRaw[*op];
            constraints.push_back(AnchorConstraint{*op, d.sizeByScale[0], d.sizeByScale[1], d.sizeByScale[2]});
            maxKnownOp = std::max(maxKnownOp, *op);
        }
    };
    for (const auto sem: {
                 SemanticOpcode::CallProperty2,
                 SemanticOpcode::GetNamedProperty,
                 SemanticOpcode::SetNamedProperty,
                 SemanticOpcode::Return,
                 SemanticOpcode::LdaUndefined,
                 SemanticOpcode::LdaZero,
                 SemanticOpcode::LdaTrue,
                 SemanticOpcode::LdaFalse,
                 SemanticOpcode::LdaNull,
                 SemanticOpcode::LdaSmi,
                 SemanticOpcode::LdaConstant,
                 SemanticOpcode::Ldar,
                 SemanticOpcode::Star0,
                 SemanticOpcode::Star1,
                 SemanticOpcode::Star2,
                 SemanticOpcode::Star3,
                 SemanticOpcode::Star4,
                 SemanticOpcode::Star5,
                 SemanticOpcode::Star6,
                 SemanticOpcode::Star7,
                 SemanticOpcode::Star8,
                 SemanticOpcode::Star9,
                 SemanticOpcode::Star10,
                 SemanticOpcode::Star11,
                 SemanticOpcode::Star12,
                 SemanticOpcode::Star13,
                 SemanticOpcode::Star14,
                 SemanticOpcode::Star15,
                 SemanticOpcode::Star,
                 SemanticOpcode::GetKeyedProperty,
                 SemanticOpcode::SetKeyedProperty,
                 SemanticOpcode::LdaGlobal,
                 SemanticOpcode::StaGlobal,
                 SemanticOpcode::Add,
                 SemanticOpcode::Sub,
                 SemanticOpcode::Mul,
                 SemanticOpcode::Div,
                 SemanticOpcode::Mod,
                 SemanticOpcode::BitwiseOr,
                 SemanticOpcode::BitwiseXor,
                 SemanticOpcode::BitwiseAnd,
                 SemanticOpcode::Jump,
                 SemanticOpcode::JumpIfFalse,
                 SemanticOpcode::JumpIfTrue,
                 SemanticOpcode::JumpIfToBooleanFalse,
                 SemanticOpcode::JumpIfToBooleanTrue,
                 SemanticOpcode::JumpIfNull,
                 SemanticOpcode::JumpIfNotNull,
                 SemanticOpcode::JumpIfUndefined,
                 SemanticOpcode::JumpIfNotUndefined,
         }) {
        addAnchor(sem);
    }

    auto applyDiscoveredSize = [&](std::size_t op, std::uint8_t s1, std::uint8_t s2, std::uint8_t s4) {
        if (auto& [known, rawOpcode, semantic, operandCount, operandKinds, sizeByScale] = tbl.mByRaw[op]; !known) {
            known                    = true;
            rawOpcode                = static_cast<std::uint8_t>(op);
            semantic                 = SemanticOpcode::Unknown;
            sizeByScale[0]           = s1;
            sizeByScale[1]           = s2;
            sizeByScale[2]           = s4;
            const int    scalableCnt = static_cast<int>(s2) - static_cast<int>(s1);
            const int    fixedBytes  = static_cast<int>(s1) - 1 - scalableCnt;
            std::uint8_t idx         = 0;
            for (int k = 0; k < scalableCnt && idx < 5; ++k) {
                operandKinds[idx++] = OperandKind::UnknownScalable;
            }
            if (fixedBytes == 1 && idx < 5) {
                operandKinds[idx++] = OperandKind::Flag8;
            } else if (fixedBytes == 2 && idx < 5) {
                operandKinds[idx++] = OperandKind::Flag16;
            } else if (fixedBytes == 3 && idx + 1 < 5) {
                operandKinds[idx++] = OperandKind::Flag16;
                operandKinds[idx++] = OperandKind::Flag8;
            }
            operandCount = idx;
        } else {
            sizeByScale[0] = s1;
            sizeByScale[1] = s2;
            sizeByScale[2] = s4;
        }
    };

    if (constraints.size() >= 20) {
        for (const auto roSections = GetV8ModuleReadOnlySections(); const auto& [data, size]: roSections) {
            if (size < std::size_t{3} * 160) {
                continue;
            }
            const auto first = constraints[0];

            for (std::size_t off = 0; off + 3 * (static_cast<std::size_t>(maxKnownOp) + 1) <= size; ++off) {
                if (data[off + first.op] != first.s1) {
                    continue;
                }
                bool singleMatch = true;
                for (std::size_t ci = 1; ci < constraints.size(); ++ci) {
                    if (data[off + constraints[ci].op] != constraints[ci].s1) {
                        singleMatch = false;
                        break;
                    }
                }
                if (!singleMatch) {
                    continue;
                }
                for (std::size_t stride = static_cast<std::size_t>(maxKnownOp) + 1; stride <= 256; ++stride) {
                    if (off + 3 * stride > size) {
                        break;
                    }
                    bool allMatch = true;
                    for (const auto& c: constraints) {
                        if (data[off + stride + c.op] != c.s2 || data[off + 2 * stride + c.op] != c.s4) {
                            allMatch = false;
                            break;
                        }
                    }
                    if (!allMatch) {
                        continue;
                    }
                    bool algebraValid = true;
                    for (std::size_t op = 0; op < stride; ++op) {
                        if (!IsValidIgnitionSizeTriplet(
                                    data[off + op], data[off + stride + op], data[off + 2 * stride + op])) {
                            algebraValid = false;
                            break;
                        }
                    }
                    if (!algebraValid) {
                        continue;
                    }
                    for (std::size_t op = 0; op < stride; ++op) {
                        applyDiscoveredSize(op, data[off + op], data[off + stride + op], data[off + 2 * stride + op]);
                    }
                    tbl.mHasCompleteSizeTable = true;
                    break;
                }
                if (tbl.mHasCompleteSizeTable) {
                    break;
                }
            }
            if (tbl.mHasCompleteSizeTable) {
                break;
            }
        }
    }

    if (tbl.mHasCompleteSizeTable) {
        std::string pad;
        pad.reserve(std::size_t{60} * 10);
        for (int k = 0; k < 60; ++k) {
            pad += "p=(p+1)|0;";
        }
        std::string commaPad;
        commaPad.reserve(std::size_t{60} * 10);
        for (int k = 0; k < 60; ++k) {
            if (k > 0) {
                commaPad += ',';
            }
            commaPad += "p=(p+1)|0";
        }

        const std::string sJmpConst = "function(a){ let p=0; if (a) { p=1; } else { " + pad + " } return p; }";
        const std::string sJmpTBF   = "function(a){ let p=0; if (a) { " + pad + " } return p; }";
        const std::string sJmpTBT   = "function(a){ let p=0; if (!a) { " + pad + " } return p; }";
        const std::string sJmpF     = "function(a,b){ let p=0; if (a === b) { " + pad + " } return p; }";
        const std::string sJmpT     = "function(a,b){ let p=0; if (!(a === b)) { " + pad + " } return p; }";
        const std::string sJmpNN    = "function(a){ let p=0; if (a === null) { " + pad + " } return p; }";
        const std::string sJmpN     = "function(a){ let p=0; if (a !== null) { " + pad + " } return p; }";
        const std::string sJmpNU    = "function(a){ let p=0; if (a === undefined) { " + pad + " } return p; }";
        const std::string sJmpU     = "function(a){ let p=0; if (a !== undefined) { " + pad + " } return p; }";
        const std::string sJmpUON   = "function(a){ let p=0; return a?.[" + commaPad + "]; }";

        enum ExtProbeIdx : std::size_t {
            E_ReThrow,
            E_JmpUONShort,
            E_JmpJSRecv,
            E_GenSwitch,
            E_JmpConst,
            E_JmpTBFConst,
            E_JmpTBTConst,
            E_JmpFConst,
            E_JmpTConst,
            E_JmpNNConst,
            E_JmpNConst,
            E_JmpNUConst,
            E_JmpUConst,
            E_JmpUONConst,
            E_Count,
        };
        const std::array<std::string_view, E_Count> extExprs = {{
                "function(a,b){ try { a(); } finally { b(); } }",
                "function(a){ return a?.foo; }",
                "(() => { class B {} return class D extends B { constructor(x) { super(); return x; } }; })()",
                "function*(a){ yield a; yield 1; }",
                sJmpConst,
                sJmpTBF,
                sJmpTBT,
                sJmpF,
                sJmpT,
                sJmpNN,
                sJmpN,
                sJmpNU,
                sJmpU,
                sJmpUON,
        }};
        const auto extProbes = CompileBatchProbes(isolate, context, abi, extExprs, true);

        if (const auto& p = extProbes[E_ReThrow]; p) {
            if (auto dec = tbl.decodeAll(p->bytes.data(), static_cast<std::uint32_t>(p->bytes.size()))) {
                const auto opThrow = tbl.opcodeByte(SemanticOpcode::Throw).value_or(0xFF);
                for (std::size_t i = dec->size(); i-- > 1;) {
                    const auto& insn = (*dec)[i];
                    if (insn.semantic == SemanticOpcode::Unknown && insn.rawOpcode != opThrow &&
                        tbl.mByRaw[insn.rawOpcode].sizeByScale[0] == 1 &&
                        (*dec)[i - 1].semantic == SemanticOpcode::Ldar) {
                        registerOp(insn.rawOpcode, SemanticOpcode::ReThrow, {});
                        break;
                    }
                }
            }
        }

        if (const auto& p = extProbes[E_JmpUONShort]; p) {
            if (auto dec = tbl.decodeAll(p->bytes.data(), static_cast<std::uint32_t>(p->bytes.size()))) {
                for (std::size_t i = 1; i < dec->size(); ++i) {
                    const auto& insn = (*dec)[i];
                    if (insn.semantic == SemanticOpcode::Unknown && insn.operandCount == 1 &&
                        tbl.mByRaw[insn.rawOpcode].sizeByScale[0] == 2 &&
                        (*dec)[i - 1].semantic == SemanticOpcode::Ldar) {
                        const auto targetOff = insn.offset + static_cast<std::uint32_t>(insn.operands[0]);
                        for (const auto& t: *dec) {
                            if (t.offset == targetOff && t.semantic == SemanticOpcode::LdaUndefined) {
                                registerOp(insn.rawOpcode, SemanticOpcode::JumpIfUndefinedOrNull, {OperandKind::UImm});
                                break;
                            }
                        }
                        break;
                    }
                }
            }
        }

        if (const auto& p = extProbes[E_JmpJSRecv]; p) {
            if (auto dec = tbl.decodeAll(p->bytes.data(), static_cast<std::uint32_t>(p->bytes.size()))) {
                for (std::size_t i = 1; i < dec->size(); ++i) {
                    if (const auto& insn = (*dec)[i]; insn.semantic == SemanticOpcode::Unknown &&
                                                      insn.operandCount == 1 &&
                                                      tbl.mByRaw[insn.rawOpcode].sizeByScale[0] == 2 &&
                                                      (*dec)[i - 1].semantic == SemanticOpcode::Ldar) {
                        const auto targetOff = insn.offset + static_cast<std::uint32_t>(insn.operands[0]);
                        for (const auto& t: *dec) {
                            if (t.offset == targetOff && t.semantic == SemanticOpcode::Return) {
                                registerOp(insn.rawOpcode, SemanticOpcode::JumpIfJSReceiver, {OperandKind::UImm});
                                break;
                            }
                        }
                    }
                }
            }
        }

        if (const auto& p = extProbes[E_GenSwitch]; p) {
            if (auto dec = tbl.decodeAll(p->bytes.data(), static_cast<std::uint32_t>(p->bytes.size()))) {
                for (const auto& insn: *dec) {
                    if (insn.semantic == SemanticOpcode::Unknown && insn.operandCount == 3 &&
                        tbl.mByRaw[insn.rawOpcode].sizeByScale[0] == 4 &&
                        tbl.mByRaw[insn.rawOpcode].sizeByScale[1] == 7) {
                        const auto cpIdx = static_cast<std::size_t>(insn.operands[0]);
                        const auto tSize = static_cast<std::size_t>(insn.operands[1]);
                        if (tSize >= 2 && tSize <= 8 && cpIdx + tSize <= p->cpSmis.size()) {
                            bool allJumpOffsets = true;
                            for (std::size_t k = 0; k < tSize; ++k) {
                                const std::int64_t delta = p->cpSmis[cpIdx + k];
                                if (delta <= 0 || insn.offset + static_cast<std::uint32_t>(delta) >= p->bytes.size()) {
                                    allJumpOffsets = false;
                                    break;
                                }
                            }
                            if (allJumpOffsets) {
                                registerOp(insn.rawOpcode,
                                           SemanticOpcode::SwitchOnGeneratorState,
                                           {OperandKind::Idx, OperandKind::UImm, OperandKind::Reg});
                                break;
                            }
                        }
                    }
                }
            }
        }

        auto calibrateJumpConst = [&](const ExtProbeIdx idx, const SemanticOpcode sem, const SemanticOpcode prevSem) {
            const auto& p = extProbes[idx];
            if (!p) {
                return;
            }
            auto dec = tbl.decodeAll(p->bytes.data(), static_cast<std::uint32_t>(p->bytes.size()));
            if (!dec) {
                return;
            }
            for (std::size_t i = 1; i < dec->size(); ++i) {
                const auto& insn = (*dec)[i];
                if (insn.semantic != SemanticOpcode::Unknown || insn.operandCount != 1 ||
                    tbl.mByRaw[insn.rawOpcode].sizeByScale[0] != 2) {
                    continue;
                }
                if (prevSem != SemanticOpcode::Unknown && (*dec)[i - 1].semantic != prevSem) {
                    continue;
                }
                const auto cpIdx = static_cast<std::size_t>(insn.operands[0]);
                if (cpIdx >= p->cpSmis.size()) {
                    continue;
                }
                const std::int64_t delta = p->cpSmis[cpIdx];
                if (delta <= 127 || insn.offset + static_cast<std::uint32_t>(delta) >= p->bytes.size()) {
                    continue;
                }
                const auto targetOff = insn.offset + static_cast<std::uint32_t>(delta);
                for (const auto& t: *dec) {
                    if (t.offset == targetOff) {
                        registerOp(insn.rawOpcode, sem, {OperandKind::Idx});
                        return;
                    }
                }
            }
        };

        calibrateJumpConst(E_JmpConst, SemanticOpcode::JumpConstant, SemanticOpcode::Star0);
        calibrateJumpConst(E_JmpTBFConst, SemanticOpcode::JumpIfToBooleanFalseConstant, SemanticOpcode::Ldar);
        calibrateJumpConst(E_JmpTBTConst, SemanticOpcode::JumpIfToBooleanTrueConstant, SemanticOpcode::Ldar);
        calibrateJumpConst(E_JmpFConst, SemanticOpcode::JumpIfFalseConstant, SemanticOpcode::TestEqualStrict);
        calibrateJumpConst(E_JmpTConst, SemanticOpcode::JumpIfTrueConstant, SemanticOpcode::TestEqualStrict);
        calibrateJumpConst(E_JmpNNConst, SemanticOpcode::JumpIfNotNullConstant, SemanticOpcode::Ldar);
        calibrateJumpConst(E_JmpNConst, SemanticOpcode::JumpIfNullConstant, SemanticOpcode::Ldar);
        calibrateJumpConst(E_JmpNUConst, SemanticOpcode::JumpIfNotUndefinedConstant, SemanticOpcode::Ldar);
        calibrateJumpConst(E_JmpUConst, SemanticOpcode::JumpIfUndefinedConstant, SemanticOpcode::Ldar);
        calibrateJumpConst(E_JmpUONConst, SemanticOpcode::JumpIfUndefinedOrNullConstant, SemanticOpcode::Ldar);
    }

    std::size_t semCount = 0;
    for (const auto v: tbl.mBySemantic) {
        if (v >= 0) {
            ++semCount;
        }
    }
    tbl.mCalibratedSemanticCount = semCount;

    constexpr std::string_view kVerifyExpr = R"JS(
function verifyTarget(a, b, c) {
    let sum = 0;
    for (let i = 0; i < 4; i++) {
        if (a && b !== null && c !== undefined) {
            sum = sum + a.val + i;
        } else {
            sum = sum - 1;
        }
    }
    try {
        const obj = { k: sum, arr: [1, 2, 3] };
        return obj.k;
    } catch (e) {
        return 0;
    }
}
)JS";
    const auto                 pVerify     = CompileProbeFunction(isolate, context, abi, kVerifyExpr);
    if (!pVerify) {
        return Unexpected(MakeIgnitionError("IgnitionTable: failed to compile verification probe"));
    }
    const auto decoded = tbl.decodeAll(pVerify->bytes.data(), static_cast<std::uint32_t>(pVerify->bytes.size()));
    if (!decoded) {
        return Unexpected(
                MakeIgnitionError("IgnitionTable: self-verification decode failed: " + decoded.error().message));
    }
    if (decoded->empty() || decoded->back().semantic != SemanticOpcode::Return) {
        return Unexpected(
                MakeIgnitionError("IgnitionTable: self-verification decoded stream did not terminate with Return"));
    }

    tbl.mValid = true;
    return tbl;
}

} // namespace CloverNT::Core::JsHook
