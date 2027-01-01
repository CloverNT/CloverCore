#include "TestHarness.hpp"

#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/Manifest.hpp>
#include <CloverNT/API/Plugin/MixedPlugin.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/API/Plugin/PluginBase.hpp>
#include <CloverNT/API/Plugin/PluginContext.hpp>
#include <CloverNT/API/Plugin/PluginLoader.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>
#include <CloverNT/Core/Plugin/PluginResolver.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return nullptr;
}
} // namespace CloverNT::Plugin

namespace {

using CloverNT::Test::TempDir;

auto writePluginManifest(std::filesystem::path const& root,
                         const std::string_view       dirName,
                         const std::string_view       jsonText) -> std::filesystem::path {
    const auto dir = root / dirName;
    std::filesystem::create_directories(dir);
    std::ofstream out(dir / "clover.json", std::ios::binary);
    out << jsonText;
    out.close();
    return dir;
}

auto otherPlatformName() -> std::string_view {
    return CloverNT::Utils::System::GetCurrentPlatformName() == "windows" ? "linux" : "windows";
}

void testOwnerKeyRegistryAndLifetime() {
    using namespace CloverNT::Plugin;
    namespace CorePlugin = CloverNT::Core::Plugin;

    CHECK(CorePlugin::MakeUnitOwnerKey("DemoMixed", "core") == "DemoMixed#core");
    CHECK(CorePlugin::LogicalNameOf("DemoMixed#core") == "DemoMixed");
    CHECK(CorePlugin::LogicalNameOf("Standalone") == "Standalone");

    Manifest m;
    m.name = "DemoMixed";
    m.type = "native";

    {
        const auto unit = std::make_shared<Plugin>(m, true);
        CHECK(unit->name() == "DemoMixed");
        CHECK(CorePlugin::OwnerKeyOf(*unit) == "DemoMixed");

        CorePlugin::SetOwnerKey(unit.get(), CorePlugin::MakeUnitOwnerKey("DemoMixed", "core"));
        CHECK(CorePlugin::OwnerKeyOf(*unit) == "DemoMixed#core");
        CHECK(CorePlugin::LogicalNameOf(CorePlugin::OwnerKeyOf(*unit)) == "DemoMixed");

        CorePlugin::SetOwnerKey(unit.get(), {});
        CHECK(CorePlugin::OwnerKeyOf(*unit) == "DemoMixed");

        CorePlugin::SetOwnerKey(unit.get(), "DemoMixed#core2");
        CHECK(CorePlugin::OwnerKeyOf(*unit) == "DemoMixed#core2");
    }

    alignas(Plugin) unsigned char storage[sizeof(Plugin)]{};
    auto*                         first = new (storage) Plugin(m, true);
    CorePlugin::SetOwnerKey(first, "DemoMixed#ephemeral");
    CHECK(CorePlugin::OwnerKeyOf(*first) == "DemoMixed#ephemeral");
    first->~Plugin();

    Manifest m2;
    m2.name      = "ReusedSlot";
    m2.type      = "js";
    auto* second = new (storage) Plugin(m2, true);
    CHECK(CorePlugin::OwnerKeyOf(*second) == "ReusedSlot");
    second->~Plugin();
}

void testPluginLoaderUnitProtocol() {
    using namespace CloverNT;
    using namespace CloverNT::Plugin;

    class LegacyLoader final : public PluginLoader {
    public:
        [[nodiscard]] auto id() const -> std::string_view override {
            return "legacy";
        }
        [[nodiscard]] auto load(std::string_view) -> Expected<void> override {
            return {};
        }
        [[nodiscard]] auto unload(std::string_view) -> Expected<void> override {
            return {};
        }
        [[nodiscard]] auto reload(std::string_view) -> Expected<void> override {
            return {};
        }
    };

    class SubAwareLoader final : public PluginLoader {
    public:
        std::vector<std::string> events;

        [[nodiscard]] auto id() const -> std::string_view override {
            return "sub-aware";
        }
        [[nodiscard]] auto load(std::string_view) -> Expected<void> override {
            return {};
        }
        [[nodiscard]] auto unload(std::string_view) -> Expected<void> override {
            return {};
        }
        [[nodiscard]] auto reload(std::string_view) -> Expected<void> override {
            return {};
        }
        [[nodiscard]] bool supportsSubPlugin() const noexcept override {
            return true;
        }
        [[nodiscard]] auto loadUnit(PluginUnitDescriptor const& unit) -> Expected<void> override {
            events.push_back("load:" + unit.ownerKey + ":" + unit.extraInfo.at("customFlag"));
            return {};
        }
        [[nodiscard]] auto unloadUnit(PluginUnitDescriptor const& unit) -> Expected<void> override {
            events.push_back("unload:" + unit.ownerKey);
            return {};
        }
    };

    PluginUnitDescriptor desc{
            .pluginName    = "Hybrid",
            .unitId        = "py",
            .ownerKey      = "Hybrid#py",
            .type          = "sub-aware",
            .directory     = "plugins/Hybrid",
            .entry         = "scripts/init.py",
            .preloadEntry  = std::nullopt,
            .rendererEntry = std::nullopt,
            .platform      = "any",
            .extraInfo     = {{"customFlag", "enabled"}},
    };

    LegacyLoader legacy;
    CHECK(!legacy.supportsSubPlugin());
    const auto legacyLoad = legacy.loadUnit(desc);
    CHECK(!legacyLoad.has_value());
    CHECK(legacyLoad.error().code == static_cast<int>(CommonErrorCode::Unsupported));
    const auto legacyUnload = legacy.unloadUnit(desc);
    CHECK(!legacyUnload.has_value());
    const auto legacyReload = legacy.reloadUnit(desc);
    CHECK(!legacyReload.has_value());

    SubAwareLoader subAware;
    CHECK(subAware.supportsSubPlugin());
    CHECK(subAware.loadUnit(desc).has_value());
    CHECK(subAware.reloadUnit(desc).has_value());
    CHECK(subAware.events.size() == 3);
    CHECK(subAware.events[0] == "load:Hybrid#py:enabled");
    CHECK(subAware.events[1] == "unload:Hybrid#py");
    CHECK(subAware.events[2] == "load:Hybrid#py:enabled");
}

void testMixedManifestParsingAndValidation() {
    using namespace CloverNT;
    using namespace CloverNT::Core::Plugin;

    TempDir    temp("clover-mixed-tests");
    const auto curPlat   = std::string(Utils::System::GetCurrentPlatformName());
    const auto otherPlat = std::string(otherPlatformName());

    const auto validDir = writePluginManifest(temp.path, "SampleMixed", std::string(R"({
                "name": "SampleMixed",
                "type": "mixed",
                "version": "1.2.3",
                "author": "Tester",
                "description": "Composite plugin",
                "dependencies": { "BaseLib": "1.0.0" },
                "plugins": [
                    {
                        "id": "core",
                        "type": "native",
                        "entry": "bin/core.dll",
                        "platform": ")") + curPlat + R"("
                    },
                    {
                        "id": "other-os",
                        "type": "native",
                        "entry": "bin/core.so",
                        "platform": ")" + otherPlat + R"("
                    },
                    {
                        "type": "js",
                        "entry": "dist/main.js",
                        "preloadEntry": "dist/preload.js",
                        "rendererEntry": "dist/renderer.js"
                    },
                    {
                        "id": "ext",
                        "type": "python-loader",
                        "entry": "py/entry.py",
                        "extraInfo": { "venv": "default" },
                        "inlineTag": "v2"
                    }
                ]
            })");

