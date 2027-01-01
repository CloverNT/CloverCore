#pragma once
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <CloverNT/API/Plugin/Version.hpp>

namespace CloverNT::Plugin {

struct Dependency {
    std::string            name;
    std::optional<Version> version;

    [[nodiscard]] bool operator==(Dependency const&) const = default;
};

using DependencyMap = std::map<std::string, std::optional<Version>, std::less<>>;

struct RendererOptions {
    std::string loadStage{"ready"}; // "early" | "ready"
    bool        bindShim{true};

    [[nodiscard]] bool operator==(RendererOptions const&) const = default;
};

struct Manifest {
    std::string                                     name;
    std::optional<Version>                          version;
    std::string                                     type;
    std::string                                     entry;
    std::optional<std::string>                      preloadEntry;
    std::optional<std::string>                      rendererEntry;
    std::optional<RendererOptions>                  rendererOptions;
    std::optional<std::string>                      format;
    std::optional<std::string>                      storage;
    std::optional<std::string>                      platform;
    std::vector<std::string>                        environments;
    bool                                            passive{false};
    std::optional<std::string>                      author;
    std::optional<std::string>                      description;
    std::map<std::string, std::string, std::less<>> extraInfo;
    DependencyMap                                   dependencies;
    DependencyMap                                   optionalDependencies;
    DependencyMap                                   conflicts;
    DependencyMap                                   loadBefore;
    std::optional<std::string>                      loadOrder;
};

} // namespace CloverNT::Plugin
