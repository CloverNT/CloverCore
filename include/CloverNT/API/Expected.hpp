#pragma once

#include <CloverNT/API/Macros.hpp>

#include <cstdint>
#include <exception>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace CloverNT {

enum class ErrorCategory : std::uint8_t {
    General = 0,
    Argument,
    Filesystem,
    System,
    DynamicLibrary,
    Subsystem,
    Module = Subsystem,
    Plugin,
    Event,
    Memory,
    Logger,
    Json,
    Bridge,
    Storage,
    Network,
    Protocol,
    Hook,
    Shim,
    JsHost,
    Nt,
    Custom = 255,
};

[[nodiscard]] constexpr auto ErrorCategoryName(const ErrorCategory category) noexcept -> std::string_view {
    switch (category) {
    case ErrorCategory::General:
        return "General";
    case ErrorCategory::Argument:
        return "Argument";
    case ErrorCategory::Filesystem:
        return "Filesystem";
    case ErrorCategory::System:
        return "System";
    case ErrorCategory::DynamicLibrary:
        return "DynamicLibrary";
    case ErrorCategory::Subsystem:
        return "Subsystem";
    case ErrorCategory::Plugin:
        return "Plugin";
    case ErrorCategory::Event:
        return "Event";
    case ErrorCategory::Memory:
        return "Memory";
    case ErrorCategory::Logger:
        return "Logger";
    case ErrorCategory::Json:
        return "Json";
    case ErrorCategory::Bridge:
        return "Bridge";
    case ErrorCategory::Storage:
        return "Storage";
    case ErrorCategory::Network:
        return "Network";
    case ErrorCategory::Protocol:
        return "Protocol";
    case ErrorCategory::Hook:
        return "Hook";
    case ErrorCategory::Shim:
        return "Shim";
    case ErrorCategory::JsHost:
        return "JsHost";
    case ErrorCategory::Nt:
        return "Nt";
    case ErrorCategory::Custom:
        return "Custom";
    }
    return "Unknown";
}

struct ErrorDomain {
    std::string_view name;
    std::uint32_t    id{};

    [[nodiscard]] static consteval auto Make(const std::string_view domainName) noexcept -> ErrorDomain {
        std::uint32_t hash = 2166136261u;
        for (const char ch: domainName) {
            hash ^= static_cast<std::uint8_t>(ch);
            hash *= 16777619u;
        }
        return ErrorDomain{.name = domainName, .id = hash};
    }

    [[nodiscard]] constexpr bool operator==(const ErrorDomain& other) const noexcept {
        return id == other.id && name == other.name;
    }
};

enum class CommonErrorCode : std::int32_t {
    Unknown = 0,
    InvalidArgument,
    NotFound,
    AlreadyExists,
    InvalidState,
    OperationFailed,
    NotLoaded,
    AlreadyLoaded,
    Inactive,
    Unsupported,
    CallbackFailed,
    ParseFailed,
    Timeout,
    Cancelled,
    PermissionDenied,
};

struct Error {
    ErrorCategory               category{ErrorCategory::General};
    std::int32_t                code{static_cast<std::int32_t>(CommonErrorCode::Unknown)};
    std::string                 message;
    std::optional<std::int64_t> nativeCode;
    const ErrorDomain*          domain{nullptr};

    [[nodiscard]] constexpr auto domainName() const noexcept -> std::string_view {
        return domain != nullptr ? domain->name : ErrorCategoryName(category);
    }

    [[nodiscard]] constexpr bool inDomain(const ErrorDomain& target) const noexcept {
        return domain != nullptr && *domain == target;
    }
};

class CloverNT_TYPE_VISIBLE ErrorException : public std::exception {
public:
    explicit ErrorException(Error error) noexcept : mError(std::move(error)) {}

    [[nodiscard]] auto what() const noexcept -> const char* override {
        return mError.message.c_str();
    }

    [[nodiscard]] auto error() const noexcept -> const Error& {
        return mError;
    }

    [[nodiscard]] auto category() const noexcept -> ErrorCategory {
        return mError.category;
    }

    [[nodiscard]] auto code() const noexcept -> std::int32_t {
        return mError.code;
    }

private:
    Error mError;
};

template <class T>
using Expected = std::expected<T, Error>;

template <class Code>
concept ErrorCodeEnum = std::is_enum_v<Code> && !std::is_same_v<Code, ErrorCategory>;

[[nodiscard]] inline auto MakeError(const ErrorCategory               category,
                                    const std::string_view            message,
                                    const std::int32_t                code = static_cast<std::int32_t>(CommonErrorCode::Unknown),
                                    const std::optional<std::int64_t> nativeCode = std::nullopt) -> Error {
    return Error{
            .category   = category,
            .code       = code,
            .message    = std::string(message),
            .nativeCode = nativeCode,
            .domain     = nullptr,
    };
}

[[nodiscard]] inline auto MakeError(const ErrorCategory               category,
                                    const std::int32_t                code,
                                    const std::string_view            message,
                                    const std::optional<std::int64_t> nativeCode = std::nullopt) -> Error {
    return MakeError(category, message, code, nativeCode);
}