    const auto parsed = Resolver::LoadParsedManifest(validDir);
    CHECK(parsed.has_value());
    CHECK(parsed->manifest.name == "SampleMixed");
    CHECK(parsed->manifest.type == "mixed");
    CHECK(parsed->manifest.entry.empty());
    CHECK(!parsed->manifest.preloadEntry.has_value());
    CHECK(!parsed->manifest.rendererEntry.has_value());
    CHECK(parsed->subPlugins.size() == 3); // "other-os" filtered out on current platform

    CHECK(parsed->subPlugins[0].id == "core");
    CHECK(parsed->subPlugins[0].type == "native");
    CHECK(parsed->subPlugins[0].entry == "bin/core.dll");

    CHECK(parsed->subPlugins[1].id == "unit2");
    CHECK(parsed->subPlugins[1].type == "js");
    CHECK(parsed->subPlugins[1].entry == "dist/main.js");
    CHECK(parsed->subPlugins[1].preloadEntry == std::optional<std::string>{"dist/preload.js"});
    CHECK(parsed->subPlugins[1].rendererEntry == std::optional<std::string>{"dist/renderer.js"});

    CHECK(parsed->subPlugins[2].id == "ext");
    CHECK(parsed->subPlugins[2].type == "python-loader");
    CHECK(parsed->subPlugins[2].extraInfo.at("venv") == "default");
    CHECK(parsed->subPlugins[2].extraInfo.at("inlineTag") == "v2");

    const auto expectInvalid = [&](const std::string_view folder, const std::string_view jsonText) {
        const auto dir = writePluginManifest(temp.path, folder, jsonText);
        const auto res = Resolver::LoadParsedManifest(dir);
        CHECK(!res.has_value());
    };

    // Empty plugins array
    expectInvalid("EmptyMixed", R"({"name":"EmptyMixed","type":"mixed","plugins":[]})");
    // Missing plugins array
    expectInvalid("NoUnitsMixed", R"({"name":"NoUnitsMixed","type":"mixed"})");
    // Top-level entry on mixed
    expectInvalid(
            "TopEntryMixed",
            R"({"name":"TopEntryMixed","type":"mixed","entry":"main.js","plugins":[{"type":"js","entry":"a.js"}]})");
    // Top-level rendererEntry on mixed
    expectInvalid(
            "TopRendererMixed",
            R"({"name":"TopRendererMixed","type":"mixed","rendererEntry":"r.js","plugins":[{"type":"js","entry":"a.js"}]})");
    // Non-mixed plugin declaring plugins array
    expectInvalid("JsWithUnits",
                  R"({"name":"JsWithUnits","type":"js","entry":"main.js","plugins":[{"type":"js","entry":"a.js"}]})");
    // '#' in plugin name
    expectInvalid("Bad#Plugin", R"({"name":"Bad#Plugin","type":"js","entry":"main.js"})");
    // Duplicate unit id
    expectInvalid("DupUnitId", R"({
        "name":"DupUnitId","type":"mixed",
        "plugins":[
            {"id":"dup","type":"js","entry":"a.js"},
            {"id":"dup","type":"js","entry":"b.js"}
        ]
    })");
    // Collision between explicit id and auto-generated unit1
    expectInvalid("AutoIdCollision", R"({
        "name":"AutoIdCollision","type":"mixed",
        "plugins":[
            {"id":"unit1","type":"js","entry":"a.js"},
            {"type":"js","entry":"b.js"}
        ]
    })");
    // Invalid '#' or ':' in unit id
    expectInvalid("HashUnitId", R"({
        "name":"HashUnitId","type":"mixed",
        "plugins":[{"id":"a#b","type":"js","entry":"a.js"}]
    })");
    // Nested mixed unit forbidden
    expectInvalid("NestedMixed", R"({
        "name":"NestedMixed","type":"mixed",
        "plugins":[{"id":"sub","type":"mixed","entry":"a.js"}]
    })");
    // Reserved category name as unit type forbidden
    expectInvalid("ReservedTypeUnit", R"({
        "name":"ReservedTypeUnit","type":"mixed",
        "plugins":[{"id":"sub","type":"cloverjs","entry":"a.js"}]
    })");
    // Native unit without entry
    expectInvalid("NativeNoEntry", R"({
        "name":"NativeNoEntry","type":"mixed",
        "plugins":[{"id":"core","type":"native"}]
    })");
    // JS unit without any of entry / preloadEntry / rendererEntry
    expectInvalid("JsNoEntries", R"({
        "name":"JsNoEntries","type":"mixed",
        "plugins":[{"id":"ui","type":"js"}]
    })");
    // Path traversal in unit entry
    expectInvalid("TraversalUnit", R"({
        "name":"TraversalUnit","type":"mixed",
        "plugins":[{"id":"ui","type":"js","entry":"../outside.js"}]
    })");
    // Path traversal in rendererEntry
    expectInvalid("TraversalRenderer", R"({
        "name":"TraversalRenderer","type":"mixed",
        "plugins":[{"id":"ui","type":"js","rendererEntry":"../../evil.js"}]
    })");
}

