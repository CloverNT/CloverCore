#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Shim/Internal.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <Mortis/Process.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #include <Windows.h>
    #include <llvm/Demangle/Demangle.h>
#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
    #include <cxxabi.h>
    #include <dlfcn.h>
#endif

namespace CloverNT::Shim {

UnresolvedSymbolException::UnresolvedSymbolException(std::string moduleName, std::string symbol, std::string demangled)
    : Exception(MakeError(ErrorCategory::DynamicLibrary,
                          CommonErrorCode::NotFound,
                          std::format("unresolved symbol in '{}': {}",
                                      moduleName.empty() ? "<module>" : moduleName,
                                      demangled.empty() ? symbol : demangled)),
                StackTrace::capture(1)),
      mModuleName(std::move(moduleName)),
      mSymbol(std::move(symbol)),
      mDemangled(std::move(demangled)) {}

} // namespace CloverNT::Shim

namespace CloverNT::Core::Shim {

namespace {

    auto GetLogger() -> Logger& {
        return Core::CoreLogger();
    }

    [[nodiscard]] auto BaseFileName(std::string_view path) noexcept -> std::string_view {
        if (const auto pos = path.find_last_of("/\\"); pos != std::string_view::npos) {
            path.remove_prefix(pos + 1);
        }
        return path;
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    [[nodiscard]] auto UndecorateMsvc(const std::string_view symbol, const llvm::MSDemangleFlags flags) -> std::string {
        if (symbol.empty() || symbol.front() != '?') {
            return std::string(symbol);
        }
        if (char* decoded = llvm::microsoftDemangle(symbol, nullptr, nullptr, flags); decoded != nullptr) {
            std::string out(decoded);
            std::free(decoded);
            return out;
        }
        return std::string(symbol);
    }
#endif

    [[nodiscard]] auto DemangleForCanonical(const std::string_view symbol) -> std::string {
#if defined(CloverNT_SYSTEM_WINDOWS)
        if (!symbol.empty() && symbol.front() == '?') {
            constexpr auto kFlags =
                    static_cast<llvm::MSDemangleFlags>(llvm::MSDF_NoAccessSpecifier | llvm::MSDF_NoMemberType);
            return UndecorateMsvc(symbol, kFlags);
        }
#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
        const std::string_view candidate = symbol.starts_with("__Z") ? symbol.substr(1) : symbol;
        if (candidate.starts_with("_Z")) {
            int               status = 0;
            const std::string input(candidate);
            if (char* decoded = abi::__cxa_demangle(input.c_str(), nullptr, nullptr, &status); decoded != nullptr) {
                std::string out(decoded);
                std::free(decoded);
                return out;
            }
        }
#endif
        return std::string(symbol);
    }

    struct Token {
        enum class Kind : std::uint8_t { Ident, Punct };
        Kind        kind{Kind::Ident};
        std::string text;
    };

    [[nodiscard]] bool IsIdentChar(const char c) noexcept {
        const auto uc = static_cast<unsigned char>(c);
        return std::isalnum(uc) != 0 || c == '_' || c == '$';
    }

    [[nodiscard]] auto TokenizeSignature(const std::string_view input) -> std::vector<Token> {
        std::vector<Token> tokens;
        std::size_t        i = 0;
        while (i < input.size()) {
            const char c = input[i];
            if (std::isspace(static_cast<unsigned char>(c)) != 0) {
                ++i;
                continue;
            }
            if (IsIdentChar(c)) {
                const std::size_t start = i;
                while (i < input.size() && IsIdentChar(input[i])) {
                    ++i;
                }
                tokens.push_back(Token{Token::Kind::Ident, std::string(input.substr(start, i - start))});
                continue;
            }
            if (c == ':' && i + 1 < input.size() && input[i + 1] == ':') {
                tokens.push_back(Token{Token::Kind::Punct, "::"});
                i += 2;
                continue;
            }
            if (c == '&' && i + 1 < input.size() && input[i + 1] == '&') {
                tokens.push_back(Token{Token::Kind::Punct, "&&"});
                i += 2;
                continue;
            }
            tokens.push_back(Token{Token::Kind::Punct, std::string(1, c)});
            ++i;
        }
        return tokens;
    }

    [[nodiscard]] bool IsNoiseKeyword(const std::string_view word) noexcept {
        return word == "class" || word == "struct" || word == "enum" || word == "union" || word == "__ptr64" ||
               word == "__ptr32" || word == "__cdecl" || word == "__fastcall" || word == "__stdcall" ||
               word == "__thiscall" || word == "__vectorcall" || word == "__restrict" || word == "restrict";
    }

    [[nodiscard]] bool IsIdent(const Token& tok, const std::string_view expected) noexcept {
        return tok.kind == Token::Kind::Ident && tok.text == expected;
    }

    [[nodiscard]] bool IsPunct(const Token& tok, const std::string_view expected) noexcept {
        return tok.kind == Token::Kind::Punct && tok.text == expected;
    }

    [[nodiscard]] auto StripOuterReturnType(const std::string_view sig) noexcept -> std::string_view {
        int         angleDepth = 0;
        std::size_t openParen  = std::string_view::npos;
        for (std::size_t i = 0; i < sig.size(); ++i) {
            if (sig[i] == '<') {
                ++angleDepth;
            } else if (sig[i] == '>' && angleDepth > 0) {
                --angleDepth;
            } else if (sig[i] == '(' && angleDepth == 0) {
                openParen = i;
                break;
            }
        }
        if (openParen == std::string_view::npos || openParen == 0) {
            return sig;
        }

        std::size_t pos = openParen;
        while (pos > 0 && std::isspace(static_cast<unsigned char>(sig[pos - 1])) != 0) {
            --pos;
        }
        while (pos > 0) {
            if (sig[pos - 1] == '>') {
                int depth = 1;
                --pos;
                while (pos > 0 && depth > 0) {
                    --pos;
                    if (sig[pos] == '>') {
                        ++depth;
                    } else if (sig[pos] == '<') {
                        --depth;
                    }
                }
                while (pos > 0 && std::isspace(static_cast<unsigned char>(sig[pos - 1])) != 0) {
                    --pos;
                }
            }
            const std::size_t identEnd = pos;
            while (pos > 0 && (IsIdentChar(sig[pos - 1]) || sig[pos - 1] == '~')) {
                --pos;
            }
            if (pos == identEnd) {
                const std::size_t punctEnd = pos;
                while (pos > 0 && (sig[pos - 1] == '=' || sig[pos - 1] == '!' || sig[pos - 1] == '+' ||
                                   sig[pos - 1] == '-' || sig[pos - 1] == '[' || sig[pos - 1] == ']')) {
                    --pos;
                }
                if (pos == punctEnd) {
                    break;
                }
                while (pos > 0 && std::isspace(static_cast<unsigned char>(sig[pos - 1])) != 0) {
                    --pos;
                }
                if (pos >= 8 && sig.substr(pos - 8, 8) == "operator") {
                    pos -= 8;
                } else {
                    pos = punctEnd;
                    break;
                }
            }
            while (pos > 0 && std::isspace(static_cast<unsigned char>(sig[pos - 1])) != 0) {
                --pos;
            }
            if (pos >= 2 && sig[pos - 2] == ':' && sig[pos - 1] == ':') {
                pos -= 2;
                while (pos > 0 && std::isspace(static_cast<unsigned char>(sig[pos - 1])) != 0) {
                    --pos;
                }
                continue;
            }
            break;
        }

        if (pos > 0 && pos < openParen) {
            return sig.substr(pos);
        }
        return sig;
    }

    [[nodiscard]] auto NormalizeSignatureString(const std::string_view rawSig) -> std::string {
        auto rawTokens = TokenizeSignature(StripOuterReturnType(rawSig));
        if (rawTokens.empty()) {
            return {};
        }

        std::vector<Token> cleaned;
        cleaned.reserve(rawTokens.size());
        for (std::size_t i = 0; i < rawTokens.size(); ++i) {
            if (rawTokens[i].kind == Token::Kind::Ident && IsNoiseKeyword(rawTokens[i].text)) {
                continue;
            }
            if (i + 3 < rawTokens.size() && IsIdent(rawTokens[i], "std") && IsPunct(rawTokens[i + 1], "::") &&
                (IsIdent(rawTokens[i + 2], "__Cr") || IsIdent(rawTokens[i + 2], "__1")) &&
                IsPunct(rawTokens[i + 3], "::")) {
                cleaned.push_back(Token{.kind = Token::Kind::Ident, .text = "std"});
                cleaned.push_back(Token{.kind = Token::Kind::Punct, .text = "::"});
                i += 3;
                continue;
            }
            if (i + 2 < rawTokens.size() && IsIdent(rawTokens[i], "std") && IsPunct(rawTokens[i + 1], "::") &&
                rawTokens[i + 2].kind == Token::Kind::Ident &&
                (rawTokens[i + 2].text == "uint8_t" || rawTokens[i + 2].text == "int8_t" ||
                 rawTokens[i + 2].text == "uint16_t" || rawTokens[i + 2].text == "int16_t" ||
                 rawTokens[i + 2].text == "uint32_t" || rawTokens[i + 2].text == "int32_t" ||
                 rawTokens[i + 2].text == "uint64_t" || rawTokens[i + 2].text == "int64_t" ||
                 rawTokens[i + 2].text == "size_t" || rawTokens[i + 2].text == "ptrdiff_t" ||
                 rawTokens[i + 2].text == "uintptr_t" || rawTokens[i + 2].text == "intptr_t")) {
                i += 1;
                continue;
            }
            cleaned.push_back(std::move(rawTokens[i]));
        }

        std::vector<Token> typed;
        typed.reserve(cleaned.size());
        for (std::size_t i = 0; i < cleaned.size(); ++i) {
            const auto& cur = cleaned[i];
            if (cur.kind == Token::Kind::Ident) {
                if (cur.text == "unsigned") {
                    if (i + 2 < cleaned.size() && IsIdent(cleaned[i + 1], "long") && IsIdent(cleaned[i + 2], "long")) {
                        if (i + 3 < cleaned.size() && IsIdent(cleaned[i + 3], "int")) {
                            ++i;
                        }
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint64"});
                        i += 2;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "__int64")) {
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint64"});
                        ++i;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "long")) {
                        if (i + 2 < cleaned.size() && IsIdent(cleaned[i + 2], "int")) {
                            ++i;
                        }
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint64"});
                        ++i;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "short")) {
                        if (i + 2 < cleaned.size() && IsIdent(cleaned[i + 2], "int")) {
                            ++i;
                        }
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint16"});
                        ++i;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "int")) {
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint32"});
                        ++i;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "char")) {
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint8"});
                        ++i;
                        continue;
                    }
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint32"});
                    continue;
                }
                if (cur.text == "signed") {
                    if (i + 2 < cleaned.size() && IsIdent(cleaned[i + 1], "long") && IsIdent(cleaned[i + 2], "long")) {
                        if (i + 3 < cleaned.size() && IsIdent(cleaned[i + 3], "int")) {
                            ++i;
                        }
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int64"});
                        i += 2;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "__int64")) {
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int64"});
                        ++i;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "long")) {
                        if (i + 2 < cleaned.size() && IsIdent(cleaned[i + 2], "int")) {
                            ++i;
                        }
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int64"});
                        ++i;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "short")) {
                        if (i + 2 < cleaned.size() && IsIdent(cleaned[i + 2], "int")) {
                            ++i;
                        }
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int16"});
                        ++i;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "int")) {
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int"});
                        ++i;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "char")) {
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int8"});
                        ++i;
                        continue;
                    }
                }
                if (cur.text == "long") {
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "double")) {
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "long_double"});
                        ++i;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "long")) {
                        if (i + 2 < cleaned.size() && IsIdent(cleaned[i + 2], "int")) {
                            ++i;
                        }
                        typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int64"});
                        ++i;
                        continue;
                    }
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "int")) {
                        ++i;
                    }
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int64"});
                    continue;
                }
                if (cur.text == "short") {
                    if (i + 1 < cleaned.size() && IsIdent(cleaned[i + 1], "int")) {
                        ++i;
                    }
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int16"});
                    continue;
                }
                if (cur.text == "__int64" || cur.text == "int64_t" || cur.text == "ptrdiff_t" ||
                    cur.text == "intptr_t") {
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int64"});
                    continue;
                }
                if (cur.text == "uint64_t" || cur.text == "size_t" || cur.text == "uintptr_t") {
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint64"});
                    continue;
                }
                if (cur.text == "uint32_t") {
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint32"});
                    continue;
                }
                if (cur.text == "int32_t") {
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int"});
                    continue;
                }
                if (cur.text == "uint16_t") {
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint16"});
                    continue;
                }
                if (cur.text == "int16_t") {
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int16"});
                    continue;
                }
                if (cur.text == "uint8_t") {
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "uint8"});
                    continue;
                }
                if (cur.text == "int8_t") {
                    typed.push_back(Token{.kind = Token::Kind::Ident, .text = "int8"});
                    continue;
                }
            }
            typed.push_back(cur);
        }

        for (std::size_t i = 0; i < typed.size(); ++i) {
            if (!IsIdent(typed[i], "const")) {
                continue;
            }
            const bool atTypeStart =
                    i == 0 || (typed[i - 1].kind == Token::Kind::Punct &&
                               (typed[i - 1].text == "(" || typed[i - 1].text == "," || typed[i - 1].text == "<"));
            if (!atTypeStart || i + 1 >= typed.size() || typed[i + 1].kind != Token::Kind::Ident) {
                continue;
            }
            std::size_t end = i + 1;
            while (end < typed.size()) {
                if (typed[end].kind == Token::Kind::Ident) {
                    ++end;
                    if (end < typed.size() && IsPunct(typed[end], "::")) {
                        ++end;
                        continue;
                    }
                    if (end < typed.size() && IsPunct(typed[end], "<")) {
                        int depth = 1;
                        ++end;
                        while (end < typed.size() && depth > 0) {
                            if (IsPunct(typed[end], "<")) {
                                ++depth;
                            } else if (IsPunct(typed[end], ">")) {
                                --depth;
                            }
                            ++end;
                        }
                    }
                    break;
                }
                break;
            }
            if (end > i + 1) {
                Token constTok = std::move(typed[i]);
                typed.erase(typed.begin() + static_cast<std::ptrdiff_t>(i));
                typed.insert(typed.begin() + static_cast<std::ptrdiff_t>(end - 1), std::move(constTok));
            }
        }

        std::vector<Token> finalTokens;
        finalTokens.reserve(typed.size());
        for (std::size_t i = 0; i < typed.size(); ++i) {
            if (i + 2 < typed.size() && IsPunct(typed[i], "(") && IsIdent(typed[i + 1], "void") &&
                IsPunct(typed[i + 2], ")")) {
                finalTokens.push_back(Token{.kind = Token::Kind::Punct, .text = "("});
                finalTokens.push_back(Token{.kind = Token::Kind::Punct, .text = ")"});
                i += 2;
                continue;
            }
            finalTokens.push_back(std::move(typed[i]));
        }

        std::string out;
        for (std::size_t i = 0; i < finalTokens.size(); ++i) {
            if (i > 0 && finalTokens[i - 1].kind == Token::Kind::Ident && finalTokens[i].kind == Token::Kind::Ident) {
                out.push_back(' ');
            }
            out += finalTokens[i].text;
        }
        return out;
    }

    [[nodiscard]] auto ExtractQualifiedName(const std::string_view canonicalSig) -> std::string_view {
        int angleDepth = 0;
        for (std::size_t i = 0; i < canonicalSig.size(); ++i) {
            if (canonicalSig[i] == '<') {
                ++angleDepth;
            } else if (canonicalSig[i] == '>' && angleDepth > 0) {
                --angleDepth;
            } else if (canonicalSig[i] == '(' && angleDepth == 0) {
                return canonicalSig.substr(0, i);
            }
        }
        return canonicalSig;
    }

    struct ExportRecord {
        void*       address{};
        std::string rawSymbol;
    };

    struct AdapterEntry {
        std::string                    fromKey;
        std::string                    toSymbol;
        std::string                    toKey;
        CloverNT::Shim::AdapterBuilder builder{};
    };

    struct IndexedModuleStamp {
        std::uintptr_t base{};
        std::size_t    size{};

        bool operator==(const IndexedModuleStamp&) const noexcept = default;
    };

    struct PreparedExport {
        std::string raw;
        std::string canonical;
        void*       address{};
    };

    struct PreparedModuleExports {
        std::string                 key;
        IndexedModuleStamp          stamp;
        std::vector<PreparedExport> exports;
    };

    [[nodiscard]] auto FindHostModule(const std::string_view moduleQuery) -> std::optional<Mortis::Module> {
#if defined(CloverNT_SYSTEM_WINDOWS)
        using ModuleBaseFn = CloverAddress(CloverNT_KERNEL_CALL*)(const char*);
        using ModuleSizeFn = std::size_t(CloverNT_KERNEL_CALL*)(const char*);
        const auto baseFn  = reinterpret_cast<ModuleBaseFn>(Host::ResolveHostSymbol("CloverModuleBase"));
        const auto sizeFn  = reinterpret_cast<ModuleSizeFn>(Host::ResolveHostSymbol("CloverModuleSize"));
        if (baseFn != nullptr && sizeFn != nullptr) {
            const std::string query(moduleQuery);
            const auto        base = baseFn(query.c_str());
            if (base == 0) {
                return std::nullopt;
            }
            const auto size = sizeFn(query.c_str());
            if (size == 0) {
                return std::nullopt;
            }
            return Mortis::Module(query.empty() ? std::string("<main>") : query, base, size);
        }
#endif
        return Mortis::Process::FindModule(moduleQuery);
    }

    struct RegistryState {
        std::mutex                                         mutex;
        std::once_flag                                     builtinRulesOnce;
        bool                                               exportsIndexed{};
        Utils::StringMap<IndexedModuleStamp>               indexedModules;
        Utils::StringMap<void*>                            rawExports;
        Utils::StringMap<ExportRecord>                     canonicalExports;
        Utils::StringMap<void*>                            syntheticRaw;
        Utils::StringMap<ExportRecord>                     syntheticCanonical;
        Utils::StringMap<std::vector<std::string>>         aliasGroups;
        Utils::StringMap<std::vector<AdapterEntry>>        adaptersByFrom;
        Utils::StringMap<CloverNT::Shim::ResolutionResult> adapterCache;

        void commitExportLocked(std::string raw, std::string canonical, void* const address, const bool synthetic) {
            if (raw.empty() || address == nullptr) {
                return;
            }
            if (synthetic) {
                syntheticRaw[raw] = address;
                if (!canonical.empty()) {
                    syntheticCanonical[std::move(canonical)] = ExportRecord{
                            .address   = address,
                            .rawSymbol = std::move(raw),
                    };
                }
                adapterCache.clear();
                return;
            }

            rawExports.insert_or_assign(raw, address);
            if (!canonical.empty()) {
                canonicalExports.insert_or_assign(std::move(canonical),
                                                  ExportRecord{
                                                          .address   = address,
                                                          .rawSymbol = std::move(raw),
                                                  });
            }
        }

        void insertExportLocked(const std::string_view rawSym, void* const address, const bool synthetic) {
            if (rawSym.empty() || address == nullptr) {
                return;
            }
            std::string raw(rawSym);
            std::string canonical = CloverNT::Shim::Canonicalize(rawSym);
            commitExportLocked(std::move(raw), std::move(canonical), address, synthetic);
        }

        auto refreshHostExports(const bool onlyIfUnindexed) -> bool {
            if (onlyIfUnindexed) {
                std::lock_guard lock(mutex);
                if (exportsIndexed) {
                    return false;
                }
            }

            std::vector<std::pair<std::string, Mortis::Module>> candidates;
            const auto                                          collect = [&](const std::string_view moduleQuery) {
                if (auto mod = FindHostModule(moduleQuery); mod) {
                    std::string key = mod->name().empty() ? std::string("<main>") : mod->name();
                    candidates.emplace_back(std::move(key), std::move(*mod));
                }
            };
#if defined(CloverNT_SYSTEM_WINDOWS)
            collect("QQNT.dll");
            collect(""); // Main executable (QQ.exe -> uv_* exports)
#elif defined(CloverNT_SYSTEM_MACOS)
            collect("QQNT");
            collect("Electron Framework");
            collect(""); // Main executable (QQ)
#else
            collect(""); // Main executable (qq -> v8/node/uv exports)
#endif

            std::vector<std::pair<std::string, Mortis::Module>> pending;
            {
                std::lock_guard lock(mutex);
                if (onlyIfUnindexed && exportsIndexed) {
                    return false;
                }
                for (auto& [key, mod]: candidates) {
                    const IndexedModuleStamp stamp{.base = mod.base(), .size = mod.size()};
                    if (const auto it = indexedModules.find(key); it == indexedModules.end() || it->second != stamp) {
                        pending.emplace_back(std::move(key), std::move(mod));
                    }
                }
                if (pending.empty()) {
                    exportsIndexed = true;
                    return false;
                }
            }

            std::vector<PreparedModuleExports> prepared;
            prepared.reserve(pending.size());
            for (const auto& [key, mod]: pending) {
                PreparedModuleExports entry{
                        .key   = key,
                        .stamp = IndexedModuleStamp{.base = mod.base(), .size = mod.size()},
                };
                for (const auto& [sym, addr]: mod.enumerateExports()) {
                    if (addr != 0 && IsManagedSymbol(sym)) {
                        entry.exports.push_back(PreparedExport{
                                .raw       = sym,
                                .canonical = CloverNT::Shim::Canonicalize(sym),
                                .address   = reinterpret_cast<void*>(addr),
                        });
                    }
                }
                prepared.push_back(std::move(entry));
            }

            std::lock_guard lock(mutex);
            bool            changed = false;
            for (auto& modExports: prepared) {
                if (const auto it = indexedModules.find(modExports.key);
                    it != indexedModules.end() && it->second == modExports.stamp) {
                    continue;
                }
                indexedModules.insert_or_assign(modExports.key, modExports.stamp);
                for (auto& exp: modExports.exports) {
                    commitExportLocked(std::move(exp.raw), std::move(exp.canonical), exp.address, false);
                }
                changed = true;
            }
            exportsIndexed = true;
            if (changed) {
                adapterCache.clear();
            }
            return changed;
        }

        [[nodiscard]] auto findDirectLocked(const std::string_view symbol, const std::string_view canonicalKey) const
                -> CloverNT::Shim::ResolutionResult {
            if (const auto it = syntheticRaw.find(symbol); it != syntheticRaw.end()) {
                return {.address       = it->second,
                        .kind          = CloverNT::Shim::ResolutionKind::Direct,
                        .matchedSymbol = it->first};
            }
            if (!canonicalKey.empty()) {
                if (const auto it = syntheticCanonical.find(canonicalKey); it != syntheticCanonical.end()) {
                    return {.address       = it->second.address,
                            .kind          = CloverNT::Shim::ResolutionKind::Direct,
                            .matchedSymbol = it->second.rawSymbol};
                }
            }
            if (const auto it = rawExports.find(symbol); it != rawExports.end()) {
                return {.address       = it->second,
                        .kind          = CloverNT::Shim::ResolutionKind::Direct,
                        .matchedSymbol = it->first};
            }
#if defined(CloverNT_SYSTEM_MACOS)
            if (symbol.starts_with("_Z") || symbol.starts_with("uv_") || symbol.starts_with("napi_") ||
                symbol.starts_with("node_")) {
                const std::string symStr(symbol);
                if (void* const proc = ::dlsym(RTLD_DEFAULT, symStr.c_str()); proc != nullptr) {
                    return {.address = proc, .kind = ::CloverNT::Shim::ResolutionKind::Direct, .matchedSymbol = symStr};
                }
            }
#elif defined(CloverNT_SYSTEM_LINUX)
            if (symbol.starts_with("_Z") || symbol.starts_with("uv_") || symbol.starts_with("napi_") ||
                symbol.starts_with("node_")) {
                const std::string symStr(symbol);
                if (void* const mainHandle = ::dlopen(nullptr, RTLD_NOW | RTLD_NOLOAD); mainHandle != nullptr) {
                    void* const proc = ::dlsym(mainHandle, symStr.c_str());
                    ::dlclose(mainHandle);
                    if (proc != nullptr) {
                        return {.address       = proc,
                                .kind          = ::CloverNT::Shim::ResolutionKind::Direct,
                                .matchedSymbol = symStr};
                    }
                }
            }
#endif
            if (!canonicalKey.empty()) {
                if (const auto it = canonicalExports.find(canonicalKey); it != canonicalExports.end()) {
                    return {.address       = it->second.address,
                            .kind          = CloverNT::Shim::ResolutionKind::Direct,
                            .matchedSymbol = it->second.rawSymbol};
                }
            }
            return {};
        }

        [[nodiscard]] auto lookupImplLocked(const std::string_view    symbol,
                                            std::vector<std::string>& visitedKeys,
                                            const int                 depth) -> CloverNT::Shim::ResolutionResult {
            if (symbol.empty() || depth > 4) {
                return {};
            }
            const std::string canonicalKey = CloverNT::Shim::Canonicalize(symbol);
            const std::string visitToken   = canonicalKey.empty() ? std::string(symbol) : canonicalKey;

            if (auto direct = findDirectLocked(symbol, canonicalKey); direct) {
                return direct;
            }

            if (std::ranges::find(visitedKeys, visitToken) != visitedKeys.end()) {
                return {};
            }
            visitedKeys.push_back(visitToken);

            for (const std::string_view keyCandidate: {symbol, std::string_view{canonicalKey}}) {
                if (keyCandidate.empty()) {
                    continue;
                }
                const auto groupIt = aliasGroups.find(keyCandidate);
                if (groupIt == aliasGroups.end()) {
                    continue;
                }
                for (const auto& peer: groupIt->second) {
                    const std::string peerCanonical = CloverNT::Shim::Canonicalize(peer);
                    if (auto hit = findDirectLocked(peer, peerCanonical); hit) {
                        hit.kind = CloverNT::Shim::ResolutionKind::Alias;
                        return hit;
                    }
                }
            }

            if (const auto cacheIt = adapterCache.find(visitToken); cacheIt != adapterCache.end()) {
                return cacheIt->second;
            }

            for (const std::string_view keyCandidate: {symbol, std::string_view{canonicalKey}}) {
                if (keyCandidate.empty()) {
                    continue;
                }
                const auto adIt = adaptersByFrom.find(keyCandidate);
                if (adIt == adaptersByFrom.end()) {
                    continue;
                }
                for (const auto& entry: adIt->second) {
                    if (entry.builder == nullptr) {
                        continue;
                    }
                    auto targetRes = lookupImplLocked(entry.toSymbol, visitedKeys, depth + 1);
                    if (!targetRes) {
                        continue;
                    }
                    if (void* const thunk = entry.builder(targetRes.address); thunk != nullptr) {
                        CloverNT::Shim::ResolutionResult resolved{
                                .address       = thunk,
                                .kind          = CloverNT::Shim::ResolutionKind::Adapter,
                                .matchedSymbol = targetRes.matchedSymbol,
                        };
                        adapterCache[visitToken] = resolved;
                        return resolved;
                    }
                }
            }

            return {};
        }
    };

    auto Registry() -> RegistryState& {
        static RegistryState instance{};
        return instance;
    }

    constexpr int kMaxTripwireSlots = 256;

    struct TripwireMeta {
        std::string moduleLabel;
        std::string importModule;
        std::string symbol;
        std::string demangled;
    };

    struct TripwireTableState {
        std::mutex                                  mutex;
        std::size_t                                 nextSlot{0};
        std::array<TripwireMeta, kMaxTripwireSlots> meta{};
        std::atomic<TripwireHandler>                customHandler{nullptr};
    };

    auto TripwireState() -> TripwireTableState& {
        static TripwireTableState state{};
        return state;
    }

    [[noreturn]] void RaiseTripwire(const std::size_t index) {
        auto&        tw = TripwireState();
        TripwireMeta meta;
        {
            std::lock_guard lock(tw.mutex);
            if (index < kMaxTripwireSlots) {
                meta = tw.meta[index];
            }
        }
        if (meta.symbol.empty()) {
            meta.symbol    = "<unknown-symbol>";
            meta.demangled = "<unknown-symbol>";
        }
        GetLogger().fatal("CloverNT::Shim tripwire triggered in '{}': unresolved import {} ({}) from '{}'",
                          meta.moduleLabel.empty() ? "<module>" : meta.moduleLabel,
                          meta.demangled,
                          meta.symbol,
                          meta.importModule.empty() ? "<host>" : meta.importModule);
        Logger::flushAll();

        if (const auto handler = tw.customHandler.load(std::memory_order_acquire); handler != nullptr) {
            handler(meta.moduleLabel, meta.importModule, meta.symbol, meta.demangled);
        }
        std::abort();
    }

    template <std::size_t I>
    [[noreturn]] void TripwireSlotFn() {
        RaiseTripwire(I);
    }

    [[noreturn]] void TripwireOverflowFn() {
        RaiseTripwire(kMaxTripwireSlots);
    }

    using TripwireFn = void (*)();

    template <std::size_t... Is>
    constexpr auto MakeTripwireTable(std::index_sequence<Is...>) noexcept -> std::array<TripwireFn, sizeof...(Is)> {
        return {&TripwireSlotFn<Is>...};
    }

    constexpr auto kTripwireTable = MakeTripwireTable(std::make_index_sequence<kMaxTripwireSlots>{});

} // namespace