template <ErrorCodeEnum Code>
[[nodiscard]] inline auto MakeError(const ErrorCategory               category,
                                    const Code                        code,
                                    const std::string_view            message,
                                    const std::optional<std::int64_t> nativeCode = std::nullopt) -> Error {
    return MakeError(category, message, static_cast<std::int32_t>(code), nativeCode);
}

[[nodiscard]] inline auto MakeError(const ErrorDomain&                domain,
                                    const std::int32_t                code,
                                    const std::string_view            message,
                                    const std::optional<std::int64_t> nativeCode = std::nullopt) -> Error {
    return Error{
            .category   = ErrorCategory::Custom,
            .code       = code,
            .message    = std::string(message),
            .nativeCode = nativeCode,
            .domain     = &domain,
    };
}

template <ErrorCodeEnum Code>
[[nodiscard]] inline auto MakeError(const ErrorDomain&                domain,
                                    const Code                        code,
                                    const std::string_view            message,
                                    const std::optional<std::int64_t> nativeCode = std::nullopt) -> Error {
    return MakeError(domain, static_cast<std::int32_t>(code), message, nativeCode);
}

[[nodiscard]] inline auto Unexpected(Error error) -> std::unexpected<Error> {
    return std::unexpected(std::move(error));
}

[[nodiscard]] inline auto Unexpected(const ErrorCategory               category,
                                     const std::string_view            message,
                                     const std::int32_t                code = static_cast<std::int32_t>(CommonErrorCode::Unknown),
                                     const std::optional<std::int64_t> nativeCode = std::nullopt)
        -> std::unexpected<Error> {
    return Unexpected(MakeError(category, message, code, nativeCode));
}

[[nodiscard]] inline auto Unexpected(const ErrorCategory               category,
                                     const std::int32_t                code,
                                     const std::string_view            message,
                                     const std::optional<std::int64_t> nativeCode = std::nullopt)
        -> std::unexpected<Error> {
    return Unexpected(MakeError(category, message, code, nativeCode));
}

template <ErrorCodeEnum Code>
[[nodiscard]] inline auto Unexpected(const ErrorCategory               category,
                                     const Code                        code,
                                     const std::string_view            message,
                                     const std::optional<std::int64_t> nativeCode = std::nullopt)
        -> std::unexpected<Error> {
    return Unexpected(MakeError(category, code, message, nativeCode));
}

[[nodiscard]] inline auto Unexpected(const ErrorDomain&                domain,
                                     const std::int32_t                code,
                                     const std::string_view            message,
                                     const std::optional<std::int64_t> nativeCode = std::nullopt)
        -> std::unexpected<Error> {
    return Unexpected(MakeError(domain, code, message, nativeCode));
}

template <ErrorCodeEnum Code>
[[nodiscard]] inline auto Unexpected(const ErrorDomain&                domain,
                                     const Code                        code,
                                     const std::string_view            message,
                                     const std::optional<std::int64_t> nativeCode = std::nullopt)
        -> std::unexpected<Error> {
    return Unexpected(MakeError(domain, code, message, nativeCode));
}

[[nodiscard]] inline auto FromStdErrorCode(const std::error_code error,
                                           const ErrorCategory   category = ErrorCategory::System,
                                           std::string           context  = {}) -> Error {
    auto message = std::move(context);
    if (!message.empty()) {
        message += ": ";
    }
    message += error.message();
    return MakeError(category, message, error.value(), error.value());
}

[[nodiscard]] inline auto FromException(std::exception const& exception,
                                        const ErrorCategory   category = ErrorCategory::General,
                                        const std::int32_t    code     = static_cast<std::int32_t>(CommonErrorCode::OperationFailed))
        -> Error {
    if (const auto* errEx = dynamic_cast<ErrorException const*>(&exception); errEx != nullptr) {
        return errEx->error();
    }
    return MakeError(category, code, exception.what());
}

template <ErrorCodeEnum Code>
[[nodiscard]] inline auto FromException(std::exception const& exception,
                                        const ErrorCategory   category,
                                        const Code            code) -> Error {
    return FromException(exception, category, static_cast<std::int32_t>(code));
}

[[nodiscard]] inline auto FromCurrentException(
        const ErrorCategory category = ErrorCategory::General,
        const std::int32_t  code     = static_cast<std::int32_t>(CommonErrorCode::OperationFailed)) -> Error {
    const auto exceptionPtr = std::current_exception();
    if (!exceptionPtr) {
        return MakeError(category, code, "unknown exception");
    }
    try {
        std::rethrow_exception(exceptionPtr);
    } catch (ErrorException const& exception) {
        return exception.error();
    } catch (std::exception const& exception) {
        return FromException(exception, category, code);
    } catch (...) {
        return MakeError(category, code, "unknown exception");
    }
}

template <ErrorCodeEnum Code>
[[nodiscard]] auto FromCurrentException(const ErrorCategory category, const Code code) -> Error {
    return FromCurrentException(category, static_cast<std::int32_t>(code));
}

[[nodiscard]] inline auto ErrorMessage(Error const& error) noexcept -> std::string const& {
    return error.message;
}

} // namespace CloverNT
