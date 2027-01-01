#pragma once
#include <CloverNT/API/Shim/Shim.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Shim {

using TripwireHandler = void (*)(std::string_view moduleLabel,
                                 std::string_view importModule,
                                 std::string_view symbol,
                                 std::string_view demangled);

void RegisterBuiltinRules();

[[nodiscard]] bool IsManagedSymbol(std::string_view symbol) noexcept;
[[nodiscard]] bool IsManagedImportModule(std::string_view moduleName) noexcept;

[[nodiscard]] auto FindOverloadCandidates(std::string_view demangledOrCanonical, std::size_t maxResults = 3)
        -> std::vector<std::string>;

[[nodiscard]] auto
AllocateTripwire(std::string_view moduleLabel, std::string_view importModule, std::string_view symbol) -> void*;

void SetTripwireHandler(TripwireHandler handler) noexcept;

[[nodiscard]] auto BindPlatformModule(ModuleHandle module, CloverNT::Shim::BindOptions const& options)
        -> Expected<CloverNT::Shim::BindReport>;

void RegisterSyntheticExport(std::string_view symbol, void* address, std::string_view moduleName = "mock");
void ClearSyntheticExports();
[[nodiscard]] auto LookupSyntheticRaw(std::string_view symbol) -> void*;
void               ReleaseExportIndex();

} // namespace CloverNT::Core::Shim