void testResolveLoadSetWithMixedPlatformUnits() {
    using namespace CloverNT;
    using namespace CloverNT::Core::Plugin;

    TempDir    temp("clover-mixed-resolve");
    const auto curPlat   = std::string(Utils::System::GetCurrentPlatformName());
    const auto otherPlat = std::string(otherPlatformName());

    const auto baseDir = writePluginManifest(
            temp.path, "BaseDep", R"({"name":"BaseDep","type":"js","version":"1.0.0","entry":"index.js"})");
    const auto activeMixedDir        = writePluginManifest(temp.path,
                                                           "ActiveMixed",
                                                           std::string(R"({
                "name":"ActiveMixed",
                "type":"mixed",
                "version":"1.0.0",
                "dependencies":{"BaseDep":"1.0.0"},
                "plugins":[
                    {"id":"backend","type":"js","entry":"main.js","rendererEntry":"ui.js","platform":")") +
                                                                   curPlat + R"("}
                ]
            })");
    const auto emptyPlatformMixedDir = writePluginManifest(temp.path,
                                                           "ForeignOnlyMixed",
                                                           std::string(R"({
                "name":"ForeignOnlyMixed",
                "type":"mixed",
                "version":"1.0.0",
                "plugins":[
                    {"id":"core","type":"native","entry":"libforeign.so","platform":")") +
                                                                   otherPlat + R"("}
                ]
            })");

    const auto baseParsed    = Resolver::LoadParsedManifest(baseDir);
    const auto activeParsed  = Resolver::LoadParsedManifest(activeMixedDir);
    const auto foreignParsed = Resolver::LoadParsedManifest(emptyPlatformMixedDir);
    CHECK(baseParsed.has_value());
    CHECK(activeParsed.has_value());
    CHECK(foreignParsed.has_value());
    CHECK(foreignParsed->subPlugins.empty());

    Resolver::ManifestMap manifests;
    manifests.emplace(
            std::string(Resolver::kCorePluginName),
            PluginRuntime::ManifestEntry{.manifest = Resolver::MakeCoreManifest(), .directory = {}, .subPlugins = {}});
    manifests.emplace(
            "BaseDep",
            PluginRuntime::ManifestEntry{.manifest = baseParsed->manifest, .directory = baseDir, .subPlugins = {}});
    manifests.emplace("ActiveMixed",
                      PluginRuntime::ManifestEntry{.manifest   = activeParsed->manifest,
                                                   .directory  = activeMixedDir,
                                                   .subPlugins = activeParsed->subPlugins});
    manifests.emplace("ForeignOnlyMixed",
                      PluginRuntime::ManifestEntry{.manifest   = foreignParsed->manifest,
                                                   .directory  = emptyPlatformMixedDir,
                                                   .subPlugins = foreignParsed->subPlugins});

    const auto [selected, log] = Resolver::ResolveLoadSet(manifests);
    CHECK(selected.contains("CloverCore"));
    CHECK(selected.contains("BaseDep"));
    CHECK(selected.contains("ActiveMixed"));
    CHECK(!selected.contains("ForeignOnlyMixed"));

    const auto order = Resolver::SortLoadOrder(manifests, selected);
    CHECK(order.has_value());
    std::size_t baseIdx   = 0;
    std::size_t activeIdx = 0;
    for (std::size_t i = 0; i < order->size(); ++i) {
        if ((*order)[i] == "BaseDep") {
            baseIdx = i;
        } else if ((*order)[i] == "ActiveMixed") {
            activeIdx = i;
        }
    }
    CHECK(baseIdx < activeIdx);
}

void testMixedPluginContainerBasics() {
    using namespace CloverNT::Plugin;

    Manifest m;
    m.name = "ContainerCheck";
    m.type = "mixed";

    const MixedPlugin mixed(m, "plugins/ContainerCheck", true);
    CHECK(mixed.name() == "ContainerCheck");
    CHECK(mixed.type() == "mixed");
    CHECK(mixed.isUnloadable());
    CHECK(mixed.directory() == std::filesystem::path("plugins/ContainerCheck"));
    CHECK(mixed.subPlugins().empty());
    CHECK(mixed.nativeUnits().empty());
    CHECK(mixed.jsUnits().empty());
}

