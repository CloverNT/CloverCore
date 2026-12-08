#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/EsmResolver.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return nullptr;
}
} // namespace CloverNT::Plugin

namespace {

using namespace CloverNT::Core::Modules::bridge;

int gAssertions = 0;

void checkImpl(const bool cond, const char* expr, const char* file, const int line) {
    ++gAssertions;
    if (!cond) {
        std::cerr << "[FAIL] " << file << ":" << line << " assertion failed: " << expr << "\n";
        throw std::runtime_error(std::string("Assertion failed: ") + expr);
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

struct TempDir {
    std::filesystem::path path;

    explicit TempDir(const std::string_view prefix) {
        static std::atomic counter{0};
        const auto         stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               (std::string(prefix) + "-" + std::to_string(stamp) + "-" + std::to_string(++counter));
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void writeTextFile(const std::filesystem::path& p, const std::string_view content) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out << content;
}

auto utf8Path(const std::u8string_view s) -> std::filesystem::path {
    return std::filesystem::path{s};
}

void testFileUrlRoundTripAndSecurity() {
    TempDir tmp("clover-esm-url");

    const auto specialFile = tmp.path / utf8Path(u8"插件 目录") / utf8Path(u8"entry #1 %25 {v}.mjs");
    writeTextFile(specialFile, "export const ok = true;\n");
    CHECK(std::filesystem::is_regular_file(specialFile));

    const std::string url = EsmResolver::pathToFileUrl(specialFile);
    CHECK(url.starts_with("file:///"));
    CHECK(url.find('?') == std::string::npos);
    CHECK(url.find('#') == std::string::npos);
    CHECK(url.find(' ') == std::string::npos);

    const auto roundTrip = EsmResolver::fileUrlToPath(url);
    CHECK(roundTrip.has_value());
    CHECK(std::filesystem::equivalent(*roundTrip, specialFile));

    const auto withQuery = EsmResolver::fileUrlToPath(url + "?custom=1#frag");
    CHECK(withQuery.has_value());
    CHECK(std::filesystem::equivalent(*withQuery, specialFile));

    const auto badSlash = EsmResolver::fileUrlToPath(url + "%2F..%2Fsecret.js");
    CHECK(!badSlash.has_value());
}

void testDeclaredFormatPrecedence() {
    TempDir tmp("clover-esm-fmt");

    const auto pluginDir = tmp.path / "MyPlugin";
    writeTextFile(pluginDir / "a.mjs", "");
    writeTextFile(pluginDir / "b.cjs", "");
    writeTextFile(pluginDir / "c.json", "{}");
    writeTextFile(pluginDir / "d.node", "");
    writeTextFile(pluginDir / "plain.js", "");

    CHECK(EsmResolver::detectDeclaredFormat(pluginDir / "a.mjs", pluginDir) == EsmModuleFormat::Esm);
    CHECK(EsmResolver::detectDeclaredFormat(pluginDir / "b.cjs", pluginDir) == EsmModuleFormat::Cjs);
    CHECK(EsmResolver::detectDeclaredFormat(pluginDir / "c.json", pluginDir) == EsmModuleFormat::Json);
    CHECK(EsmResolver::detectDeclaredFormat(pluginDir / "d.node", pluginDir) == EsmModuleFormat::Addon);
    CHECK(EsmResolver::detectDeclaredFormat(pluginDir / "plain.js", pluginDir) == EsmModuleFormat::Unknown);
    CHECK(EsmResolver::detectDeclaredFormat(pluginDir / "plain.js", pluginDir, "esm") == EsmModuleFormat::Esm);
    CHECK(EsmResolver::detectDeclaredFormat(pluginDir / "plain.js", pluginDir, "cjs") == EsmModuleFormat::Cjs);

    writeTextFile(pluginDir / "sub" / "package.json", R"({"type":"commonjs"})");
    writeTextFile(pluginDir / "sub" / "inner.js", "");
    CHECK(EsmResolver::detectDeclaredFormat(pluginDir / "sub" / "inner.js", pluginDir, "esm") == EsmModuleFormat::Cjs);

    writeTextFile(pluginDir / "node_modules" / "dep" / "index.js", "");
    CHECK(EsmResolver::detectDeclaredFormat(pluginDir / "node_modules" / "dep" / "index.js", pluginDir, "esm") ==
          EsmModuleFormat::Unknown);
}

void testSdkBuiltinsAndNodeBuiltins() {
    TempDir tmp("clover-esm-sdk");

    const auto coreDir = tmp.path / "core";
    const auto sdkDir  = coreDir / "framework" / "sdk";
    writeTextFile(sdkDir / "sdk" / "index.js", "export {};\n");
    writeTextFile(sdkDir / "sdk" / "nt.js", "export {};\n");
    writeTextFile(sdkDir / "sdk" / "msg.js", "export {};\n");
    writeTextFile(sdkDir / "sdk" / "future-feature.js", "export {};\n");
    writeTextFile(sdkDir / "sdk" / "builtins" / "nt.js", "export {};\n");
    writeTextFile(sdkDir / "sdk" / "builtins" / "events.js", "export {};\n");
    writeTextFile(sdkDir / "sdk" / "builtins" / "future-builtin.js", "export {};\n");
    writeTextFile(sdkDir / "sdk" / "builtins" / "ambient.d.js", "export {};\n");
    writeTextFile(sdkDir / "sdk" / "builtins" / "electron-headless.js", "export {};\n");
    writeTextFile(sdkDir / "shared" / "wire.js", "export {};\n");
    writeTextFile(coreDir / "outside.js", "export {};\n");

    const auto pluginEntry = tmp.path / "plugins" / "Demo" / "main.mjs";
    writeTextFile(pluginEntry, "export default () => {};\n");

    EsmResolveOptions opts{
            .referrerPath = pluginEntry,
            .referrerUrl  = EsmResolver::pathToFileUrl(pluginEntry),
            .coreDir      = coreDir,
            .pluginDir    = pluginEntry.parent_path(),
            .isHeadless   = false,
            .isNodeBuiltin =
                    [](const std::string_view s) {
                        return s == "fs" || s == "node:fs" || s == "path" || s == "node:path";
                    },
    };

    const auto sdkMain = EsmResolver::resolve("@clovernt/sdk", opts);
    CHECK(sdkMain.has_value());
    CHECK(sdkMain->kind == EsmResolvedKind::SdkFile);
    CHECK(std::filesystem::equivalent(sdkMain->filePath, sdkDir / "sdk" / "index.js"));
    CHECK(sdkMain->url.find("?v=") == std::string::npos);

    const auto cloverNt = EsmResolver::resolve("clover:nt", opts);
    CHECK(cloverNt.has_value());
    CHECK(cloverNt->kind == EsmResolvedKind::SdkFile);
    CHECK(std::filesystem::equivalent(cloverNt->filePath, sdkDir / "sdk" / "builtins" / "nt.js"));

    const auto cloverMsg = EsmResolver::resolve("clover:msg", opts);
    CHECK(cloverMsg.has_value());
    CHECK(std::filesystem::equivalent(cloverMsg->filePath, sdkDir / "sdk" / "msg.js"));

    const auto cloverFutureBuiltin = EsmResolver::resolve("clover:future-builtin", opts);
    CHECK(cloverFutureBuiltin.has_value());
    CHECK(std::filesystem::equivalent(cloverFutureBuiltin->filePath,
                                      sdkDir / "sdk" / "builtins" / "future-builtin.js"));

    const auto cloverFutureSdk = EsmResolver::resolve("clover:future-feature", opts);
    CHECK(cloverFutureSdk.has_value());
    CHECK(std::filesystem::equivalent(cloverFutureSdk->filePath, sdkDir / "sdk" / "future-feature.js"));

    const auto sdkSharedWire = EsmResolver::resolve("@clovernt/sdk/shared/wire", opts);
    CHECK(sdkSharedWire.has_value());
    CHECK(std::filesystem::equivalent(sdkSharedWire->filePath, sdkDir / "shared" / "wire.js"));

    const auto traversal = EsmResolver::resolve("@clovernt/sdk/../../outside.js", opts);
    CHECK(!traversal.has_value());
    CHECK(!EsmResolver::resolve("clover:../outside", opts).has_value());
    CHECK(!EsmResolver::resolve("clover:ambient.d", opts).has_value());

    CHECK(!EsmResolver::resolve("clover:nonexistent", opts).has_value());

    const auto desktopElectron = EsmResolver::resolve("electron", opts);
    CHECK(desktopElectron.has_value());
    CHECK(desktopElectron->kind == EsmResolvedKind::BuiltinOrCjs);
    CHECK(desktopElectron->cjsRequest == "electron");

    opts.isHeadless             = true;
    const auto headlessElectron = EsmResolver::resolve("electron", opts);
    CHECK(headlessElectron.has_value());
    CHECK(headlessElectron->kind == EsmResolvedKind::SdkFile);
    CHECK(std::filesystem::equivalent(headlessElectron->filePath,
                                      sdkDir / "sdk" / "builtins" / "electron-headless.js"));
    const auto bareFs = EsmResolver::resolve("fs", opts);
    CHECK(bareFs.has_value());
    CHECK(bareFs->kind == EsmResolvedKind::BuiltinOrCjs);
    CHECK(bareFs->url == "node:fs");

    CHECK(!EsmResolver::resolve("node:definitely_not_real", opts).has_value());
    CHECK(!EsmResolver::resolve("https://example.com/mod.mjs", opts).has_value());
}

void testPackageExportsImportsAndRelativeResolution() {
    TempDir tmp("clover-esm-pkg");

    const auto pluginDir = tmp.path / "plugins" / "PkgPlugin";
    writeTextFile(pluginDir / "package.json", R"({
        "name": "pkg-plugin",
        "type": "module",
        "imports": {
            "#internal/*": {
                "import": "./src/internal/*.js"
            }
        },
        "exports": {
            "./public": "./src/public.js"
        }
    })");
    writeTextFile(pluginDir / "src" / "main.js", "export {};\n");
    writeTextFile(pluginDir / "src" / "helper.js", "export {};\n");
    writeTextFile(pluginDir / "src" / "data.json", R"({"v":1})");
    writeTextFile(pluginDir / "src" / "public.js", "export {};\n");
    writeTextFile(pluginDir / "src" / "internal" / "math.js", "export {};\n");

    const auto esmDep = pluginDir / "node_modules" / "@scope" / "modern-pkg";
    writeTextFile(esmDep / "package.json", R"({
        "name": "@scope/modern-pkg",
        "type": "module",
        "exports": {
            ".": {
                "import": "./dist/index.js",
                "require": "./dist/index.cjs"
            },
            "./features/*": "./dist/features/*.js",
            "./features/private/*": null
        }
    })");
    writeTextFile(esmDep / "dist" / "index.js", "export const m = 1;\n");
    writeTextFile(esmDep / "dist" / "index.cjs", "module.exports = {};\n");
    writeTextFile(esmDep / "dist" / "features" / "chat.js", "export {};\n");
    writeTextFile(esmDep / "dist" / "features" / "private" / "secret.js", "export {};\n");

    const auto cjsDep = pluginDir / "node_modules" / "legacy-cjs";
    writeTextFile(cjsDep / "package.json", R"({
        "name": "legacy-cjs",
        "type": "commonjs",
        "main": "lib/index.js"
    })");
    writeTextFile(cjsDep / "lib" / "index.js", "module.exports = { ok: true };\n");

    const EsmResolveOptions opts{
            .referrerPath = pluginDir / "src" / "main.js",
            .referrerUrl  = EsmResolver::pathToFileUrl(pluginDir / "src" / "main.js"),
            .pluginDir    = pluginDir,
    };

    const auto relExplicit = EsmResolver::resolve("./helper.js", opts);
    CHECK(relExplicit.has_value());
    CHECK(relExplicit->kind == EsmResolvedKind::File);
    CHECK(relExplicit->format == EsmModuleFormat::Esm);

    const auto relExtless = EsmResolver::resolve("./helper", opts);
    CHECK(relExtless.has_value());
    CHECK(std::filesystem::equivalent(relExtless->filePath, pluginDir / "src" / "helper.js"));

    const auto relJson = EsmResolver::resolve("./data.json", opts);
    CHECK(relJson.has_value());
    CHECK(relJson->format == EsmModuleFormat::Json);

    const auto subImp = EsmResolver::resolve("#internal/math", opts);
    CHECK(subImp.has_value());
    CHECK(std::filesystem::equivalent(subImp->filePath, pluginDir / "src" / "internal" / "math.js"));

    const auto selfRef = EsmResolver::resolve("pkg-plugin/public", opts);
    CHECK(selfRef.has_value());
    CHECK(std::filesystem::equivalent(selfRef->filePath, pluginDir / "src" / "public.js"));

    const auto scopedRoot = EsmResolver::resolve("@scope/modern-pkg", opts);
    CHECK(scopedRoot.has_value());
    CHECK(scopedRoot->kind == EsmResolvedKind::File);
    CHECK(scopedRoot->format == EsmModuleFormat::Esm);
    CHECK(std::filesystem::equivalent(scopedRoot->filePath, esmDep / "dist" / "index.js"));

    const auto scopedFeature = EsmResolver::resolve("@scope/modern-pkg/features/chat", opts);
    CHECK(scopedFeature.has_value());
    CHECK(std::filesystem::equivalent(scopedFeature->filePath, esmDep / "dist" / "features" / "chat.js"));

    const auto blockedPrivate = EsmResolver::resolve("@scope/modern-pkg/features/private/secret", opts);
    CHECK(!blockedPrivate.has_value());

    const auto unexported = EsmResolver::resolve("@scope/modern-pkg/dist/index.js", opts);
    CHECK(!unexported.has_value());

    const auto legacyPkg = EsmResolver::resolve("legacy-cjs", opts);
    CHECK(legacyPkg.has_value());
    CHECK(legacyPkg->kind == EsmResolvedKind::BuiltinOrCjs);
    CHECK(legacyPkg->format == EsmModuleFormat::Cjs);
    CHECK(std::filesystem::equivalent(legacyPkg->filePath, cjsDep / "lib" / "index.js"));
}

} // namespace

int main() {
    try {
        testFileUrlRoundTripAndSecurity();
        testDeclaredFormatPrecedence();
        testSdkBuiltinsAndNodeBuiltins();
        testPackageExportsImportsAndRelativeResolution();
        std::cout << "[OK] CloverEsmResolverTests passed (" << gAssertions << " assertions)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "[FATAL] CloverEsmResolverTests failed: " << ex.what() << "\n";
        return 1;
    }
}
