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
        Addr                      bytecodeAddr{0};
        Addr                      sfiAddr{0};
        Addr                      constPoolAddr{0};
    };

    [[nodiscard]] auto CompileProbeFunction(v8::Isolate*                 isolate,
                                            const v8::Local<v8::Context> context,
                                            const V8AbiLayout&           abi,
                                            const std::string_view       fnExpr,
                                            const bool invoke = true) -> std::optional<ProbeBytecode> {
        std::string wrapped = "(";
        wrapped += fnExpr;
        wrapped += ")";

        v8::Local<v8::String> src;
        if (!v8::String::NewFromUtf8(
                     isolate, wrapped.data(), v8::NewStringType::kNormal, static_cast<int>(wrapped.size()))
                     .ToLocal(&src)) {
            return std::nullopt;
        }
        v8::TryCatch               tc(isolate);
        v8::ScriptCompiler::Source compilerSource(src);
        v8::Local<v8::Script>      script;
        if (!v8::ScriptCompiler::Compile(context,
                                         &compilerSource,
                                         invoke ? v8::ScriptCompiler::kNoCompileOptions
                                                : v8::ScriptCompiler::kEagerCompile)
                     .ToLocal(&script)) {
            return std::nullopt;
        }
        v8::Local<v8::Value> val;
        if (!script->Run(context).ToLocal(&val) || !val->IsFunction()) {
            return std::nullopt;
        }
        const auto fn = val.As<v8::Function>();
        if (invoke) {

            v8::TryCatch callTc(isolate);
            (void) fn->Call(context, v8::Undefined(isolate), 0, nullptr);
        }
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
        out.fnAddr        = fnAddr;
        out.bytecodeAddr  = bc;
        out.sfiAddr       = sfi;
        out.constPoolAddr = abi.readBytecodeConstantPool(bc);
        out.bytes.assign(ptr, ptr + len);
        return out;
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
            anchor = ::dlsym(RTLD_DEFAULT, "_ZN2v87Isolate10GetCurrentEv");
        }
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
            anchor = ::dlsym(RTLD_DEFAULT, "_ZN2v87Isolate10GetCurrentEv");
        }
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
                    if (std::strcmp(seg->segname, "__TEXT") == 0) {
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
                        if (std::strcmp(sec[s].sectname, "__const") == 0 && sec[s].size > 0) {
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

bool DecodedInstruction::isJump() const noexcept {
    switch (semantic) {
    case SemanticOpcode::Jump:
    case SemanticOpcode::JumpConstant:
    case SemanticOpcode::JumpLoop:
    case SemanticOpcode::JumpIfTrue:
    case SemanticOpcode::JumpIfTrueConstant:
    case SemanticOpcode::JumpIfFalse:
    case SemanticOpcode::JumpIfFalseConstant:
    case SemanticOpcode::JumpIfToBooleanTrue:
    case SemanticOpcode::JumpIfToBooleanTrueConstant:
    case SemanticOpcode::JumpIfToBooleanFalse:
    case SemanticOpcode::JumpIfToBooleanFalseConstant:
    case SemanticOpcode::JumpIfNull:
    case SemanticOpcode::JumpIfNullConstant:
    case SemanticOpcode::JumpIfNotNull:
    case SemanticOpcode::JumpIfNotNullConstant:
    case SemanticOpcode::JumpIfUndefined:
    case SemanticOpcode::JumpIfUndefinedConstant:
    case SemanticOpcode::JumpIfNotUndefined:
    case SemanticOpcode::JumpIfNotUndefinedConstant:
    case SemanticOpcode::JumpIfUndefinedOrNull:
    case SemanticOpcode::JumpIfUndefinedOrNullConstant:
    case SemanticOpcode::JumpIfJSReceiver:
    case SemanticOpcode::JumpIfJSReceiverConstant:
    case SemanticOpcode::JumpIfForInDone:
        return true;
    default:
        return false;
    }
}

bool DecodedInstruction::isConditionalJump() const noexcept {
    return isJump() && semantic != SemanticOpcode::Jump && semantic != SemanticOpcode::JumpConstant &&
           semantic != SemanticOpcode::JumpLoop;
}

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

bool DecodedInstruction::isCall() const noexcept {
    switch (semantic) {
    case SemanticOpcode::CallAnyReceiver:
    case SemanticOpcode::CallProperty:
    case SemanticOpcode::CallProperty0:
    case SemanticOpcode::CallProperty1:
    case SemanticOpcode::CallProperty2:
    case SemanticOpcode::CallUndefinedReceiver:
    case SemanticOpcode::CallUndefinedReceiver0:
    case SemanticOpcode::CallUndefinedReceiver1:
    case SemanticOpcode::CallUndefinedReceiver2:
    case SemanticOpcode::CallWithSpread:
    case SemanticOpcode::CallJSRuntime:
    case SemanticOpcode::Construct:
    case SemanticOpcode::ConstructWithSpread:
        return true;
    default:
        return false;
    }
}

bool DecodedInstruction::isPropertyLoad() const noexcept {
    return semantic == SemanticOpcode::GetNamedProperty || semantic == SemanticOpcode::GetNamedPropertyFromSuper ||
           semantic == SemanticOpcode::GetKeyedProperty;
}

bool DecodedInstruction::isPropertyStore() const noexcept {
    return semantic == SemanticOpcode::SetNamedProperty || semantic == SemanticOpcode::DefineNamedOwnProperty ||
           semantic == SemanticOpcode::SetKeyedProperty || semantic == SemanticOpcode::DefineKeyedOwnProperty ||
           semantic == SemanticOpcode::DefineKeyedOwnPropertyInLiteral;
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
    case SemanticOpcode::ExpSmi:
        return "ExpSmi";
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

auto IgnitionTable::semanticOf(const std::uint8_t rawOpcode) const noexcept -> SemanticOpcode {
    return mByRaw[rawOpcode].semantic;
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

    auto probe = [&](const std::string_view expr, const bool invoke = true) -> std::optional<ProbeBytecode> {
        return CompileProbeFunction(isolate, context, abi, expr, invoke);
    };

    const auto pUndef = probe("function(){}");
    const auto pZero  = probe("function(){ return 0; }");
    const auto pTrue  = probe("function(){ return true; }");
    const auto pFalse = probe("function(){ return false; }");
    const auto pNull  = probe("function(){ return null; }");
    const auto pSmi   = probe("function(){ return 42; }");
    const auto pConst = probe("function(){ return '__cl_c__'; }");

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

    if (const auto pThis = probe("function(){ 'use strict'; return this; }"); pThis && pThis->bytes.size() == 3) {
        registerOp(pThis->bytes[0], SemanticOpcode::Ldar, {OperandKind::Reg});
        tbl.mReceiverReg = static_cast<std::int8_t>(pThis->bytes[1]);
    }
    if (const auto pSelf = probe("function __s__(){ return __s__; }"); pSelf && pSelf->bytes.size() == 3) {
        tbl.mClosureReg = static_cast<std::int8_t>(pSelf->bytes[1]);
    }

    if (const auto pLoc = probe("function(c){ let x = true; if (c) return x; return false; }", true)) {
        const std::uint8_t ldar = *tbl.opcodeByte(SemanticOpcode::Ldar);
        for (std::size_t i = 0; i + 2 < pLoc->bytes.size(); ++i) {
            if (pLoc->bytes[i] == ldar && pLoc->bytes[i + 2] == opReturn) {
                if (const auto reg = static_cast<std::int8_t>(pLoc->bytes[i + 1]); reg < 0) {
                    tbl.mFirstLocalReg = reg;
                    break;
                }
            }
        }
    }

    {
        std::string body = "function(c){ ";
        for (int i = 0; i < 18; ++i) {
            body += std::format("let v{}={};", i, i % 2 == 0 ? "true" : "false");
        }
        body += "return c ? v17 : v0; }";
        if (const auto pStars = probe(body, true)) {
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
    }

    {
        std::string src = "function(i){ const a = [";
        for (int i = 0; i < 270; ++i) {
            if (i > 0)
                src += ',';
            src += std::format("'s{}'", i);
        }
        src += "]; return '__after_270__'; }";
        if (const auto pW = probe(src)) {
            const auto& b = pW->bytes;
            if (const std::uint8_t ldaCst = *tbl.opcodeByte(SemanticOpcode::LdaConstant);
                b.size() >= 5 && b[b.size() - 1] == opReturn && b[b.size() - 4] == ldaCst) {
                tbl.mWidePrefix = b[b.size() - 5];
                registerOp(tbl.mWidePrefix, SemanticOpcode::Wide, {});
            }
        }

        if (const auto pEW = probe("function(){ return 100000; }"); pEW && pEW->bytes.size() == 7) {
            if (const std::uint8_t ldaSmi = *tbl.opcodeByte(SemanticOpcode::LdaSmi);
                pEW->bytes[1] == ldaSmi && pEW->bytes[6] == opReturn) {
                tbl.mExtraWidePrefix = pEW->bytes[0];
                registerOp(tbl.mExtraWidePrefix, SemanticOpcode::ExtraWide, {});
            }
        }

        if (const auto pWSmi = probe("function(){ return 1000; }"); pWSmi && pWSmi->bytes.size() == 5) {
            if (const std::uint8_t ldaSmi = *tbl.opcodeByte(SemanticOpcode::LdaSmi);
                pWSmi->bytes[1] == ldaSmi && pWSmi->bytes[4] == opReturn) {
                tbl.mWidePrefix = pWSmi->bytes[0];
                registerOp(tbl.mWidePrefix, SemanticOpcode::Wide, {});
            }
        }
    }

    auto probeFirstOp = [&](std::string_view                   expr,
                            SemanticOpcode                     sem,
                            std::initializer_list<OperandKind> ops,
                            std::size_t                        expectedTotalLen,
                            bool                               invoke = true) {
        if (const auto p = probe(expr, invoke);
            p && p->bytes.size() == expectedTotalLen && p->bytes.back() == opReturn) {
            registerOp(p->bytes[0], sem, ops);
        }
    };

    probeFirstOp("function(a){ return a.foo; }",
                 SemanticOpcode::GetNamedProperty,
                 {OperandKind::Reg, OperandKind::Idx, OperandKind::Idx},
                 5,
                 false);
    probeFirstOp("function(){ return __cl_glob__; }",
                 SemanticOpcode::LdaGlobal,
                 {OperandKind::Idx, OperandKind::Idx},
                 4,
                 false);
    probeFirstOp("function(){ return typeof __cl_glob__; }",
                 SemanticOpcode::LdaGlobalInsideTypeof,
                 {OperandKind::Idx, OperandKind::Idx},
                 5,
                 false);
    if (const auto p = probe("function(){ return typeof __cl_glob__; }", false);
        p && p->bytes.size() == 5 && p->bytes[4] == opReturn) {
        registerOp(p->bytes[3], SemanticOpcode::TypeOf, {});
    }

    if (const auto p = probe("function(a,b){ 'use strict'; a.foo = b; }", false); p && p->bytes.size() == 8) {
        registerOp(
                p->bytes[2], SemanticOpcode::SetNamedProperty, {OperandKind::Reg, OperandKind::Idx, OperandKind::Idx});
    }

    if (const auto p = probe("function(a){ return { k: a }; }", true); p && p->bytes.size() >= 9) {
        const std::uint8_t ldar = *tbl.opcodeByte(SemanticOpcode::Ldar);

        if (const std::size_t n = p->bytes.size(); p->bytes[n - 1] == opReturn && p->bytes[n - 3] == ldar &&
                                                   static_cast<std::int8_t>(p->bytes[n - 2]) == tbl.mFirstLocalReg &&
                                                   static_cast<std::int8_t>(p->bytes[n - 6]) == tbl.mFirstLocalReg) {
            registerOp(p->bytes[n - 7],
                       SemanticOpcode::DefineNamedOwnProperty,
                       {OperandKind::Reg, OperandKind::Idx, OperandKind::Idx});
        }
    }

    if (const auto p = probe("function(a,b){ return a[b]; }", false); p && p->bytes.size() == 6) {
        registerOp(p->bytes[2], SemanticOpcode::GetKeyedProperty, {OperandKind::Reg, OperandKind::Idx});
    }

    if (const auto p = probe("function(a,b,c){ 'use strict'; a[b] = c; }", false); p && p->bytes.size() == 8) {
        registerOp(
                p->bytes[2], SemanticOpcode::SetKeyedProperty, {OperandKind::Reg, OperandKind::Reg, OperandKind::Idx});
    }

    if (const auto p = probe("function(a){ 'use strict'; __cl_g__ = a; }", false); p && p->bytes.size() == 7) {
        registerOp(p->bytes[2], SemanticOpcode::StaGlobal, {OperandKind::Idx, OperandKind::Idx});
    }

    probeFirstOp("function(){ 'use strict'; return arguments; }", SemanticOpcode::CreateUnmappedArguments, {}, 2);
    probeFirstOp("function(){ return arguments; }", SemanticOpcode::CreateMappedArguments, {}, 2);
    probeFirstOp("function(...r){ return r; }", SemanticOpcode::CreateRestParameter, {}, 2);

    probeFirstOp("function(){ return {}; }", SemanticOpcode::CreateEmptyObjectLiteral, {}, 2);
    probeFirstOp("function(){ return []; }", SemanticOpcode::CreateEmptyArrayLiteral, {}, 2);
    probeFirstOp("function(){ return { a: 1, b: 2 }; }",
                 SemanticOpcode::CreateObjectLiteral,
                 {OperandKind::Idx, OperandKind::Idx, OperandKind::Flag8},
                 5);
    probeFirstOp("function(){ return [1, 2, 3]; }",
                 SemanticOpcode::CreateArrayLiteral,
                 {OperandKind::Idx, OperandKind::Idx, OperandKind::Flag8},
                 5);
    probeFirstOp("function(){ return /abc/g; }",
                 SemanticOpcode::CreateRegExpLiteral,
                 {OperandKind::Idx, OperandKind::Idx, OperandKind::Flag16},
                 6);
    probeFirstOp("function(){ return () => 1; }",
                 SemanticOpcode::CreateClosure,
                 {OperandKind::Idx, OperandKind::Idx, OperandKind::Flag8},
                 5);

    probeFirstOp("function(f){ return f(); }",
                 SemanticOpcode::CallUndefinedReceiver0,
                 {OperandKind::Reg, OperandKind::Idx},
                 4,
                 false);
    probeFirstOp("function(f,a){ return f(a); }",
                 SemanticOpcode::CallUndefinedReceiver1,
                 {OperandKind::Reg, OperandKind::Reg, OperandKind::Idx},
                 5,
                 false);
    probeFirstOp("function(f,a,b){ return f(a,b); }",
                 SemanticOpcode::CallUndefinedReceiver2,
                 {OperandKind::Reg, OperandKind::Reg, OperandKind::Reg, OperandKind::Idx},
                 6,
                 false);
    if (const auto p = probe("function(f,a,b,c){ return f(a,b,c); }", false); p && p->bytes.size() >= 6) {

        registerOp(p->bytes[p->bytes.size() - 6],
                   SemanticOpcode::CallUndefinedReceiver,
                   {OperandKind::Reg, OperandKind::RegList, OperandKind::RegCount, OperandKind::Idx});
    }
    if (const auto p = probe("function(o){ return o.m(); }", false); p && p->bytes.size() >= 8) {

        registerOp(p->bytes[p->bytes.size() - 5],
                   SemanticOpcode::CallProperty0,
                   {OperandKind::Reg, OperandKind::Reg, OperandKind::Idx});
    }
    if (const auto p = probe("function(o,a){ return o.m(a); }", false); p && p->bytes.size() >= 9) {
        registerOp(p->bytes[p->bytes.size() - 6],
                   SemanticOpcode::CallProperty1,
                   {OperandKind::Reg, OperandKind::Reg, OperandKind::Reg, OperandKind::Idx});
    }
    if (const auto p = probe("function(o,a,b){ return o.m(a,b); }", false); p && p->bytes.size() >= 10) {
        registerOp(p->bytes[p->bytes.size() - 7],
                   SemanticOpcode::CallProperty2,
                   {OperandKind::Reg, OperandKind::Reg, OperandKind::Reg, OperandKind::Reg, OperandKind::Idx});
    }
    if (const auto p = probe("function(o,a,b,c){ return o.m(a,b,c); }", false); p && p->bytes.size() >= 10) {
        registerOp(p->bytes[p->bytes.size() - 6],
                   SemanticOpcode::CallProperty,
                   {OperandKind::Reg, OperandKind::RegList, OperandKind::RegCount, OperandKind::Idx});
    }
    if (const auto p = probe("function(C,a){ return new C(a); }", false); p && p->bytes.size() >= 6) {
        registerOp(p->bytes[p->bytes.size() - 6],
                   SemanticOpcode::Construct,
                   {OperandKind::Reg, OperandKind::RegList, OperandKind::RegCount, OperandKind::Idx});
    }
    if (const auto p = probe("function(f,a){ return f(...a); }", false); p && p->bytes.size() >= 6) {
        registerOp(p->bytes[p->bytes.size() - 6],
                   SemanticOpcode::CallWithSpread,
                   {OperandKind::Reg, OperandKind::RegList, OperandKind::RegCount, OperandKind::Idx});
    }

    auto probeBinOp = [&](std::string_view expr, SemanticOpcode sem) {
        if (const auto p = probe(expr, false); p && p->bytes.back() == opReturn) {
            if (p->bytes.size() == 6) {
                registerOp(p->bytes[2], sem, {OperandKind::Reg, OperandKind::Idx});
            } else if (p->bytes.size() == 7) {
                registerOp(p->bytes[2], sem, {OperandKind::Reg, OperandKind::Idx, OperandKind::Flag8});
            }
        }
    };
    probeBinOp("function(a,b){ return a + b; }", SemanticOpcode::Add);
    probeBinOp("function(a,b){ return a - b; }", SemanticOpcode::Sub);
    probeBinOp("function(a,b){ return a * b; }", SemanticOpcode::Mul);
    probeBinOp("function(a,b){ return a / b; }", SemanticOpcode::Div);
    probeBinOp("function(a,b){ return a % b; }", SemanticOpcode::Mod);
    probeBinOp("function(a,b){ return a ** b; }", SemanticOpcode::Exp);
    probeBinOp("function(a,b){ return a | b; }", SemanticOpcode::BitwiseOr);
    probeBinOp("function(a,b){ return a ^ b; }", SemanticOpcode::BitwiseXor);
    probeBinOp("function(a,b){ return a & b; }", SemanticOpcode::BitwiseAnd);
    probeBinOp("function(a,b){ return a << b; }", SemanticOpcode::ShiftLeft);
    probeBinOp("function(a,b){ return a >> b; }", SemanticOpcode::ShiftRight);
    probeBinOp("function(a,b){ return a >>> b; }", SemanticOpcode::ShiftRightLogical);
    probeBinOp("function(a,b){ return a == b; }", SemanticOpcode::TestEqual);
    probeBinOp("function(a,b){ return a === b; }", SemanticOpcode::TestEqualStrict);
    probeBinOp("function(a,b){ return a < b; }", SemanticOpcode::TestLessThan);
    probeBinOp("function(a,b){ return a > b; }", SemanticOpcode::TestGreaterThan);
    probeBinOp("function(a,b){ return a <= b; }", SemanticOpcode::TestLessThanOrEqual);
    probeBinOp("function(a,b){ return a >= b; }", SemanticOpcode::TestGreaterThanOrEqual);
    probeBinOp("function(a,b){ return a instanceof b; }", SemanticOpcode::TestInstanceOf);
    probeBinOp("function(a,b){ return a in b; }", SemanticOpcode::TestIn);

    auto probeSmiOp = [&](std::string_view expr, SemanticOpcode sem) {
        if (const auto p = probe(expr, false);
            p && p->bytes.size() == 6 && p->bytes[3] == 3 && p->bytes[5] == opReturn) {
            registerOp(p->bytes[2], sem, {OperandKind::Imm, OperandKind::Idx});
        }
    };
    probeSmiOp("function(a){ return a + 3; }", SemanticOpcode::AddSmi);
    probeSmiOp("function(a){ return a - 3; }", SemanticOpcode::SubSmi);
    probeSmiOp("function(a){ return a * 3; }", SemanticOpcode::MulSmi);
    probeSmiOp("function(a){ return a / 3; }", SemanticOpcode::DivSmi);
    probeSmiOp("function(a){ return a % 3; }", SemanticOpcode::ModSmi);
    probeSmiOp("function(a){ return a | 3; }", SemanticOpcode::BitwiseOrSmi);
    probeSmiOp("function(a){ return a ^ 3; }", SemanticOpcode::BitwiseXorSmi);
    probeSmiOp("function(a){ return a & 3; }", SemanticOpcode::BitwiseAndSmi);
    probeSmiOp("function(a){ return a << 3; }", SemanticOpcode::ShiftLeftSmi);
    probeSmiOp("function(a){ return a >> 3; }", SemanticOpcode::ShiftRightSmi);
    probeSmiOp("function(a){ return a >>> 3; }", SemanticOpcode::ShiftRightLogicalSmi);

    if (const auto p = probe("function(a){ return -a; }", false); p && p->bytes.size() == 5) {
        registerOp(p->bytes[2], SemanticOpcode::Negate, {OperandKind::Idx});
    }
    if (const auto p = probe("function(a){ return ~a; }", false); p && p->bytes.size() == 5) {
        registerOp(p->bytes[2], SemanticOpcode::BitwiseNot, {OperandKind::Idx});
    }
    if (const auto p = probe("function(a){ return !a; }", false); p && p->bytes.size() == 4) {
        registerOp(p->bytes[2], SemanticOpcode::ToBooleanLogicalNot, {});
    }
    if (const auto p = probe("function(a){ return a === null; }", false); p && p->bytes.size() == 4) {
        registerOp(p->bytes[2], SemanticOpcode::TestNull, {});
    }
    if (const auto p = probe("function(a){ return a === undefined; }", false); p && p->bytes.size() == 4) {
        registerOp(p->bytes[2], SemanticOpcode::TestUndefined, {});
    }
    if (const auto p = probe("function(a){ throw a; }", false); p && p->bytes.size() >= 3) {
        registerOp(p->bytes[2], SemanticOpcode::Throw, {});
    }

    if (const auto p = probe("function(a){ if (a) return 1; return 2; }"); p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfToBooleanFalse, {OperandKind::UImm});
    }
    if (const auto p = probe("function(a){ if (!a) return 1; return 2; }"); p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfToBooleanTrue, {OperandKind::UImm});
    }
    if (const auto p = probe("function(a,b){ if (a === b) return 1; return 2; }"); p && p->bytes.size() >= 11) {

        const auto pos = p->bytes.size() - 8;
        if (p->bytes[pos + 1] == 4 || p->bytes[pos + 1] == 5) {
            registerOp(p->bytes[pos], SemanticOpcode::JumpIfFalse, {OperandKind::UImm});
        }
    }
    if (const auto p = probe("function(a,b){ if (!(a === b)) return 1; return 2; }"); p && p->bytes.size() >= 11) {
        const auto pos = p->bytes.size() - 8;
        if (p->bytes[pos + 1] == 4 || p->bytes[pos + 1] == 5) {
            registerOp(p->bytes[pos], SemanticOpcode::JumpIfTrue, {OperandKind::UImm});
        }
    }
    if (const auto p = probe("function(a){ if (a === null) return 1; return 2; }"); p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfNotNull, {OperandKind::UImm});
    }
    if (const auto p = probe("function(a){ if (a !== null) return 1; return 2; }"); p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfNull, {OperandKind::UImm});
    }
    if (const auto p = probe("function(a){ if (a === undefined) return 1; return 2; }"); p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfNotUndefined, {OperandKind::UImm});
    }
    if (const auto p = probe("function(a){ if (a !== undefined) return 1; return 2; }"); p && p->bytes.size() == 10) {
        registerOp(p->bytes[2], SemanticOpcode::JumpIfUndefined, {OperandKind::UImm});
    }

    if (const auto p = probe("function(a){ let r = 0; if (a) { r = 1; } else { r = 2; } return r; }", true);
        p && p->bytes.size() >= 10) {
        const auto&        b      = p->bytes;
        const std::size_t  n      = b.size();
        const std::uint8_t ldaSmi = *tbl.opcodeByte(SemanticOpcode::LdaSmi);
        const std::uint8_t ldar   = *tbl.opcodeByte(SemanticOpcode::Ldar);

        if (const auto star0 = tbl.opcodeByte(SemanticOpcode::Star0);
            star0 && b[n - 1] == opReturn && b[n - 3] == ldar && b[n - 4] == *star0 && b[n - 5] == 2 &&
            b[n - 6] == ldaSmi && b[n - 7] == 5) {
            registerOp(b[n - 8], SemanticOpcode::Jump, {OperandKind::UImm});
        }
    }

    if (const auto p = probe("function(a){ while (a) { a = a - 1; } return a; }"); p && p->bytes.size() >= 14) {

        const auto jlPos = p->bytes.size() - 7;
        if (p->bytes[jlPos + 1] > 4 && p->bytes[jlPos + 1] <= jlPos) {
            registerOp(
                    p->bytes[jlPos], SemanticOpcode::JumpLoop, {OperandKind::UImm, OperandKind::Imm, OperandKind::Idx});
        }
    }

    if (const auto p = probe("function(a){ switch(a){ case 0: return 1; case 1: return 2; case 2: return 3; } }");
        p && p->bytes.size() >= 8) {

        if (p->bytes[4] == 3 && p->bytes[5] == 0) {
            registerOp(p->bytes[2],
                       SemanticOpcode::SwitchOnSmiNoFeedback,
                       {OperandKind::Idx, OperandKind::UImm, OperandKind::Imm});
        }
    }

    if (const auto p = probe("function(){ debugger; }", false); p && p->bytes.size() == 3 && p->bytes[2] == opReturn) {
        registerOp(p->bytes[0], SemanticOpcode::Debugger, {});
    }

    if (const auto p = probe("function(f,a,b,c){ return f(a,b,c); }", false); p && p->bytes.size() >= 12) {
        const std::int8_t regA0 = static_cast<std::int8_t>(tbl.paramRegister(1));
        const std::int8_t regA1 = static_cast<std::int8_t>(tbl.paramRegister(2));
        const std::int8_t regA2 = static_cast<std::int8_t>(tbl.paramRegister(3));
        for (std::size_t i = 0; i + 8 < p->bytes.size(); ++i) {
            if (static_cast<std::int8_t>(p->bytes[i + 1]) == regA0 && p->bytes[i + 3] == p->bytes[i] &&
                static_cast<std::int8_t>(p->bytes[i + 4]) == regA1 && p->bytes[i + 6] == p->bytes[i] &&
                static_cast<std::int8_t>(p->bytes[i + 7]) == regA2) {
                registerOp(p->bytes[i], SemanticOpcode::Mov, {OperandKind::Reg, OperandKind::RegOut});
                break;
            }
        }
    }

    if (const auto p = probe("function(a){ a++; return a; }", false); p && p->bytes.size() >= 7) {

        if (p->bytes[0] == *tbl.opcodeByte(SemanticOpcode::Ldar) && p->bytes.size() == 7) {
            registerOp(p->bytes[2], SemanticOpcode::Inc, {OperandKind::Idx});
        }
    }
    if (const auto p = probe("function(a){ a--; return a; }", false); p && p->bytes.size() == 7) {
        if (p->bytes[0] == *tbl.opcodeByte(SemanticOpcode::Ldar)) {
            registerOp(p->bytes[2], SemanticOpcode::Dec, {OperandKind::Idx});
        }
    }

    if (const auto pInner = probe("(function(){ let x = 1; return function(){ return x; }; })()");
        pInner && pInner->bytes.size() == 3 && pInner->bytes[2] == opReturn) {
        registerOp(pInner->bytes[0], SemanticOpcode::LdaCurrentContextSlot, {OperandKind::Idx});
    }
    if (const auto pInnerConst = probe("(function(){ const x = 1; return function(){ return x; }; })()");
        pInnerConst && pInnerConst->bytes.size() == 3 && pInnerConst->bytes[2] == opReturn &&
        pInnerConst->bytes[0] != tbl.opcodeByte(SemanticOpcode::LdaCurrentContextSlot).value_or(0xFF)) {
        registerOp(pInnerConst->bytes[0], SemanticOpcode::LdaImmutableCurrentContextSlot, {OperandKind::Idx});
    }
    if (const auto pInnerSet = probe("(function(){ let x = 1; return function(v){ x = v; return x; }; })()", false);
        pInnerSet && pInnerSet->bytes.size() == 5 && pInnerSet->bytes[4] == opReturn &&
        pInnerSet->bytes[0] == *tbl.opcodeByte(SemanticOpcode::Ldar)) {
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
            if (const auto p = probe("function(f, a){ return f(...a, 0); }", false); p && p->bytes.size() >= 5) {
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
                const std::int32_t rawLen =
                        V8AbiLayout::isHeapObject(nativeCtx) ? abi.readFixedArrayLength(nativeCtx) : 0;
                if (candIdx > 0 && rawLen > candIdx && rawLen <= 4096) {
                    std::int32_t verifiedBaseOff = -1;
                    for (const std::int32_t baseOff: {2 * tagged, tagged, 0}) {
                        if (abi.readTaggedMain(nativeCtx, baseOff + candIdx * tagged) == reflectApplyAddr) {
                            verifiedBaseOff = baseOff;
                            break;
                        }
                    }
                    if (verifiedBaseOff >= 0) {
                        registerOp(candOp,
                                   SemanticOpcode::CallJSRuntime,
                                   {OperandKind::NativeContextIndex, OperandKind::RegList, OperandKind::RegCount});
                        tbl.mReflectApplyContextIndex = candIdx;
                        for (std::int32_t idx = 0; idx < rawLen; ++idx) {
                            if (abi.readTaggedMain(nativeCtx, verifiedBaseOff + idx * tagged) == arrayFnAddr) {
                                tbl.mArrayFunctionContextIndex = idx;
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    if (const auto p = probe("async function(x){ return await x; }", false); p && p->bytes.size() >= 6) {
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
                 SemanticOpcode::GetNamedProperty,
                 SemanticOpcode::SetNamedProperty,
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
            if (size < 3 * 160) {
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
                for (std::size_t stride = static_cast<std::size_t>(maxKnownOp) + 1; stride <= 255; ++stride) {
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

            for (std::size_t off = 0; off + 3 * (static_cast<std::size_t>(maxKnownOp) + 1) <= size; ++off) {
                if (const std::size_t base0 = off + static_cast<std::size_t>(first.op) * 3;
                    data[base0] != first.s1 || data[base0 + 1] != first.s2 || data[base0 + 2] != first.s4) {
                    continue;
                }
                bool allMatch = true;
                for (std::size_t ci = 1; ci < constraints.size(); ++ci) {
                    const std::size_t p = off + static_cast<std::size_t>(constraints[ci].op) * 3;
                    if (data[p] != constraints[ci].s1 || data[p + 1] != constraints[ci].s2 ||
                        data[p + 2] != constraints[ci].s4) {
                        allMatch = false;
                        break;
                    }
                }
                if (!allMatch) {
                    continue;
                }
                std::size_t count = static_cast<std::size_t>(maxKnownOp) + 1;
                while (count < 255 && off + (count + 1) * 3 <= size &&
                       IsValidIgnitionSizeTriplet(
                               data[off + count * 3], data[off + count * 3 + 1], data[off + count * 3 + 2])) {
                    ++count;
                }
                for (std::size_t op = 0; op < count; ++op) {
                    applyDiscoveredSize(op, data[off + op * 3], data[off + op * 3 + 1], data[off + op * 3 + 2]);
                }
                tbl.mHasCompleteSizeTable = true;
                break;
            }
            if (tbl.mHasCompleteSizeTable) {
                break;
            }
        }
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
    const auto                 pVerify     = probe(kVerifyExpr, true);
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