bool IsManagedSymbol(const std::string_view symbol) noexcept {
    if (symbol.empty()) {
        return false;
    }
    if (symbol.starts_with("uv_") || symbol.starts_with("napi_") || symbol.starts_with("node_api_") ||
        symbol.starts_with("node_")) {
        return true;
    }
    if (symbol.front() == '?') {
        return symbol.contains("@v8@@") || symbol.contains("@node@@") || symbol.contains("@cppgc@@") ||
               symbol.contains("@v8_inspector@@");
    }
    if (symbol.starts_with("_Z")) {
        return symbol.contains("2v8") || symbol.contains("4node") || symbol.contains("5cppgc") ||
               symbol.contains("12v8_inspector");
    }
    return symbol.starts_with("v8::") || symbol.starts_with("node::") || symbol.starts_with("cppgc::") ||
           symbol.starts_with("v8_inspector::");
}

bool IsManagedImportModule(const std::string_view moduleName) noexcept {
    const auto base = BaseFileName(moduleName);
    return Utils::IequalsAscii(base, "QQNT.dll") || Utils::IequalsAscii(base, "QQ.exe") ||
           Utils::IequalsAscii(base, "libnode.so") || Utils::IequalsAscii(base, "qq") ||
           Utils::IequalsAscii(base, "QQNT") || Utils::IequalsAscii(base, "Electron Framework") ||
           Utils::IequalsAscii(base, "libnode.dylib");
}