void testEnvironmentAndStorageFacilities() {
    using namespace CloverNT;
    using namespace CloverNT::Core::Plugin;

    TempDir    temp("clover-env-storage");
    const auto curPlat = std::string(Utils::System::GetCurrentPlatformName());

    const auto uiOnlyDir      = writePluginManifest(temp.path,
                                                    "PureUiMixed",
                                                    std::string(R"({
                "name":"PureUiMixed",
                "type":"mixed",
                "version":"1.0.0",
                "plugins":[
                    {"id":"ui","type":"js","rendererEntry":"ui.js","platform":")") +
                                                            curPlat + R"("}
                ]
            })");
    const auto desktopOnlyDir = writePluginManifest(
            temp.path,
            "DesktopOnly",
            R"({"name":"DesktopOnly","type":"js","version":"1.0.0","entry":"index.js","environments":["desktop"]})");
    const auto headlessOnlyDir = writePluginManifest(
            temp.path,
            "HeadlessOnly",
            R"({"name":"HeadlessOnly","type":"js","version":"1.0.0","entry":"index.js","environments":["headless"]})");
    const auto universalDir = writePluginManifest(
            temp.path,
            "UniversalPlugin",
            R"({"name":"UniversalPlugin","type":"js","version":"1.0.0","entry":"index.js","environments":["any"]})");

    const auto uiParsed       = Resolver::LoadParsedManifest(uiOnlyDir);
    const auto desktopParsed  = Resolver::LoadParsedManifest(desktopOnlyDir);
    const auto headlessParsed = Resolver::LoadParsedManifest(headlessOnlyDir);
    const auto univParsed     = Resolver::LoadParsedManifest(universalDir);
    CHECK(uiParsed.has_value());
    CHECK(desktopParsed.has_value());
    CHECK(headlessParsed.has_value());
    CHECK(univParsed.has_value());

    Resolver::ManifestMap manifests;
    manifests.emplace(
            std::string(Resolver::kCorePluginName),
            PluginRuntime::ManifestEntry{.manifest = Resolver::MakeCoreManifest(), .directory = {}, .subPlugins = {}});
    manifests.emplace("PureUiMixed",
                      PluginRuntime::ManifestEntry{.manifest   = uiParsed->manifest,
                                                   .directory  = uiOnlyDir,
                                                   .subPlugins = uiParsed->subPlugins});
    manifests.emplace("DesktopOnly",
                      PluginRuntime::ManifestEntry{
                              .manifest = desktopParsed->manifest, .directory = desktopOnlyDir, .subPlugins = {}});
    manifests.emplace("HeadlessOnly",
                      PluginRuntime::ManifestEntry{
                              .manifest = headlessParsed->manifest, .directory = headlessOnlyDir, .subPlugins = {}});
    manifests.emplace("UniversalPlugin",
                      PluginRuntime::ManifestEntry{
                              .manifest = univParsed->manifest, .directory = universalDir, .subPlugins = {}});

    const auto [selected, log] = Resolver::ResolveLoadSet(manifests);
    CHECK(selected.contains("UniversalPlugin"));
    if (Host::IsHeadless()) {
        CHECK(!selected.contains("PureUiMixed"));
        CHECK(!selected.contains("DesktopOnly"));
        CHECK(selected.contains("HeadlessOnly"));
    } else {
        CHECK(selected.contains("PureUiMixed"));
        CHECK(selected.contains("DesktopOnly"));
        CHECK(!selected.contains("HeadlessOnly"));
    }

    Storage::PluginStorage store{"TestPlugin", temp.path / "kv.json"};
    CHECK(store.set("count", std::int64_t{42}).has_value());
    CHECK(store.set("greeting", std::string{"hello"}).has_value());
    CHECK(store.getOr<std::int64_t>("count", 0) == 42);
    CHECK(store.getOr<std::string>("greeting", "") == "hello");
    CHECK(store.keys().size() == 2);

    const auto esmJsDir = writePluginManifest(
            temp.path,
            "EsmPlugin",
            R"({"name":"EsmPlugin","type":"js","format":"esm","entry":"main.mjs","preloadEntry":"preload.mjs","rendererEntry":"renderer.mjs"})");
    const auto esmParsed = Resolver::LoadParsedManifest(esmJsDir);
    CHECK(esmParsed.has_value());
    CHECK(esmParsed->manifest.format.has_value());
    CHECK(*esmParsed->manifest.format == "esm");

    const auto esmMixedDir = writePluginManifest(
            temp.path,
            "EsmMixed",
            R"({"name":"EsmMixed","type":"mixed","format":"esm","plugins":[{"id":"a","type":"js","entry":"a.js"},{"id":"b","type":"js","format":"cjs","entry":"b.js"}]})");
    const auto esmMixedParsed = Resolver::LoadParsedManifest(esmMixedDir);
    CHECK(esmMixedParsed.has_value());
    CHECK(esmMixedParsed->subPlugins.size() == 2);
    CHECK(esmMixedParsed->subPlugins[0].format == std::optional<std::string>{"esm"});
    CHECK(esmMixedParsed->subPlugins[1].format == std::optional<std::string>{"cjs"});

    const auto badFormatDir = writePluginManifest(
            temp.path, "BadFormat", R"({"name":"BadFormat","type":"js","format":"amd","entry":"main.js"})");
    CHECK(!Resolver::LoadParsedManifest(badFormatDir).has_value());

    const auto badNativeFormatDir =
            writePluginManifest(temp.path,
                                "BadNativeFormat",
                                R"({"name":"BadNativeFormat","type":"native","format":"esm","entry":"core.dll"})");
    CHECK(!Resolver::LoadParsedManifest(badNativeFormatDir).has_value());

    const auto sqliteManifestDir =
            writePluginManifest(temp.path,
                                "SqliteStoragePlugin",
                                R"({"name":"SqliteStoragePlugin","type":"js","storage":"sqlite","entry":"main.js"})");
    const auto sqliteManifestParsed = Resolver::LoadParsedManifest(sqliteManifestDir);
    CHECK(sqliteManifestParsed.has_value());
    CHECK(sqliteManifestParsed->manifest.storage == std::optional<std::string>{"sqlite"});

    const auto jsonManifestDir =
            writePluginManifest(temp.path,
                                "JsonStoragePlugin",
                                R"({"name":"JsonStoragePlugin","type":"native","storage":"json","entry":"core.dll"})");
    const auto jsonManifestParsed = Resolver::LoadParsedManifest(jsonManifestDir);
    CHECK(jsonManifestParsed.has_value());
    CHECK(jsonManifestParsed->manifest.storage == std::optional<std::string>{"json"});

    const auto badStorageManifestDir =
            writePluginManifest(temp.path,
                                "BadStoragePlugin",
                                R"({"name":"BadStoragePlugin","type":"js","storage":"xml","entry":"main.js"})");
    CHECK(!Resolver::LoadParsedManifest(badStorageManifestDir).has_value());
}

void testPluginTouchesView() {
    using namespace CloverNT::Plugin;
    using namespace CloverNT::Core::Plugin;

    Manifest jsManifest;
    jsManifest.name = "ViewProbe";
    jsManifest.type = "js";

    const JsPlugin mainOnly(jsManifest,
                            "plugins/ViewProbe",
                            std::filesystem::path{"plugins/ViewProbe/main.js"},
                            std::nullopt,
                            std::nullopt);
    const JsPlugin preloadOnly(jsManifest,
                               "plugins/ViewProbe",
                               std::nullopt,
                               std::filesystem::path{"plugins/ViewProbe/preload.js"},
                               std::nullopt);
    const JsPlugin rendererOnly(jsManifest,
                                "plugins/ViewProbe",
                                std::nullopt,
                                std::nullopt,
                                std::filesystem::path{"plugins/ViewProbe/renderer.js"});
    const JsPlugin fullView(jsManifest,
                            "plugins/ViewProbe",
                            std::filesystem::path{"plugins/ViewProbe/main.js"},
                            std::filesystem::path{"plugins/ViewProbe/preload.js"},
                            std::filesystem::path{"plugins/ViewProbe/renderer.js"});

    Manifest nativeManifest;
    nativeManifest.name  = "NativeProbe";
    nativeManifest.type  = "native";
    nativeManifest.entry = "NativeProbe.dll";
    const NativePlugin nativePlugin(nativeManifest, "plugins/NativeProbe", "plugins/NativeProbe/NativeProbe.dll");

    Manifest mixedManifest;
    mixedManifest.name = "EmptyMixedProbe";
    mixedManifest.type = "mixed";
    const MixedPlugin emptyMixed(mixedManifest, "plugins/EmptyMixedProbe", true);

    const Plugin basePlugin(nativeManifest, true);

    CHECK(!Resolver::PluginTouchesView(basePlugin));
    CHECK(!Resolver::PluginTouchesView(nativePlugin));
    CHECK(!Resolver::PluginTouchesView(emptyMixed));
    CHECK(!Resolver::PluginTouchesView(mainOnly));
    CHECK(Resolver::PluginTouchesView(preloadOnly));
    CHECK(Resolver::PluginTouchesView(rendererOnly));
    CHECK(Resolver::PluginTouchesView(fullView));
}

