#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/EsmResolver.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

namespace {

    [[nodiscard]] auto makeResolveError(std::string message, const CommonErrorCode code = CommonErrorCode::NotFound)
            -> std::unexpected<Error> {
        return unexpected(makeError(ErrorCategory::Plugin, code, std::move(message)));
    }

    [[nodiscard]] auto utf8FromPath(const std::filesystem::path& p) -> std::string {
        const auto u8 = p.u8string();
        return {reinterpret_cast<const char*>(u8.data()), u8.size()};
    }

    [[nodiscard]] auto utf8ToPath(const std::string_view text) -> std::filesystem::path {
        return {std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size())};
    }

    [[nodiscard]] auto toLowerAscii(const std::string_view input) -> std::string {
        std::string out;
        out.reserve(input.size());
        for (const unsigned char ch: input) {
            out.push_back(static_cast<char>(std::tolower(ch)));
        }
        return out;
    }

    [[nodiscard]] int hexDigit(const char ch) noexcept {
        if (ch >= '0' && ch <= '9') {
            return ch - '0';
        }
        if (ch >= 'a' && ch <= 'f') {
            return ch - 'a' + 10;
        }
        if (ch >= 'A' && ch <= 'F') {
            return ch - 'A' + 10;
        }
        return -1;
    }

    void appendPercentEncodedByte(std::string& out, const unsigned char byte) {
        static constexpr char kHex[] = "0123456789ABCDEF";
        out.push_back('%');
        out.push_back(kHex[(byte >> 4) & 0x0F]);
        out.push_back(kHex[byte & 0x0F]);
    }

    [[nodiscard]] bool shouldEncodePathChar(const unsigned char ch) noexcept {
        if (ch <= 0x1F || ch >= 0x7F) {
            return true;
        }
        switch (ch) {
        case ' ':
        case '"':
        case '#':
        case '%':
        case '<':
        case '>':
        case '?':
        case '^':
        case '`':
        case '{':
        case '|':
        case '}':
            return true;
        default:
            return false;
        }
    }

    [[nodiscard]] auto percentEncodePathSegmentChars(const std::string_view utf8, const bool convertBackslash)
            -> std::string {
        std::string out;
        out.reserve(utf8.size() + 16);
        for (const char rawCh: utf8) {
            const auto ch = static_cast<unsigned char>(rawCh);
            if (ch == '\\') {
                if (convertBackslash) {
                    out.push_back('/');
                } else {
                    appendPercentEncodedByte(out, ch);
                }
                continue;
            }
            if (shouldEncodePathChar(ch)) {
                appendPercentEncodedByte(out, ch);
            } else {
                out.push_back(rawCh);
            }
        }
        return out;
    }

    [[nodiscard]] auto percentDecodePathname(const std::string_view input, bool& hadEncodedSlashOrNull) -> std::string {
        hadEncodedSlashOrNull = false;
        std::string out;
        out.reserve(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (input[i] == '%' && i + 2 < input.size()) {
                const int hi = hexDigit(input[i + 1]);
                const int lo = hexDigit(input[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    const auto decoded = static_cast<unsigned char>((hi << 4) | lo);
                    if (decoded == 0x00 || decoded == '/'
#if defined(CloverNT_SYSTEM_WINDOWS)
                        || decoded == '\\'
#endif
                    ) {
                        hadEncodedSlashOrNull = true;
                    }
                    out.push_back(static_cast<char>(decoded));
                    i += 2;
                    continue;
                }
            }
            out.push_back(input[i]);
        }
        return out;
    }

    [[nodiscard]] bool isRegularFile(const std::filesystem::path& p) noexcept {
        std::error_code ec;
        return std::filesystem::is_regular_file(p, ec) && !ec;
    }

    [[nodiscard]] bool isDirectory(const std::filesystem::path& p) noexcept {
        std::error_code ec;
        return std::filesystem::is_directory(p, ec) && !ec;
    }

    [[nodiscard]] auto normalizeExistingPath(const std::filesystem::path& p) -> std::filesystem::path {
        std::error_code ec;
        if (const auto abs = std::filesystem::absolute(p, ec); !ec) {
            return abs.lexically_normal();
        }
        return p.lexically_normal();
    }

    [[nodiscard]] auto readJsonObject(const std::filesystem::path& pkgPath) -> std::optional<nlohmann::json> {
        std::ifstream input(pkgPath, std::ios::binary);
        if (!input) {
            return std::nullopt;
        }
        auto parsed = nlohmann::json::parse(input, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object()) {
            return std::nullopt;
        }
        return parsed;
    }

    [[nodiscard]] auto sanitizeBuiltinSubpath(const std::string_view raw) -> std::string {
        if (raw.empty() || raw.front() == '/' || raw.back() == '/') {
            return {};
        }
        for (const unsigned char ch: raw) {
            if (ch <= 0x1F || ch == '\\' || ch == ':' || ch == '?' || ch == '#' || ch == '%') {
                return {};
            }
        }
        std::size_t start = 0;
        while (start < raw.size()) {
            const auto slash = raw.find('/', start);
            const auto seg   = slash == std::string_view::npos ? raw.substr(start) : raw.substr(start, slash - start);
            if (seg.empty() || seg == "." || seg == "..") {
                return {};
            }
            if (slash == std::string_view::npos) {
                break;
            }
            start = slash + 1;
        }
        if (raw.ends_with(".d") || raw.ends_with(".d.js") || raw.ends_with(".d.mjs") || raw.ends_with(".d.ts")) {
            return {};
        }
        return std::string{raw};
    }

    void appendBuiltinSubpathCandidates(std::vector<std::string>& out,
                                        const std::string_view    prefix,
                                        const std::string_view    subpath) {
        std::string base;
        base.reserve(prefix.size() + subpath.size());
        base.append(prefix);
        base.append(subpath);

        if (subpath.ends_with(".js") || subpath.ends_with(".mjs") || subpath.ends_with(".cjs")) {
            out.push_back(std::move(base));
            return;
        }
        out.push_back(base + ".js");
        out.push_back(base + "/index.js");
    }

    [[nodiscard]] auto mapBuiltinRelativePaths(const std::string_view spec, const bool isHeadless)
            -> std::vector<std::string> {
        if (isHeadless && spec == "electron") {
            return {"sdk/builtins/electron-headless.js"};
        }
        if (spec == "@clovernt/sdk") {
            return {"sdk/index.js"};
        }
        if (spec.starts_with("@clovernt/sdk/")) {
            const auto sub = sanitizeBuiltinSubpath(spec.substr(std::string_view{"@clovernt/sdk/"}.size()));
            if (sub.empty()) {
                return {};
            }
            std::vector<std::string> candidates;
            candidates.reserve(4);
            appendBuiltinSubpathCandidates(candidates, "sdk/", sub);
            appendBuiltinSubpathCandidates(candidates, "", sub);
            return candidates;
        }
        if (spec.starts_with("clover:")) {
            const auto sub = sanitizeBuiltinSubpath(spec.substr(std::string_view{"clover:"}.size()));
            if (sub.empty()) {
                return {};
            }
            std::vector<std::string> candidates;
            candidates.reserve(4);
            appendBuiltinSubpathCandidates(candidates, "sdk/builtins/", sub);
            appendBuiltinSubpathCandidates(candidates, "sdk/", sub);
            return candidates;
        }
        return {};
    }

    [[nodiscard]] bool isInsideNodeModules(const std::filesystem::path& p) {
        for (const auto& part: p) {
            if (utf8FromPath(part) == "node_modules") {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] auto findNearestPackageType(const std::filesystem::path& filePath,
                                              const std::filesystem::path& boundaryDir)
            -> std::optional<EsmModuleFormat> {
        std::filesystem::path cur = normalizeExistingPath(filePath).parent_path();
        const auto            end = boundaryDir.empty() ? std::filesystem::path{} : normalizeExistingPath(boundaryDir);
        while (!cur.empty()) {
            const auto pkgFile = cur / "package.json";
            if (isRegularFile(pkgFile)) {
                if (const auto pkg = readJsonObject(pkgFile)) {
                    if (const auto it = pkg->find("type"); it != pkg->end() && it->is_string()) {
                        const auto& typeStr = it->get_ref<const std::string&>();
                        if (typeStr == "module") {
                            return EsmModuleFormat::Esm;
                        }
                        if (typeStr == "commonjs") {
                            return EsmModuleFormat::Cjs;
                        }
                    }
                }
            }
            if (!end.empty() && cur == end) {
                break;
            }
            if (utf8FromPath(cur.filename()) == "node_modules") {
                break;
            }
            const auto parent = cur.parent_path();
            if (parent == cur) {
                break;
            }
            cur = parent;
        }
        return std::nullopt;
    }

    enum class TargetSelectResult {
        Matched,
        NotFound,
        ExplicitNull,
    };

    struct SelectedTarget {
        TargetSelectResult status{TargetSelectResult::NotFound};
        std::string        value;
    };

    [[nodiscard]] auto replaceStar(const std::string_view target, const std::string_view replacement) -> std::string {
        std::string out;
        out.reserve(target.size() + replacement.size());
        for (const char ch: target) {
            if (ch == '*') {
                out.append(replacement);
            } else {
                out.push_back(ch);
            }
        }
        return out;
    }

    [[nodiscard]] auto resolvePackageTargetValue(const nlohmann::json&             target,
                                                 const std::optional<std::string>& patternMatch) -> SelectedTarget {
        if (target.is_null()) {
            return {.status = TargetSelectResult::ExplicitNull, .value = {}};
        }
        if (target.is_string()) {
            const auto& raw = target.get_ref<const std::string&>();
            return {
                    .status = TargetSelectResult::Matched,
                    .value  = patternMatch ? replaceStar(raw, *patternMatch) : raw,
            };
        }
        if (target.is_array()) {
            bool sawNull = false;
            for (const auto& elem: target) {
                auto res = resolvePackageTargetValue(elem, patternMatch);
                if (res.status == TargetSelectResult::Matched) {
                    return res;
                }
                if (res.status == TargetSelectResult::ExplicitNull) {
                    sawNull = true;
                }
            }
            return {.status = sawNull ? TargetSelectResult::ExplicitNull : TargetSelectResult::NotFound, .value = {}};
        }
        if (target.is_object()) {
            static constexpr std::string_view kConditions[] = {"node", "import", "module-sync", "default"};
            for (const auto cond: kConditions) {
                const auto it = target.find(cond);
                if (it == target.end()) {
                    continue;
                }
                if (auto res = resolvePackageTargetValue(*it, patternMatch);
                    res.status != TargetSelectResult::NotFound) {
                    return res;
                }
            }
        }
        return {.status = TargetSelectResult::NotFound, .value = {}};
    }

    [[nodiscard]] auto matchPatternMap(const nlohmann::json& mapObj, const std::string_view key) -> SelectedTarget {
        if (const auto exact = mapObj.find(key); exact != mapObj.end() && key.find('*') == std::string_view::npos) {
            return resolvePackageTargetValue(*exact, std::nullopt);
        }

        const nlohmann::json* bestTarget = nullptr;
        std::string           bestMatch;
        std::size_t           bestPrefixLen = 0;
        std::size_t           bestSuffixLen = 0;
        bool                  hasBest       = false;

        for (auto it = mapObj.begin(); it != mapObj.end(); ++it) {
            const std::string_view pattern = it.key();
            const auto             starPos = pattern.find('*');
            if (starPos == std::string_view::npos || pattern.find('*', starPos + 1) != std::string_view::npos) {
                continue;
            }
            const auto prefix = pattern.substr(0, starPos);
            const auto suffix = pattern.substr(starPos + 1);
            if (key.size() < prefix.size() + suffix.size()) {
                continue;
            }
            if (!key.starts_with(prefix) || !key.ends_with(suffix)) {
                continue;
            }
            if (!hasBest || prefix.size() > bestPrefixLen ||
                (prefix.size() == bestPrefixLen && suffix.size() > bestSuffixLen)) {
                hasBest       = true;
                bestPrefixLen = prefix.size();
                bestSuffixLen = suffix.size();
                bestMatch     = std::string{key.substr(prefix.size(), key.size() - prefix.size() - suffix.size())};
                bestTarget    = &(*it);
            }
        }

        if (hasBest && bestTarget != nullptr) {
            return resolvePackageTargetValue(*bestTarget, bestMatch);
        }
        return {.status = TargetSelectResult::NotFound, .value = {}};
    }

    [[nodiscard]] auto resolvePackageExports(const nlohmann::json& exportsField, const std::string_view subpath)
            -> SelectedTarget {
        if (exportsField.is_string() || exportsField.is_array()) {
            if (subpath != ".") {
                return {.status = TargetSelectResult::NotFound, .value = {}};
            }
            return resolvePackageTargetValue(exportsField, std::nullopt);
        }
        if (!exportsField.is_object()) {
            return {.status = TargetSelectResult::NotFound, .value = {}};
        }

        bool isConditionalSugar = false;
        for (auto it = exportsField.begin(); it != exportsField.end(); ++it) {
            if (!it.key().starts_with('.')) {
                isConditionalSugar = true;
                break;
            }
        }
        if (isConditionalSugar) {
            if (subpath != ".") {
                return {.status = TargetSelectResult::NotFound, .value = {}};
            }
            return resolvePackageTargetValue(exportsField, std::nullopt);
        }
        return matchPatternMap(exportsField, subpath);
    }

    [[nodiscard]] auto finalizeFileTarget(const std::filesystem::path& rawPath,
                                          const std::string_view       urlSuffix,
                                          const EsmResolveOptions&     options,
                                          const std::filesystem::path& packageBoundary = {}) -> EsmResolvedTarget {
        const auto                      normPath = normalizeExistingPath(rawPath);
        std::filesystem::path           boundary = packageBoundary;
        std::optional<std::string_view> manifestFmt;
        if (boundary.empty() && !options.pluginDir.empty() &&
            Utils::System::IsPathInside(normPath, options.pluginDir) && !isInsideNodeModules(normPath)) {
            boundary = options.pluginDir;
            if (options.manifestFormat) {
                manifestFmt = *options.manifestFormat;
            }
        }

        const auto fmt = EsmResolver::detectDeclaredFormat(normPath, boundary, manifestFmt);
        if (fmt == EsmModuleFormat::Cjs || fmt == EsmModuleFormat::Addon) {
            return EsmResolvedTarget{
                    .kind       = EsmResolvedKind::BuiltinOrCjs,
                    .format     = fmt,
                    .filePath   = normPath,
                    .url        = EsmResolver::pathToFileUrl(normPath),
                    .cjsRequest = utf8FromPath(normPath),
            };
        }

        std::string url = EsmResolver::pathToFileUrl(normPath);
        if (!urlSuffix.empty()) {
            url.append(urlSuffix);
        }
        return EsmResolvedTarget{
                .kind       = EsmResolvedKind::File,
                .format     = fmt,
                .filePath   = normPath,
                .url        = std::move(url),
                .cjsRequest = {},
        };
    }

    [[nodiscard]] auto resolveCandidateOnDisk(const std::filesystem::path& candidate, const bool allowExtensionProbe)
            -> std::filesystem::path {
        if (isRegularFile(candidate)) {
            return normalizeExistingPath(candidate);
        }
        if (!allowExtensionProbe) {
            return {};
        }
        if (!candidate.has_extension()) {
            for (const std::string_view ext: {".js", ".mjs", ".cjs"}) {
                auto withExt = candidate;
                withExt += ext;
                if (isRegularFile(withExt)) {
                    return normalizeExistingPath(withExt);
                }
            }
        }
        if (isDirectory(candidate)) {
            for (const std::string_view idx: {"index.js", "index.mjs", "index.cjs"}) {
                const auto idxPath = candidate / idx;
                if (isRegularFile(idxPath)) {
                    return normalizeExistingPath(idxPath);
                }
            }
        }
        return {};
    }

    struct ParsedPackageSpecifier {
        std::string name;
        std::string subpath;
    };

    [[nodiscard]] auto parsePackageSpecifier(const std::string_view spec) -> std::optional<ParsedPackageSpecifier> {
        if (spec.empty() || spec.starts_with('.') || spec.starts_with('/') || spec.starts_with('\\')) {
            return std::nullopt;
        }
        if (spec.starts_with('@')) {
            const auto firstSlash = spec.find('/');
            if (firstSlash == std::string_view::npos || firstSlash == 1 || firstSlash + 1 >= spec.size()) {
                return std::nullopt;
            }
            const auto secondSlash = spec.find('/', firstSlash + 1);
            if (secondSlash == std::string_view::npos) {
                return ParsedPackageSpecifier{.name = std::string{spec}, .subpath = "."};
            }
            return ParsedPackageSpecifier{
                    .name    = std::string{spec.substr(0, secondSlash)},
                    .subpath = "." + std::string{spec.substr(secondSlash)},
            };
        }
        const auto slash = spec.find('/');
        if (slash == std::string_view::npos) {
            return ParsedPackageSpecifier{.name = std::string{spec}, .subpath = "."};
        }
        return ParsedPackageSpecifier{
                .name    = std::string{spec.substr(0, slash)},
                .subpath = "." + std::string{spec.substr(slash)},
        };
    }

    [[nodiscard]] auto resolvePackageDirectoryTarget(const std::filesystem::path& pkgDir,
                                                     const nlohmann::json&        pkgJson,
                                                     const std::string_view       subpath,
                                                     const EsmResolveOptions& options) -> Expected<EsmResolvedTarget> {
        const auto normPkgDir = normalizeExistingPath(pkgDir);
        if (const auto expIt = pkgJson.find("exports"); expIt != pkgJson.end() && !expIt->is_null()) {
            const auto selected = resolvePackageExports(*expIt, subpath);
            if (selected.status != TargetSelectResult::Matched || !selected.value.starts_with("./")) {
                return makeResolveError("ERR_PACKAGE_PATH_NOT_EXPORTED: Package subpath '" + std::string{subpath} +
                                        "' is not defined by \"exports\" in " +
                                        utf8FromPath(normPkgDir / "package.json"));
            }
            std::string_view relTarget = selected.value;
            std::string_view suffix;
            if (const auto qPos = relTarget.find_first_of("?#"); qPos != std::string_view::npos) {
                suffix    = relTarget.substr(qPos);
                relTarget = relTarget.substr(0, qPos);
            }
            bool       badDecode = false;
            const auto decoded   = percentDecodePathname(relTarget.substr(2), badDecode);
            if (badDecode) {
                return makeResolveError("ERR_INVALID_PACKAGE_TARGET: Invalid package target '" + selected.value + "'",
                                        CommonErrorCode::InvalidArgument);
            }
            const auto targetPath = normalizeExistingPath(normPkgDir / utf8ToPath(decoded));
            if (!Utils::System::IsPathInside(targetPath, normPkgDir) || !isRegularFile(targetPath)) {
                return makeResolveError("ERR_MODULE_NOT_FOUND: Cannot find module '" + utf8FromPath(targetPath) + "'");
            }
            return finalizeFileTarget(targetPath, suffix, options, normPkgDir);
        }

        if (subpath == ".") {
            if (const auto mainIt = pkgJson.find("main"); mainIt != pkgJson.end() && mainIt->is_string()) {
                const auto mainRel = mainIt->get_ref<const std::string&>();
                if (!mainRel.empty()) {
                    if (const auto candidate = (normPkgDir / utf8ToPath(mainRel)).lexically_normal();
                        Utils::System::IsPathInside(candidate, normPkgDir)) {
                        if (const auto found = resolveCandidateOnDisk(candidate, true); !found.empty()) {
                            return finalizeFileTarget(found, {}, options, normPkgDir);
                        }
                    }
                }
            }
            if (const auto found = resolveCandidateOnDisk(normPkgDir / "index.js", true); !found.empty()) {
                return finalizeFileTarget(found, {}, options, normPkgDir);
            }
            return makeResolveError("ERR_MODULE_NOT_FOUND: Cannot find package entry in '" + utf8FromPath(normPkgDir) +
                                    "'");
        }

        const auto subCandidate = (normPkgDir / utf8ToPath(subpath.substr(2))).lexically_normal();
        if (!Utils::System::IsPathInside(subCandidate, normPkgDir)) {
            return makeResolveError("ERR_INVALID_MODULE_SPECIFIER: Invalid package subpath '" + std::string{subpath} +
                                            "'",
                                    CommonErrorCode::InvalidArgument);
        }
        if (const auto found = resolveCandidateOnDisk(subCandidate, true); !found.empty()) {
            return finalizeFileTarget(found, {}, options, normPkgDir);
        }
        return makeResolveError("ERR_MODULE_NOT_FOUND: Cannot find module '" + utf8FromPath(subCandidate) + "'");
    }

} // namespace

auto EsmResolver::pathToFileUrl(const std::filesystem::path& path) -> std::string {
    if (path.empty()) {
        return {};
    }
    const auto        norm = normalizeExistingPath(path);
    const std::string utf8 = utf8FromPath(norm);

#if defined(CloverNT_SYSTEM_WINDOWS)
    if (utf8.starts_with("\\\\") || utf8.starts_with("//")) {
        const std::string_view rest      = std::string_view{utf8}.substr(2);
        const auto             slashPos  = rest.find_first_of("\\/");
        const auto             authority = slashPos == std::string_view::npos ? rest : rest.substr(0, slashPos);
        const auto             tail = slashPos == std::string_view::npos ? std::string_view{} : rest.substr(slashPos);
        return "file://" + std::string{authority} + percentEncodePathSegmentChars(tail, true);
    }
    std::string encoded = percentEncodePathSegmentChars(utf8, true);
    if (!encoded.starts_with('/')) {
        encoded.insert(encoded.begin(), '/');
    }
    return "file://" + encoded;
#else
    std::string encoded = percentEncodePathSegmentChars(utf8, false);
    if (!encoded.starts_with('/')) {
        encoded.insert(encoded.begin(), '/');
    }
    return "file://" + encoded;
#endif
}

auto EsmResolver::fileUrlToPath(std::string_view url) -> Expected<std::filesystem::path> {
    if (!url.starts_with("file://")) {
        return makeResolveError("ERR_INVALID_URL_SCHEME: The URL must be of scheme file",
                                CommonErrorCode::InvalidArgument);
    }
    if (const auto qPos = url.find_first_of("?#"); qPos != std::string_view::npos) {
        url = url.substr(0, qPos);
    }
    std::string_view rest = url.substr(std::string_view{"file://"}.size());
    std::string_view authority;
    std::string_view rawPathname;
    if (const auto slashPos = rest.find('/'); slashPos != std::string_view::npos) {
        authority   = rest.substr(0, slashPos);
        rawPathname = rest.substr(slashPos);
    } else {
        return makeResolveError("ERR_INVALID_FILE_URL_PATH: File URL path must be absolute",
                                CommonErrorCode::InvalidArgument);
    }

    bool       hadEncodedSep = false;
    const auto decodedPath   = percentDecodePathname(rawPathname, hadEncodedSep);
    if (hadEncodedSep) {
        return makeResolveError("ERR_INVALID_FILE_URL_PATH: File URL path must not include encoded / or \\ characters",
                                CommonErrorCode::InvalidArgument);
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    if (!authority.empty() && toLowerAscii(authority) != "localhost") {
        std::string unc = "\\\\" + std::string{authority};
        for (const char ch: decodedPath) {
            unc.push_back(ch == '/' ? '\\' : ch);
        }
        return utf8ToPath(unc).lexically_normal();
    }
    if (decodedPath.size() < 3 || decodedPath[0] != '/' ||
        std::isalpha(static_cast<unsigned char>(decodedPath[1])) == 0 || decodedPath[2] != ':') {
        return makeResolveError("ERR_INVALID_FILE_URL_PATH: File URL path must be absolute on Windows",
                                CommonErrorCode::InvalidArgument);
    }
    std::string winPath = decodedPath.substr(1);
    std::ranges::replace(winPath, '/', '\\');
    return utf8ToPath(winPath).lexically_normal();
#else
    if (!authority.empty() && toLowerAscii(authority) != "localhost") {
        return makeResolveError("ERR_INVALID_FILE_URL_HOST: File URL host must be \"localhost\" or empty",
                                CommonErrorCode::InvalidArgument);
    }
    return utf8ToPath(decodedPath).lexically_normal();
#endif
}

auto EsmResolver::fileUrlOrPathToPath(const std::string_view raw) -> std::filesystem::path {
    if (raw.empty()) {
        return {};
    }
    if (raw.starts_with("file://")) {
        if (auto converted = fileUrlToPath(raw)) {
            return *converted;
        }
        return {};
    }
    std::string_view trimmed = raw;
    if (const auto qPos = trimmed.find_first_of("?#"); qPos != std::string_view::npos) {
        trimmed = trimmed.substr(0, qPos);
    }
    return utf8ToPath(trimmed).lexically_normal();
}

auto EsmResolver::locateSdkRoot(const std::filesystem::path& coreDir) -> std::filesystem::path {
    if (coreDir.empty()) {
        return {};
    }
    const std::filesystem::path candidates[] = {
            coreDir / "framework" / "sdk",
            coreDir / "framework" / "dist" / "sdk",
            coreDir.parent_path() / "framework" / "dist" / "sdk",
            coreDir.parent_path().parent_path() / "framework" / "dist" / "sdk",
            coreDir.parent_path().parent_path().parent_path() / "framework" / "dist" / "sdk",
    };
    for (const auto& candidate: candidates) {
        if (isRegularFile(candidate / "sdk" / "index.js")) {
            return normalizeExistingPath(candidate);
        }
    }
    return {};
}

auto EsmResolver::resolveBuiltinToDiskPath(const std::filesystem::path& coreDir,
                                           const std::string_view       specifier,
                                           const bool                   isHeadless) -> std::filesystem::path {
    const auto candidates = mapBuiltinRelativePaths(specifier, isHeadless);
    if (candidates.empty()) {
        return {};
    }
    const auto sdkRoot = locateSdkRoot(coreDir);
    if (sdkRoot.empty()) {
        return {};
    }
    for (const auto& rel: candidates) {
        const auto candidate = normalizeExistingPath(sdkRoot / utf8ToPath(rel));
        if (CloverNT::Utils::System::IsPathInside(candidate, sdkRoot) && isRegularFile(candidate)) {
            return candidate;
        }
    }
    return {};
}

auto EsmResolver::detectDeclaredFormat(const std::filesystem::path&          filePath,
                                       const std::filesystem::path&          boundaryDir,
                                       const std::optional<std::string_view>& manifestFormat) -> EsmModuleFormat {
    const std::string ext = toLowerAscii(utf8FromPath(filePath.extension()));
    if (ext == ".mjs") {
        return EsmModuleFormat::Esm;
    }
    if (ext == ".cjs") {
        return EsmModuleFormat::Cjs;
    }
    if (ext == ".json") {
        return EsmModuleFormat::Json;
    }
    if (ext == ".node") {
        return EsmModuleFormat::Addon;
    }
    if (ext != ".js") {
        return EsmModuleFormat::Unknown;
    }

    if (const auto pkgType = findNearestPackageType(filePath, boundaryDir)) {
        return *pkgType;
    }
    if (manifestFormat && !isInsideNodeModules(filePath)) {
        if (*manifestFormat == "esm") {
            return EsmModuleFormat::Esm;
        }
        if (*manifestFormat == "cjs") {
            return EsmModuleFormat::Cjs;
        }
    }
    return EsmModuleFormat::Unknown;
}

auto EsmResolver::resolve(const std::string_view specifier, const EsmResolveOptions& options)
        -> Expected<EsmResolvedTarget> {
    if (specifier.empty()) {
        return makeResolveError("ERR_INVALID_MODULE_SPECIFIER: Invalid empty module specifier",
                                CommonErrorCode::InvalidArgument);
    }

    if (const auto sdkPath = resolveBuiltinToDiskPath(options.coreDir, specifier, options.isHeadless);
        !sdkPath.empty()) {
        return EsmResolvedTarget{
                .kind       = EsmResolvedKind::SdkFile,
                .format     = EsmModuleFormat::Esm,
                .filePath   = sdkPath,
                .url        = pathToFileUrl(sdkPath),
                .cjsRequest = {},
        };
    }
    if (specifier.starts_with("clover:")) {
        return makeResolveError("ERR_UNKNOWN_BUILTIN_MODULE: No such built-in module: " + std::string{specifier});
    }

    if (specifier.starts_with("node:")) {
        const auto bare = specifier.substr(std::string_view{"node:"}.size());
        if (options.isNodeBuiltin && !options.isNodeBuiltin(specifier) && !options.isNodeBuiltin(bare)) {
            return makeResolveError("ERR_UNKNOWN_BUILTIN_MODULE: No such built-in module: " + std::string{specifier});
        }
        return EsmResolvedTarget{
                .kind       = EsmResolvedKind::BuiltinOrCjs,
                .format     = EsmModuleFormat::Cjs,
                .filePath   = {},
                .url        = std::string{specifier},
                .cjsRequest = std::string{specifier},
        };
    }
    if (!options.isHeadless && specifier == "electron") {
        return EsmResolvedTarget{
                .kind       = EsmResolvedKind::BuiltinOrCjs,
                .format     = EsmModuleFormat::Cjs,
                .filePath   = {},
                .url        = "node:electron",
                .cjsRequest = "electron",
        };
    }
    if (options.isNodeBuiltin && options.isNodeBuiltin(specifier)) {
        const std::string nodeSpec = "node:" + std::string{specifier};
        return EsmResolvedTarget{
                .kind       = EsmResolvedKind::BuiltinOrCjs,
                .format     = EsmModuleFormat::Cjs,
                .filePath   = {},
                .url        = nodeSpec,
                .cjsRequest = nodeSpec,
        };
    }

    if (specifier.starts_with("file://")) {
        std::string_view urlSuffix;
        if (const auto qPos = specifier.find_first_of("?#"); qPos != std::string_view::npos) {
            urlSuffix = specifier.substr(qPos);
        }
        auto diskPath = fileUrlToPath(specifier);
        if (!diskPath) {
            return unexpected(diskPath.error());
        }
        if (!isRegularFile(*diskPath)) {
            return makeResolveError("ERR_MODULE_NOT_FOUND: Cannot find module '" + utf8FromPath(*diskPath) + "'");
        }
        return finalizeFileTarget(*diskPath, urlSuffix, options);
    }

    if (const auto colonPos = specifier.find(':'); colonPos != std::string_view::npos && colonPos > 1) {
        bool validScheme = std::isalpha(static_cast<unsigned char>(specifier[0])) != 0;
        for (std::size_t i = 1; validScheme && i < colonPos; ++i) {
            const auto ch = static_cast<unsigned char>(specifier[i]);
            validScheme   = std::isalnum(ch) != 0 || ch == '+' || ch == '-' || ch == '.';
        }
        if (validScheme) {
            return makeResolveError("ERR_UNSUPPORTED_ESM_URL_SCHEME: Received protocol '" +
                                            std::string{specifier.substr(0, colonPos + 1)} +
                                            "'. Only 'file:' and 'node:' URLs are supported",
                                    CommonErrorCode::Unsupported);
        }
    }

    const std::filesystem::path baseDir = !options.referrerPath.empty()
                                                  ? normalizeExistingPath(options.referrerPath).parent_path()
                                                  : normalizeExistingPath(std::filesystem::current_path());

    if (specifier.starts_with("./") || specifier.starts_with("../") || specifier == "." || specifier == ".." ||
        specifier.starts_with('/')) {
        std::string_view pathPart = specifier;
        std::string_view suffix;
        if (const auto qPos = pathPart.find_first_of("?#"); qPos != std::string_view::npos) {
            suffix   = pathPart.substr(qPos);
            pathPart = pathPart.substr(0, qPos);
        }
        bool       badDecode = false;
        const auto decoded   = percentDecodePathname(pathPart, badDecode);
        if (badDecode) {
            return makeResolveError("ERR_INVALID_MODULE_SPECIFIER: Invalid module '" + std::string{specifier} + "'",
                                    CommonErrorCode::InvalidArgument);
        }

        std::filesystem::path rawCandidate;
        if (specifier.starts_with('/')) {
#if defined(CloverNT_SYSTEM_WINDOWS)
            if (decoded.size() >= 3 && std::isalpha(static_cast<unsigned char>(decoded[1])) != 0 && decoded[2] == ':') {
                rawCandidate = utf8ToPath(decoded.substr(1));
            } else {
                rawCandidate = baseDir.root_name() / utf8ToPath(decoded);
            }
#else
            rawCandidate = utf8ToPath(decoded);
#endif
        } else {
            rawCandidate = baseDir / utf8ToPath(decoded);
        }
        rawCandidate = rawCandidate.lexically_normal();

        const bool allowProbe = !isInsideNodeModules(baseDir);
        if (const auto resolved = resolveCandidateOnDisk(rawCandidate, allowProbe); !resolved.empty()) {
            return finalizeFileTarget(resolved, suffix, options);
        }
        return makeResolveError("ERR_MODULE_NOT_FOUND: Cannot find module '" + utf8FromPath(rawCandidate) +
                                "' imported from " + utf8FromPath(options.referrerPath));
    }

    if (specifier.starts_with('#')) {
        if (specifier == "#" || specifier.starts_with("#/")) {
            return makeResolveError("ERR_INVALID_MODULE_SPECIFIER: Invalid import specifier '" +
                                            std::string{specifier} + "'",
                                    CommonErrorCode::InvalidArgument);
        }
        std::filesystem::path cur = baseDir;
        while (!cur.empty()) {
            const auto pkgFile = cur / "package.json";
            if (isRegularFile(pkgFile)) {
                if (const auto pkgJson = readJsonObject(pkgFile)) {
                    const auto impIt = pkgJson->find("imports");
                    if (impIt == pkgJson->end() || !impIt->is_object()) {
                        return makeResolveError("ERR_PACKAGE_IMPORT_NOT_DEFINED: Package import specifier \"" +
                                                std::string{specifier} + "\" is not defined in " +
                                                utf8FromPath(pkgFile));
                    }
                    const auto selected = matchPatternMap(*impIt, specifier);
                    if (selected.status != TargetSelectResult::Matched || selected.value.empty()) {
                        return makeResolveError("ERR_PACKAGE_IMPORT_NOT_DEFINED: Package import specifier \"" +
                                                std::string{specifier} + "\" is not defined in " +
                                                utf8FromPath(pkgFile));
                    }
                    if (selected.value.starts_with("./")) {
                        std::string_view relTarget = selected.value;
                        std::string_view suffix;
                        if (const auto qPos = relTarget.find_first_of("?#"); qPos != std::string_view::npos) {
                            suffix    = relTarget.substr(qPos);
                            relTarget = relTarget.substr(0, qPos);
                        }
                        bool       badDecode = false;
                        const auto decoded   = percentDecodePathname(relTarget.substr(2), badDecode);
                        const auto target    = normalizeExistingPath(cur / utf8ToPath(decoded));
                        if (badDecode || !CloverNT::Utils::System::IsPathInside(target, cur) ||
                            !isRegularFile(target)) {
                            return makeResolveError("ERR_MODULE_NOT_FOUND: Cannot find module '" +
                                                    utf8FromPath(target) + "'");
                        }
                        return finalizeFileTarget(target, suffix, options, cur);
                    }
                    auto nestedOpts         = options;
                    nestedOpts.referrerPath = pkgFile;
                    nestedOpts.referrerUrl  = pathToFileUrl(pkgFile);
                    return resolve(selected.value, nestedOpts);
                }
            }
            if (utf8FromPath(cur.filename()) == "node_modules") {
                break;
            }
            const auto parent = cur.parent_path();
            if (parent == cur) {
                break;
            }
            cur = parent;
        }
        return makeResolveError("ERR_PACKAGE_IMPORT_NOT_DEFINED: Package import specifier \"" + std::string{specifier} +
                                "\" is not defined");
    }

    const auto parsedPkg = parsePackageSpecifier(specifier);
    if (!parsedPkg) {
        return makeResolveError("ERR_INVALID_MODULE_SPECIFIER: Invalid module specifier '" + std::string{specifier} +
                                        "'",
                                CommonErrorCode::InvalidArgument);
    }

    {
        std::filesystem::path cur = baseDir;
        while (!cur.empty()) {
            const auto pkgFile = cur / "package.json";
            if (isRegularFile(pkgFile)) {
                if (const auto pkgJson = readJsonObject(pkgFile)) {
                    const auto nameIt = pkgJson->find("name");
                    const auto expIt  = pkgJson->find("exports");
                    if (nameIt != pkgJson->end() && nameIt->is_string() &&
                        nameIt->get_ref<const std::string&>() == parsedPkg->name && expIt != pkgJson->end() &&
                        !expIt->is_null()) {
                        return resolvePackageDirectoryTarget(cur, *pkgJson, parsedPkg->subpath, options);
                    }
                }
                break;
            }
            if (utf8FromPath(cur.filename()) == "node_modules") {
                break;
            }
            const auto parent = cur.parent_path();
            if (parent == cur) {
                break;
            }
            cur = parent;
        }
    }

    {
        std::filesystem::path cur = baseDir;
        while (!cur.empty()) {
            if (utf8FromPath(cur.filename()) != "node_modules") {
                const auto pkgDir  = cur / "node_modules" / utf8ToPath(parsedPkg->name);
                const auto pkgFile = pkgDir / "package.json";
                if (isRegularFile(pkgFile)) {
                    if (const auto pkgJson = readJsonObject(pkgFile)) {
                        return resolvePackageDirectoryTarget(pkgDir, *pkgJson, parsedPkg->subpath, options);
                    }
                } else if (isDirectory(pkgDir)) {
                    const nlohmann::json emptyPkg = nlohmann::json::object();
                    return resolvePackageDirectoryTarget(pkgDir, emptyPkg, parsedPkg->subpath, options);
                }
            }
            const auto parent = cur.parent_path();
            if (parent == cur) {
                break;
            }
            cur = parent;
        }
    }

    return makeResolveError("ERR_MODULE_NOT_FOUND: Cannot find package '" + parsedPkg->name + "' imported from " +
                            utf8FromPath(options.referrerPath));
}

} // namespace CloverNT::Core::Modules::bridge
