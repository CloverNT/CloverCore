#include <CloverNT/API/Exception.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace CloverNT {

namespace {

    [[nodiscard]] auto FormatFrame(const std::size_t index, const StackTrace::Frame& frame) -> std::string {
        return std::format("#{:<2} {} ({}:{}) [{}]",
                           index,
                           frame.function.empty() ? "<unknown>" : frame.function.c_str(),
                           frame.file.empty() ? "?" : frame.file.c_str(),
                           frame.line,
                           frame.module.empty() ? "?" : frame.module.c_str());
    }

    [[nodiscard]] auto AccessVerb(const FaultAccess::Type type) noexcept -> std::string_view {
        switch (type) {
        case FaultAccess::Type::Read:
            return "reading";
        case FaultAccess::Type::Write:
            return "writing";
        case FaultAccess::Type::Execute:
            return "executing";
        case FaultAccess::Type::Unknown:
            break;
        }
        return "accessing";
    }

    [[nodiscard]] auto FormatStructuredMessage(const FaultKind                   kind,
                                               const void*                       address,
                                               const std::optional<FaultAccess>& access,
                                               const std::uint32_t               nativeCode) -> std::string {
        const std::string_view name        = FaultKindName(kind);
        const auto             instruction = reinterpret_cast<std::uintptr_t>(address);
        if (access.has_value()) {
            return std::format("{} {} 0x{:016X} at 0x{:016X} (native 0x{:08X})",
                               name,
                               AccessVerb(access->type),
                               access->address,
                               instruction,
                               nativeCode);
        }
        return std::format("{} at 0x{:016X} (native 0x{:08X})", name, instruction, nativeCode);
    }

} // namespace

auto StackTrace::fromAddresses(const void* const* addresses, const std::size_t count) -> StackTrace {
    StackTrace trace;
    if (addresses != nullptr && count > 0) {
        trace.mAddresses.assign(addresses, addresses + count);
    }
    return trace;
}

auto StackTrace::toString(const std::size_t maxFrames) const -> std::string {
    const auto resolved = frames();
    if (resolved.empty()) {
        return "<no stack trace>";
    }
    const std::size_t shown = std::min(resolved.size(), maxFrames);
    std::string       out;
    for (std::size_t i = 0; i < shown; ++i) {
        out += FormatFrame(i, resolved[i]);
        out.push_back('\n');
    }
    if (resolved.size() > shown) {
        out += std::format("... {} more frames\n", resolved.size() - shown);
    }
    return out;
}

Exception::Exception(const std::string& message, const ErrorCategory category, const std::int32_t code)
    : mError(MakeError(category, message, code)), mStackTrace(StackTrace::capture(1)) {}

Exception::Exception(Error error) : mError(std::move(error)), mStackTrace(StackTrace::capture(1)) {}

Exception::Exception(Error error, StackTrace trace) : mError(std::move(error)), mStackTrace(std::move(trace)) {}

auto Exception::what() const noexcept -> const char* {
    return mError.message.c_str();
}

auto Exception::describe(const std::size_t maxFrames) const -> std::string {
    std::string out = mError.message;
    if (!mStackTrace.empty()) {
        out += "\nstack trace:\n";
        out += mStackTrace.toString(maxFrames);
    }
    return out;
}

void Exception::log(const Logger& logger, const LogLevel level, const std::size_t maxFrames) const {
    logger.log(level, "exception: {}", mError.message);
    const auto resolved = mStackTrace.frames();
    if (resolved.empty()) {
        return;
    }
    const std::size_t shown = std::min(resolved.size(), maxFrames);
    logger.log(level, "stack trace ({} frames):", resolved.size());
    for (std::size_t i = 0; i < shown; ++i) {
        logger.log(level, "  {}", FormatFrame(i, resolved[i]));
    }
    if (resolved.size() > shown) {
        logger.log(level, "  ... {} more frames", resolved.size() - shown);
    }
}

OperationFailedException::OperationFailedException(const std::string_view detail)
    : Exception(std::format("operation failed: {}", detail),
                ErrorCategory::General,
                static_cast<std::int32_t>(CommonErrorCode::OperationFailed)) {}

InvalidArgumentException::InvalidArgumentException(const std::string_view detail)
    : Exception(std::format("invalid argument: {}", detail),
                ErrorCategory::Argument,
                static_cast<std::int32_t>(CommonErrorCode::InvalidArgument)) {}

NotFoundException::NotFoundException(const std::string_view detail)
    : Exception(std::format("not found: {}", detail),
                ErrorCategory::General,
                static_cast<std::int32_t>(CommonErrorCode::NotFound)) {}

InvalidStateException::InvalidStateException(const std::string_view detail)
    : Exception(std::format("invalid state: {}", detail),
                ErrorCategory::General,
                static_cast<std::int32_t>(CommonErrorCode::InvalidState)) {}

UnsupportedException::UnsupportedException(const std::string_view detail)
    : Exception(std::format("unsupported: {}", detail),
                ErrorCategory::General,
                static_cast<std::int32_t>(CommonErrorCode::Unsupported)) {}

auto FaultKindName(const FaultKind kind) noexcept -> std::string_view {
    switch (kind) {
    case FaultKind::AccessViolation:
        return "access violation";
    case FaultKind::InPageError:
        return "in-page error";
    case FaultKind::IllegalInstruction:
        return "illegal instruction";
    case FaultKind::PrivilegedInstruction:
        return "privileged instruction";
    case FaultKind::IntegerDivideByZero:
        return "integer divide by zero";
    case FaultKind::IntegerOverflow:
        return "integer overflow";
    case FaultKind::FloatingPointError:
        return "floating-point error";
    case FaultKind::StackOverflow:
        return "stack overflow";
    case FaultKind::Breakpoint:
        return "breakpoint";
    case FaultKind::Unknown:
        break;
    }
    return "hardware fault";
}

StructuredException::StructuredException(const FaultKind                   kind,
                                         const std::uint32_t               nativeCode,
                                         const void*                       faultingInstruction,
                                         const std::optional<FaultAccess>& access,
                                         StackTrace                        trace)
    : Exception(MakeError(ErrorCategory::System,
                          FormatStructuredMessage(kind, faultingInstruction, access, nativeCode),
                          static_cast<std::int32_t>(CommonErrorCode::OperationFailed),
                          nativeCode),
                std::move(trace)),
      mKind(kind),
      mNativeCode(nativeCode),
      mFaultingInstruction(faultingInstruction),
      mAccess(access) {}

auto StructuredException::accessType() const noexcept -> std::optional<FaultAccess::Type> {
    if (mAccess.has_value()) {
        return mAccess->type;
    }
    return std::nullopt;
}

auto StructuredException::faultAddress() const noexcept -> std::optional<std::uintptr_t> {
    if (mAccess.has_value()) {
        return mAccess->address;
    }
    return std::nullopt;
}

void Detail::ThrowStructured(const FaultRecord& record) {
    StackTrace                 trace = StackTrace::fromAddresses(record.frames, record.frameCount);
    std::optional<FaultAccess> access;
    if (record.hasAccess) {
        access = FaultAccess{.type = record.accessType, .address = record.accessAddress};
    }
    throw StructuredException(record.kind, record.nativeCode, record.address, access, std::move(trace));
}

} // namespace CloverNT