void testDisabledMarkerInResolveLoadSet() {
    using namespace CloverNT::Core::Plugin;

    TempDir temp("clover-disabled");

    const auto enabledDir =
            writePluginManifest(temp.path, "EnabledOne", R"({"name":"EnabledOne","type":"js","entry":"main.js"})");
    const auto disabledBaseDir =
            writePluginManifest(temp.path, "DisabledBase", R"({"name":"DisabledBase","type":"js","entry":"main.js"})");
    const auto hardDepDir = writePluginManifest(
            temp.path,
            "HardDependent",
            R"({"name":"HardDependent","type":"js","entry":"main.js","dependencies":{"DisabledBase":"*"}})");
    const auto optDepDir = writePluginManifest(
            temp.path,
            "OptionalDependent",
            R"({"name":"OptionalDependent","type":"js","entry":"main.js","optionalDependencies":{"DisabledBase":"*"}})");

    CHECK(!Resolver::IsPluginDirectoryDisabled(disabledBaseDir));
    {
        std::ofstream marker(disabledBaseDir / Resolver::kDisabledMarkerFile, std::ios::binary | std::ios::trunc);
        CHECK(static_cast<bool>(marker));
    }
    CHECK(Resolver::IsPluginDirectoryDisabled(disabledBaseDir));

    Resolver::ManifestMap manifests;
    manifests.emplace(
            std::string(Resolver::kCorePluginName),
            PluginRuntime::ManifestEntry{.manifest = Resolver::MakeCoreManifest(), .directory = {}, .subPlugins = {}});
    for (auto const& dir: {enabledDir, disabledBaseDir, hardDepDir, optDepDir}) {
        auto parsed = Resolver::LoadParsedManifest(dir);
        CHECK(parsed.has_value());
        auto pluginName = parsed->manifest.name;
        manifests.emplace(std::move(pluginName),
                          PluginRuntime::ManifestEntry{
                                  .manifest   = std::move(parsed->manifest),
                                  .directory  = dir,
                                  .subPlugins = std::move(parsed->subPlugins),
                          });
    }

    const auto [selected, log] = Resolver::ResolveLoadSet(manifests);
    CHECK(selected.contains("CloverCore"));
    CHECK(selected.contains("EnabledOne"));
    CHECK(selected.contains("OptionalDependent"));
    CHECK(!selected.contains("DisabledBase"));
    CHECK(!selected.contains("HardDependent"));
    CHECK(log.contains("HardDependent skipped because dependency DisabledBase is disabled"));

    std::filesystem::remove(disabledBaseDir / Resolver::kDisabledMarkerFile);
    CHECK(!Resolver::IsPluginDirectoryDisabled(disabledBaseDir));
    const auto [reselected, relog] = Resolver::ResolveLoadSet(manifests);
    CHECK(reselected.contains("DisabledBase"));
    CHECK(reselected.contains("HardDependent"));
    CHECK(relog.empty());
}