auto FindOverloadCandidates(const std::string_view demangledOrCanonical, const std::size_t maxResults)
        -> std::vector<std::string> {
    auto&                  st = Registry();
    std::lock_guard        lock(st.mutex);
    const std::string      canon = CloverNT::Shim::Canonicalize(demangledOrCanonical);
    const std::string_view qual  = ExtractQualifiedName(canon);
    if (qual.empty()) {
        return {};
    }
    std::vector<std::string> out;
    for (const auto& [entryCanon, rec]: st.canonicalExports) {
        if (ExtractQualifiedName(entryCanon) == qual) {
            std::string readable = CloverNT::Shim::Demangle(rec.rawSymbol);
            out.push_back(readable.empty() ? rec.rawSymbol : std::move(readable));
            if (out.size() >= maxResults) {
                break;
            }
        }
    }
    return out;
}

auto AllocateTripwire(const std::string_view moduleLabel,
                      const std::string_view importModule,
                      const std::string_view symbol) -> void* {
    std::string       decoded = CloverNT::Shim::Demangle(symbol);
    auto&             tw      = TripwireState();
    std::lock_guard   lock(tw.mutex);
    const std::size_t used = std::min(tw.nextSlot, static_cast<std::size_t>(kMaxTripwireSlots));
    for (std::size_t i = 0; i < used; ++i) {
        if (tw.meta[i].moduleLabel == moduleLabel && tw.meta[i].symbol == symbol) {
            return reinterpret_cast<void*>(kTripwireTable[i]);
        }
    }
    if (tw.nextSlot < kMaxTripwireSlots) {
        const std::size_t slot = tw.nextSlot++;
        tw.meta[slot]          = TripwireMeta{
                .moduleLabel  = std::string(moduleLabel),
                .importModule = std::string(importModule),
                .symbol       = std::string(symbol),
                .demangled    = std::move(decoded),
        };
        return reinterpret_cast<void*>(kTripwireTable[slot]);
    }
    return reinterpret_cast<void*>(&TripwireOverflowFn);
}

