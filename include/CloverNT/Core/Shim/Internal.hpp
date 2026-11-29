#pragma once
#include <CloverNT/API/Shim/Shim.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Shim {

void registerBuiltinRules();

[[nodiscard]] bool isManagedSymbol(std::string_view symbol) noexcept;
[[nodiscard]] bool isManagedImportModule(std::string_view moduleName) noexcept;

[[nodiscard]] auto findOverloadCandidates(std::string_view demangledOrCanonical, std::size_t maxResults = 3)
        -> std::vector<std::string>;

[[nodiscard]] auto
allocateTripwire(std::string_view moduleLabel, std::string_view importModule, std::string_view symbol) -> void*;

[[nodiscard]] auto bindPlatformModule(ModuleHandle module, CloverNT::Shim::BindOptions const& options)
        -> Expected<CloverNT::Shim::BindReport>;

void registerSyntheticExport(std::string_view symbol, void* address, std::string_view moduleName = "mock");
void clearSyntheticExports();

} // namespace CloverNT::Core::Shim