void testSortJsUnitOrderTopological() {
    using namespace CloverNT::Core::Plugin;
    using CloverNT::Plugin::Manifest;
    using CloverNT::Plugin::Version;

    const auto orderedKeys = [](std::vector<Resolver::JsUnitOrderNode> const& units,
                                std::vector<Manifest> const&                  loaded = {}) -> std::vector<std::string> {
        const auto               indices = Resolver::SortJsUnitOrder(units, loaded);
        std::vector<std::string> keys;
        keys.reserve(indices.size());
        for (const auto idx: indices) {
            keys.push_back(units.at(idx).key);
        }
        return keys;
    };

    const auto v100 = Version::parse("1.0.0").value();
    const auto v120 = Version::parse("1.2.0").value();
    const auto v200 = Version::parse("2.0.0").value();

    {
        Manifest chatFolders;
        chatFolders.name = "ChatFolders";
        chatFolders.type = "js";

        Manifest qqOreUi;
        qqOreUi.name = "QQ_OreUI";
        qqOreUi.type = "js";
        qqOreUi.dependencies.emplace("ThemeCore", v100);

        Manifest qqTelegram;
        qqTelegram.name = "QQ_Telegram";
        qqTelegram.type = "js";
        qqTelegram.dependencies.emplace("ThemeCore", v100);

        Manifest qqWinUi3;
        qqWinUi3.name = "QQ_WinUI3";
        qqWinUi3.type = "js";
        qqWinUi3.dependencies.emplace("ThemeCore", v100);

        Manifest themeCore;
        themeCore.name    = "ThemeCore";
        themeCore.type    = "js";
        themeCore.version = v100;

        const std::vector<Resolver::JsUnitOrderNode> units{
                {.key = "ChatFolders", .name = "ChatFolders", .loadSeq = 1, .manifest = chatFolders},
                {.key = "QQ_OreUI", .name = "QQ_OreUI", .loadSeq = 3, .manifest = qqOreUi},
                {.key = "QQ_Telegram", .name = "QQ_Telegram", .loadSeq = 4, .manifest = qqTelegram},
                {.key = "QQ_WinUI3", .name = "QQ_WinUI3", .loadSeq = 5, .manifest = qqWinUi3},
                {.key = "ThemeCore", .name = "ThemeCore", .loadSeq = 2, .manifest = themeCore},
        };

        const auto keys = orderedKeys(units);
        CHECK((keys == std::vector<std::string>{"ChatFolders", "ThemeCore", "QQ_OreUI", "QQ_Telegram", "QQ_WinUI3"}));
    }

    {
        Manifest consumer;
        consumer.name = "AlphaConsumer";
        consumer.type = "js";
        consumer.optionalDependencies.emplace("MidBase", v100);
        consumer.optionalDependencies.emplace("ZetaMismatch", v200);

        Manifest midBase;
        midBase.name    = "MidBase";
        midBase.type    = "js";
        midBase.version = v120; // satisfies ^1.0.0

        Manifest earlyHook;
        earlyHook.name = "OmegaEarlyHook";
        earlyHook.type = "js";
        earlyHook.loadBefore.emplace("MidBase", v100);

        Manifest zetaMismatch;
        zetaMismatch.name    = "ZetaMismatch";
        zetaMismatch.type    = "js";
        zetaMismatch.version = v100;

        const std::vector<Resolver::JsUnitOrderNode> units{
                {.key = "AlphaConsumer", .name = "AlphaConsumer", .loadSeq = 1, .manifest = consumer},
                {.key = "MidBase", .name = "MidBase", .loadSeq = 5, .manifest = midBase},
                {.key = "OmegaEarlyHook", .name = "OmegaEarlyHook", .loadSeq = 6, .manifest = earlyHook},
                {.key = "ZetaMismatch", .name = "ZetaMismatch", .loadSeq = 2, .manifest = zetaMismatch},
        };

        const auto keys = orderedKeys(units);
        CHECK((keys == std::vector<std::string>{"OmegaEarlyHook", "MidBase", "AlphaConsumer", "ZetaMismatch"}));
    }

    {
        Manifest zetaCore;
        zetaCore.name    = "ZetaCore";
        zetaCore.type    = "mixed";
        zetaCore.version = v100;

        Manifest middleNative;
        middleNative.name    = "MiddleNative";
        middleNative.type    = "native";
        middleNative.version = v100;
        middleNative.dependencies.emplace("ZetaCore", v100);

        Manifest alphaUi;
        alphaUi.name = "AlphaUi";
        alphaUi.type = "mixed";
        alphaUi.dependencies.emplace("MiddleNative", v100);

        const std::vector<Resolver::JsUnitOrderNode> units{
                {.key = "AlphaUi#a_panel", .name = "AlphaUi", .loadSeq = 4, .manifest = alphaUi},
                {.key = "AlphaUi#z_boot", .name = "AlphaUi", .loadSeq = 3, .manifest = alphaUi},
                {.key = "ZetaCore#a_extra", .name = "ZetaCore", .loadSeq = 2, .manifest = zetaCore},
                {.key = "ZetaCore#z_init", .name = "ZetaCore", .loadSeq = 1, .manifest = zetaCore},
        };
        const std::vector<Manifest> loadedManifests{zetaCore, middleNative, alphaUi};

        const auto keys = orderedKeys(units, loadedManifests);
        CHECK((keys ==
               std::vector<std::string>{"ZetaCore#z_init", "ZetaCore#a_extra", "AlphaUi#z_boot", "AlphaUi#a_panel"}));
    }

    {
        Manifest afterCycle;
        afterCycle.name = "AfterCycle";
        afterCycle.type = "js";
        afterCycle.optionalDependencies.emplace("CycleB", std::nullopt);

        Manifest cycleA;
        cycleA.name = "CycleA";
        cycleA.type = "js";
        cycleA.optionalDependencies.emplace("CycleB", std::nullopt);

        Manifest cycleB;
        cycleB.name = "CycleB";
        cycleB.type = "js";
        cycleB.optionalDependencies.emplace("CycleA", std::nullopt);

        const std::vector<Resolver::JsUnitOrderNode> units{
                {.key = "AfterCycle", .name = "AfterCycle", .loadSeq = 1, .manifest = afterCycle},
                {.key = "CycleA", .name = "CycleA", .loadSeq = 2, .manifest = cycleA},
                {.key = "CycleB", .name = "CycleB", .loadSeq = 3, .manifest = cycleB},
        };

        const auto keys = orderedKeys(units);
        CHECK((keys == std::vector<std::string>{"CycleA", "CycleB", "AfterCycle"}));
    }
}