void SetTripwireHandler(const TripwireHandler handler) noexcept {
    TripwireState().customHandler.store(handler, std::memory_order_release);
}

void RegisterSyntheticExport(const std::string_view symbol, void* const address, const std::string_view) {
    auto&           st = Registry();
    std::lock_guard lock(st.mutex);
    st.insertExportLocked(symbol, address, true);
}

void ClearSyntheticExports() {
    auto&           st = Registry();
    std::lock_guard lock(st.mutex);
    st.syntheticRaw.clear();
    st.syntheticCanonical.clear();
    st.adapterCache.clear();
}

auto LookupSyntheticRaw(const std::string_view symbol) -> void* {
    if (symbol.empty()) {
        return nullptr;
    }
    auto&           st = Registry();
    std::lock_guard lock(st.mutex);
    if (const auto it = st.syntheticRaw.find(symbol); it != st.syntheticRaw.end()) {
        return it->second;
    }
    return nullptr;
}

void ReleaseExportIndex() {
    auto&           st = Registry();
    std::lock_guard lock(st.mutex);
    Utils::StringMap<IndexedModuleStamp>{}.swap(st.indexedModules);
    Utils::StringMap<void*>{}.swap(st.rawExports);
    Utils::StringMap<ExportRecord>{}.swap(st.canonicalExports);
    st.exportsIndexed = false;
}

} // namespace CloverNT::Core::Shim

