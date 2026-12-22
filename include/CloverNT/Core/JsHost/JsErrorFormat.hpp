#pragma once

#include <string>
#include <string_view>

namespace CloverNT::Core::JsHost {

namespace Detail {

    [[nodiscard]] constexpr auto TrimLeadingHorizontalSpace(std::string_view sv) noexcept -> std::string_view {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
            sv.remove_prefix(1);
        }
        return sv;
    }

    [[nodiscard]] constexpr auto StripJsErrorPrefixesView(std::string_view message) noexcept -> std::string_view {
        message = TrimLeadingHorizontalSpace(message);
        if (message.empty()) {
            return {};
        }

        constexpr std::string_view kErrorPrefixes[] = {
                "Error:",
                "TypeError:",
                "RangeError:",
                "SyntaxError:",
                "ReferenceError:",
                "URIError:",
                "EvalError:",
                "AggregateError:",
        };

        bool changed = true;
        while (changed) {
            changed = false;
            message = TrimLeadingHorizontalSpace(message);
            for (const auto prefix: kErrorPrefixes) {
                if (message.starts_with(prefix)) {
                    if (const auto rest = TrimLeadingHorizontalSpace(message.substr(prefix.size())); !rest.empty()) {
                        message = rest;
                        changed = true;
                        break;
                    }
                }
            }
        }
        return message;
    }

} // namespace Detail

[[nodiscard]] inline auto NormalizeErrorMessage(std::string_view message) -> std::string {
    message = Detail::TrimLeadingHorizontalSpace(message);
    if (message.empty()) {
        return {};
    }

    constexpr std::string_view kIpcPrefix = "Error invoking remote method '";
    bool                       changed    = true;
    while (changed) {
        changed = false;
        message = Detail::StripJsErrorPrefixesView(message);
        if (message.starts_with(kIpcPrefix)) {
            if (const auto closePos = message.find("':", kIpcPrefix.size()); closePos != std::string_view::npos) {
                if (const auto rest = Detail::TrimLeadingHorizontalSpace(message.substr(closePos + 2)); !rest.empty()) {
                    message = rest;
                    changed = true;
                }
            }
        }
    }
    return std::string(Detail::StripJsErrorPrefixesView(message));
}

} // namespace CloverNT::Core::JsHost
