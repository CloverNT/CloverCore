#pragma once

#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace v8 {
class Isolate;
} // namespace v8

namespace CloverNT::Shim {

enum class ResolutionKind : std::uint8_t {
    Unresolved = 0,
    Direct,
    Alias,
    Adapter,
};

struct ResolutionResult {
    void*          address{};
    ResolutionKind kind{ResolutionKind::Unresolved};
    std::string    matchedSymbol;

    [[nodiscard]] explicit constexpr operator bool() const noexcept {
        return address != nullptr;
    }
};

struct UnresolvedEntry {
    std::string              importModule;
    std::string              symbol;
    std::string              demangled;
    std::vector<std::string> candidates;
};

struct BindReport {
    std::size_t                  directCount{};
    std::size_t                  shimmedCount{};
    std::vector<UnresolvedEntry> unresolved;

    [[nodiscard]] bool ok() const noexcept {
        return unresolved.empty();
    }
};

struct BindOptions {
    std::string_view moduleLabel{};
    bool             installTripwire{true};
    bool             strict{false};
};

class CloverNT_API UnresolvedSymbolException final : public Exception {
public:
    UnresolvedSymbolException(std::string moduleName, std::string symbol, std::string demangled);

    [[nodiscard]] auto moduleName() const noexcept -> std::string_view {
        return mModuleName;
    }
    [[nodiscard]] auto symbol() const noexcept -> std::string_view {
        return mSymbol;
    }
    [[nodiscard]] auto demangled() const noexcept -> std::string_view {
        return mDemangled;
    }

private:
    std::string mModuleName;
    std::string mSymbol;
    std::string mDemangled;
};

using AdapterBuilder = auto (*)(void* targetAddress) noexcept -> void*;

CloverNT_API void initialize();
CloverNT_API void refreshExports();

CloverNT_API void registerAlias(std::span<const std::string_view> equivalentSymbols);
CloverNT_API void registerAlias(std::initializer_list<std::string_view> equivalentSymbols);

CloverNT_API void registerAdapter(std::string_view fromSymbol, std::string_view toSymbol, AdapterBuilder builder);

[[nodiscard]] CloverNT_API auto lookup(std::string_view symbol) -> ResolutionResult;
[[nodiscard]] CloverNT_API auto resolve(std::string_view symbol) -> void*;

template <typename FnPtr>
    requires std::is_pointer_v<FnPtr>
[[nodiscard]] auto resolve(const std::string_view symbol) -> FnPtr {
    return reinterpret_cast<FnPtr>(resolve(symbol));
}

[[nodiscard]] CloverNT_API auto demangle(std::string_view symbol) -> std::string;
[[nodiscard]] CloverNT_API auto canonicalize(std::string_view symbolOrSignature) -> std::string;

[[nodiscard]] CloverNT_API auto bindModule(ModuleHandle module, BindOptions const& options = {})
        -> Expected<BindReport>;

[[nodiscard]] CloverNT_API auto verifyIsolateAbi(v8::Isolate* isolate) -> Expected<void>;

} // namespace CloverNT::Shim