namespace CloverNT::Shim {

void Initialize() {
    auto& st = Core::Shim::Registry();
    std::call_once(st.builtinRulesOnce, [] { Core::Shim::RegisterBuiltinRules(); });
    st.refreshHostExports(true);
}

void RefreshExports() {
    auto& st = Core::Shim::Registry();
    std::call_once(st.builtinRulesOnce, [] { Core::Shim::RegisterBuiltinRules(); });
    st.refreshHostExports(false);
}

void RegisterAlias(const std::span<const std::string_view> equivalentSymbols) {
    if (equivalentSymbols.size() < 2) {
        return;
    }
    auto&                    st = Core::Shim::Registry();
    std::lock_guard          lock(st.mutex);
    std::vector<std::string> groupKeys;
    groupKeys.reserve(equivalentSymbols.size() * 2);

    std::vector<std::string> rawMembers;
    rawMembers.reserve(equivalentSymbols.size());
    for (const auto sym: equivalentSymbols) {
        if (sym.empty()) {
            continue;
        }
        rawMembers.emplace_back(sym);
        groupKeys.emplace_back(sym);
        if (auto canon = Canonicalize(sym); !canon.empty() && canon != sym) {
            groupKeys.push_back(std::move(canon));
        }
    }

    for (const auto& key: groupKeys) {
        auto& bucket = st.aliasGroups[key];
        for (const auto& member: rawMembers) {
            if (std::ranges::find(bucket, member) == bucket.end()) {
                bucket.push_back(member);
            }
        }
    }
    st.adapterCache.clear();
}

void RegisterAlias(const std::initializer_list<std::string_view> equivalentSymbols) {
    RegisterAlias(std::span(equivalentSymbols.begin(), equivalentSymbols.size()));
}

void RegisterAdapter(const std::string_view fromSymbol, const std::string_view toSymbol, const AdapterBuilder builder) {
    if (fromSymbol.empty() || toSymbol.empty() || builder == nullptr) {
        return;
    }
    auto&           st = Core::Shim::Registry();
    std::lock_guard lock(st.mutex);

    const std::string fromCanon = Canonicalize(fromSymbol);
    const std::string toCanon   = Canonicalize(toSymbol);

    Core::Shim::AdapterEntry entry{
            .fromKey  = fromCanon.empty() ? std::string(fromSymbol) : fromCanon,
            .toSymbol = std::string(toSymbol),
            .toKey    = toCanon,
            .builder  = builder,
    };

    st.adaptersByFrom[std::string(fromSymbol)].push_back(entry);
    if (!fromCanon.empty() && fromCanon != fromSymbol) {
        st.adaptersByFrom[fromCanon].push_back(std::move(entry));
    }
    st.adapterCache.clear();
}

auto Lookup(const std::string_view symbol) -> ResolutionResult {
    if (symbol.empty()) {
        return {};
    }
    Initialize();
    auto& st = Core::Shim::Registry();
    {
        std::lock_guard          lock(st.mutex);
        std::vector<std::string> visited;
        visited.reserve(4);
        if (auto hit = st.lookupImplLocked(symbol, visited, 0); hit) {
            return hit;
        }
    }
    if (st.refreshHostExports(false)) {
        std::lock_guard          lock(st.mutex);
        std::vector<std::string> visited;
        visited.reserve(4);
        return st.lookupImplLocked(symbol, visited, 0);
    }
    return {};
}

auto Resolve(const std::string_view symbol) -> void* {
    return Lookup(symbol).address;
}

auto Demangle(const std::string_view symbol) -> std::string {
#if defined(CloverNT_SYSTEM_WINDOWS)
    if (!symbol.empty() && symbol.front() == '?') {
        constexpr auto kReadableFlags =
                static_cast<llvm::MSDemangleFlags>(llvm::MSDF_NoAccessSpecifier | llvm::MSDF_NoCallingConvention);
        return Core::Shim::UndecorateMsvc(symbol, kReadableFlags);
    }
#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
    const std::string_view candidate = symbol.starts_with("__Z") ? symbol.substr(1) : symbol;
    if (candidate.starts_with("_Z")) {
        int               status = 0;
        const std::string input(candidate);
        if (char* decoded = abi::__cxa_demangle(input.c_str(), nullptr, nullptr, &status); decoded != nullptr) {
            std::string out(decoded);
            std::free(decoded);
            return out;
        }
    }
#endif
    return std::string(symbol);
}

auto Canonicalize(const std::string_view symbolOrSignature) -> std::string {
    if (symbolOrSignature.empty()) {
        return {};
    }
    const std::string decoded = Core::Shim::DemangleForCanonical(symbolOrSignature);
    return Core::Shim::NormalizeSignatureString(decoded);
}

auto BindModule(ModuleHandle module, BindOptions const& options) -> Expected<BindReport> {
    auto& st = Core::Shim::Registry();
    std::call_once(st.builtinRulesOnce, [] { Core::Shim::RegisterBuiltinRules(); });
    return Core::Shim::BindPlatformModule(module, options);
}

} // namespace CloverNT::Shim
