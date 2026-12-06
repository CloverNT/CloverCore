#pragma once
#include <CloverNT/API/Expected.hpp>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace CloverNT::Core::Modules::bridge {

enum class EsmModuleFormat {
    Esm,
    Cjs,
    Json,
    Addon,
    Unknown,
};

enum class EsmResolvedKind {
    SdkFile,
    File,
    BuiltinOrCjs,
};

struct EsmResolvedTarget {
    EsmResolvedKind       kind{EsmResolvedKind::File};
    EsmModuleFormat       format{EsmModuleFormat::Unknown};
    std::filesystem::path filePath;
    std::string           url;
    std::string           cjsRequest;
};

struct EsmResolveOptions {
    std::filesystem::path                 referrerPath;
    std::string                           referrerUrl;
    std::filesystem::path                 coreDir;
    std::filesystem::path                 pluginDir;
    std::optional<std::string>            manifestFormat;
    bool                                  isHeadless{false};
    std::function<bool(std::string_view)> isNodeBuiltin;
};

class EsmResolver {
public:
    [[nodiscard]] static auto pathToFileUrl(const std::filesystem::path& path) -> std::string;
    [[nodiscard]] static auto fileUrlToPath(std::string_view url) -> Expected<std::filesystem::path>;
    [[nodiscard]] static auto fileUrlOrPathToPath(std::string_view raw) -> std::filesystem::path;

    [[nodiscard]] static auto locateSdkRoot(const std::filesystem::path& coreDir) -> std::filesystem::path;
    [[nodiscard]] static auto resolveBuiltinToDiskPath(const std::filesystem::path& coreDir,
                                                       std::string_view             specifier,
                                                       bool isHeadless) -> std::filesystem::path;

    [[nodiscard]] static auto detectDeclaredFormat(const std::filesystem::path&           filePath,
                                                   const std::filesystem::path&           boundaryDir    = {},
                                                   const std::optional<std::string_view>& manifestFormat = std::nullopt)
            -> EsmModuleFormat;

    [[nodiscard]] static auto resolve(std::string_view specifier, const EsmResolveOptions& options)
            -> Expected<EsmResolvedTarget>;
};

} // namespace CloverNT::Core::Modules::bridge