void testManifestLoadOrderAdvisory() {
    using namespace CloverNT::Core::Plugin;
    using CloverNT::Plugin::Manifest;
    using CloverNT::Plugin::Version;

    TempDir temp("clover-load-order");

    {
        for (const std::string_view valid: {"first", "normal", "last"}) {
            const auto name   = std::string("ValidOrder_") + std::string(valid);
            const auto dir    = writePluginManifest(temp.path,
                                                    name,
                                                    std::string(R"({"name":")") + name +
                                                            R"(","type":"js","entry":"main.js","loadOrder":")" +
                                                            std::string(valid) + R"("})");
            const auto parsed = Resolver::LoadParsedManifest(dir);
            CHECK(parsed.has_value());
            CHECK(parsed->manifest.loadOrder == std::optional<std::string>{std::string(valid)});
        }

        const auto nullDir = writePluginManifest(
                temp.path, "NullOrder", R"({"name":"NullOrder","type":"js","entry":"main.js","loadOrder":null})");
        const auto nullParsed = Resolver::LoadParsedManifest(nullDir);
        CHECK(nullParsed.has_value());
        CHECK(!nullParsed->manifest.loadOrder.has_value());

        const auto badStrDir = writePluginManifest(
                temp.path, "BadOrderStr", R"({"name":"BadOrderStr","type":"js","entry":"main.js","loadOrder":"late"})");
        CHECK(!Resolver::LoadParsedManifest(badStrDir).has_value());

        const auto badTypeDir = writePluginManifest(
                temp.path, "BadOrderType", R"({"name":"BadOrderType","type":"js","entry":"main.js","loadOrder":1})");
        CHECK(!Resolver::LoadParsedManifest(badTypeDir).has_value());
    }

    auto makeManifest = [](std::string name, std::optional<std::string> loadOrder = std::nullopt) -> Manifest {
        Manifest m;
        m.name      = std::move(name);
        m.type      = "js";
        m.version   = Version{1, 0, 0};
        m.loadOrder = std::move(loadOrder);
        return m;
    };

    auto addEntry = [](Resolver::ManifestMap& map, Resolver::NameSet& sel, Manifest m) {
        auto name = m.name;
        sel.emplace(name);
        map.emplace(std::move(name),
                    PluginRuntime::ManifestEntry{.manifest = std::move(m), .directory = {}, .subPlugins = {}});
    };

    {
        Resolver::ManifestMap manifests;
        Resolver::NameSet     selected;
        addEntry(manifests, selected, makeManifest("AlphaLast", "last"));
        addEntry(manifests, selected, makeManifest("BetaNormal"));
        addEntry(manifests, selected, makeManifest("DeltaLast", "last"));
        addEntry(manifests, selected, makeManifest("GammaFirst", "first"));
        addEntry(manifests, selected, makeManifest("MidNormal", "normal"));
        addEntry(manifests, selected, makeManifest("ZetaFirst", "first"));

        const auto order = Resolver::SortLoadOrder(manifests, selected);
        CHECK(order.has_value());
        CHECK((*order == std::vector<std::string>{
                                 "GammaFirst", "ZetaFirst", "BetaNormal", "MidNormal", "AlphaLast", "DeltaLast"}));
    }

    {
        Resolver::ManifestMap manifests;
        Resolver::NameSet     selected;
        addEntry(manifests, selected, makeManifest("AlphaLast", "last"));
        addEntry(manifests, selected, makeManifest("AlphaNormal"));
        addEntry(manifests, selected, makeManifest("RealFirst", "first"));
        addEntry(manifests, selected, makeManifest("ZetaBase"));
        auto earlyConsumer = makeManifest("EarlyConsumer", "first");
        earlyConsumer.dependencies.emplace("ZetaBase", Version{1, 0, 0});
        addEntry(manifests, selected, std::move(earlyConsumer));

        const auto order = Resolver::SortLoadOrder(manifests, selected);
        CHECK(order.has_value());
        CHECK((*order ==
               std::vector<std::string>{"RealFirst", "ZetaBase", "EarlyConsumer", "AlphaNormal", "AlphaLast"}));
    }

    {
        Resolver::ManifestMap manifests;
        Resolver::NameSet     selected;
        addEntry(manifests, selected, makeManifest("AlphaNormal"));
        addEntry(manifests, selected, makeManifest("LastBase", "last"));

        auto firstDependsOnLast = makeManifest("FirstPlugin", "first");
        firstDependsOnLast.dependencies.emplace("LastBase", Version{1, 0, 0});
        addEntry(manifests, selected, std::move(firstDependsOnLast));

        auto normalDependsOnLast = makeManifest("ChildOfLast");
        normalDependsOnLast.dependencies.emplace("LastBase", Version{1, 0, 0});
        addEntry(manifests, selected, std::move(normalDependsOnLast));

        const auto order = Resolver::SortLoadOrder(manifests, selected);
        CHECK(order.has_value());
        CHECK((*order == std::vector<std::string>{"AlphaNormal", "LastBase", "FirstPlugin", "ChildOfLast"}));
    }

    {
        Resolver::ManifestMap manifests;
        Resolver::NameSet     selected;
        addEntry(manifests, selected, makeManifest("OtherNormal"));
        addEntry(manifests, selected, makeManifest("NormalTarget"));
        auto lastBeforeTarget = makeManifest("LastPlugin", "last");
        lastBeforeTarget.loadBefore.emplace("NormalTarget", Version{1, 0, 0});
        addEntry(manifests, selected, std::move(lastBeforeTarget));

        const auto order = Resolver::SortLoadOrder(manifests, selected);
        CHECK(order.has_value());
        CHECK((*order == std::vector<std::string>{"OtherNormal", "LastPlugin", "NormalTarget"}));
    }

    {
        auto alphaLast = makeManifest("AlphaSlim", "last");
        auto midNormal = makeManifest("MidCore");
        auto zetaFirst = makeManifest("ZetaEarly", "first");
        auto childNorm = makeManifest("BetaChild");
        childNorm.dependencies.emplace("MidCore", Version{1, 0, 0});

        const std::vector<Resolver::JsUnitOrderNode> units{
                {.key = "AlphaSlim#u1", .name = "AlphaSlim", .loadSeq = 1, .manifest = alphaLast},
                {.key = "AlphaSlim#u2", .name = "AlphaSlim", .loadSeq = 2, .manifest = alphaLast},
                {.key = "BetaChild", .name = "BetaChild", .loadSeq = 3, .manifest = childNorm},
                {.key = "MidCore", .name = "MidCore", .loadSeq = 4, .manifest = midNormal},
                {.key = "ZetaEarly", .name = "ZetaEarly", .loadSeq = 5, .manifest = zetaFirst},
        };

        const auto               indices = Resolver::SortJsUnitOrder(units);
        std::vector<std::string> keys;
        keys.reserve(indices.size());
        for (const auto idx: indices) {
            keys.push_back(units[idx].key);
        }
        CHECK((keys == std::vector<std::string>{"ZetaEarly", "MidCore", "BetaChild", "AlphaSlim#u1", "AlphaSlim#u2"}));
    }
}

void TestNativeRendererEntryManifestParsing() {
    using namespace CloverNT::Core::Plugin;

    TempDir    temp("clover-native-renderer");
    const auto curPlat = std::string(CloverNT::Utils::System::GetCurrentPlatformName());

    {
        const auto dir    = writePluginManifest(temp.path, "NativeWithRenderer", std::string(R"({
            "name":"NativeWithRenderer",
            "type":"native",
            "version":"1.0.0",
            "platform":")") + curPlat + R"(",
            "entry":"PluginMain.dll",
            "rendererEntry":"PluginRenderer.dll"
        })");
        const auto parsed = Resolver::LoadParsedManifest(dir);
        CHECK(parsed.has_value());
        CHECK(parsed->manifest.entry == "PluginMain.dll");
        CHECK(parsed->manifest.rendererEntry == std::optional<std::string>{"PluginRenderer.dll"});
    }

    {
        const auto dir    = writePluginManifest(temp.path,
                                                "MixedNativeRenderer",
                                                std::string(R"({
            "name":"MixedNativeRenderer",
            "type":"mixed",
            "version":"1.0.0",
            "plugins":[
                {"id":"core","type":"native","entry":"Main.dll","rendererEntry":"Renderer.dll","platform":")") +
                                                        curPlat + R"("}
            ]
        })");
        const auto parsed = Resolver::LoadParsedManifest(dir);
        CHECK(parsed.has_value());
        CHECK(parsed->subPlugins.size() == 1);
        CHECK(parsed->subPlugins[0].rendererEntry == std::optional<std::string>{"Renderer.dll"});
    }

    {
        const auto dir = writePluginManifest(temp.path,
                                             "BadNativeRendererTraversal",
                                             R"({
            "name":"BadNativeRendererTraversal",
            "type":"native",
            "entry":"Main.dll",
            "rendererEntry":"../escape.dll"
        })");
        CHECK(!Resolver::LoadParsedManifest(dir).has_value());
    }

    {
        const auto dir = writePluginManifest(temp.path,
                                             "BadNativePreload",
                                             R"({
            "name":"BadNativePreload",
            "type":"native",
            "entry":"Main.dll",
            "preloadEntry":"preload.js"
        })");
        CHECK(!Resolver::LoadParsedManifest(dir).has_value());
    }

    {
        const auto dir    = writePluginManifest(temp.path,
                                                "PureRendererNative",
                                                R"({
            "name":"PureRendererNative",
            "type":"native",
            "version":"1.0.0",
            "rendererEntry":"bin/RendererOnly.dll",
            "rendererOptions":{"loadStage":"early","bindShim":false}
        })");
        const auto parsed = Resolver::LoadParsedManifest(dir);
        CHECK(parsed.has_value());
        CHECK(parsed->manifest.entry.empty());
        CHECK(parsed->manifest.rendererEntry == std::optional<std::string>{"bin/RendererOnly.dll"});
        CHECK(parsed->manifest.rendererOptions.has_value());
        CHECK(parsed->manifest.rendererOptions->loadStage == "early");
        CHECK(!parsed->manifest.rendererOptions->bindShim);
        if (CloverNT::Host::IsHeadless()) {
            CHECK(!Resolver::SupportsCurrentRuntime(parsed->manifest));
        } else {
            CHECK(Resolver::SupportsCurrentRuntime(parsed->manifest));
        }
    }

    {
        const auto dir    = writePluginManifest(temp.path,
                                                "MixedPureRendererNative",
                                                std::string(R"({
            "name":"MixedPureRendererNative",
            "type":"mixed",
            "version":"1.0.0",
            "plugins":[
                {"id":"ui-native","type":"native","rendererEntry":"RendererOnly.dll","rendererOptions":{"loadStage":"ready","bindShim":true},"platform":")") +
                                                        curPlat + R"("}
            ]
        })");
        const auto parsed = Resolver::LoadParsedManifest(dir);
        CHECK(parsed.has_value());
        if (CloverNT::Host::IsHeadless()) {
            CHECK(parsed->subPlugins.empty());
        } else {
            CHECK(parsed->subPlugins.size() == 1);
            CHECK(parsed->subPlugins[0].entry.empty());
            CHECK(parsed->subPlugins[0].rendererEntry == std::optional<std::string>{"RendererOnly.dll"});
            CHECK(parsed->subPlugins[0].rendererOptions.has_value());
            CHECK(parsed->subPlugins[0].rendererOptions->loadStage == "ready");
            CHECK(parsed->subPlugins[0].rendererOptions->bindShim);
        }
    }
    {
        const auto dir = writePluginManifest(temp.path,
                                             "BadRendererStage",
                                             R"({
            "name":"BadRendererStage",
            "type":"native",
            "rendererEntry":"Renderer.dll",
            "rendererOptions":{"loadStage":"invalid"}
        })");
        CHECK(!Resolver::LoadParsedManifest(dir).has_value());
    }
    {
        const auto dir = writePluginManifest(temp.path,
                                             "BadRendererBindShim",
                                             R"({
            "name":"BadRendererBindShim",
            "type":"native",
            "rendererEntry":"Renderer.dll",
            "rendererOptions":{"bindShim":"yes"}
        })");
        CHECK(!Resolver::LoadParsedManifest(dir).has_value());
    }
    {
        const auto dir = writePluginManifest(temp.path,
                                             "NativeNeitherEntry",
                                             R"({
            "name":"NativeNeitherEntry",
            "type":"native"
        })");
        CHECK(!Resolver::LoadParsedManifest(dir).has_value());
    }
}

void TestPluginContextAndDecoupledPluginBase() {
    using namespace CloverNT::Plugin;

    TempDir  tmp("clover-plugin-ctx");
    Manifest manifest;
    manifest.name        = "ContextDemo";
    manifest.version     = Version(1, 2, 3);
    manifest.type        = "native";
    manifest.entry       = "ContextDemo.dll";
    manifest.description = "PluginContext test";

    auto native = std::make_shared<NativePlugin>(manifest, tmp.path, tmp.path / "ContextDemo.dll");

    struct DemoBasePlugin final : PluginBase {
        [[nodiscard]] auto exposedContext() const -> PluginContext {
            return context();
        }
    };

    DemoBasePlugin base;
    base.bindSelf(*native);
    const auto ctx = base.exposedContext();
    CHECK(&ctx.plugin() == native.get());
    CHECK(ctx.name() == "ContextDemo");
    CHECK(ctx.ownerKey() == native->ownerKey());
    CHECK(ctx.manifest().version == Version(1, 2, 3));
    CHECK(ctx.directory() == tmp.path);
    CHECK(!ctx.dataDir().empty());
    CHECK(!ctx.configDir().empty());
    CHECK(&ctx.logger() == &native->logger());
    CHECK(ctx.storage().isOpen());
    CloverNT::Storage::PluginStorage::closeForPlugin("ContextDemo");
    base.clearSelf();
}

} // namespace

int main() {
    return CloverNT::Test::RunSuite("CloverPluginTests", [] {
        testOwnerKeyRegistryAndLifetime();
        testPluginLoaderUnitProtocol();
        testMixedManifestParsingAndValidation();
        testResolveLoadSetWithMixedPlatformUnits();
        testMixedPluginContainerBasics();
        testEnvironmentAndStorageFacilities();
        testPluginTouchesView();
        testDisabledMarkerInResolveLoadSet();
        testSortJsUnitOrderTopological();
        testManifestLoadOrderAdvisory();
        TestNativeRendererEntryManifestParsing();
        TestPluginContextAndDecoupledPluginBase();
    });
}
