#include <CloverNT/Core/Bindings/Nt/SystemBinding.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <utility>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

auto NtSystemApi::getVersionInfo() const -> Nt::VersionInfo {
    return Nt::client().system().getVersionInfo();
}

auto NtSystemApi::getStatus() const -> Nt::RuntimeStatusInfo {
    return Nt::client().system().getStatus();
}

auto NtSystemApi::getDeviceInfo() const -> Nt::DeviceInfo {
    return Nt::client().system().getDeviceInfo();
}

bool NtSystemApi::canSendImage() const {
    return Nt::client().system().canSendImage();
}

bool NtSystemApi::canSendRecord() const {
    return Nt::client().system().canSendRecord();
}

auto NtSystemApi::getServerTimeMs() const -> Alka::Promise<std::int64_t> {
    return futureToJsPromise(Nt::client().system().getServerTimeMs());
}

auto NtSystemApi::getMsfStatus() const -> Alka::Promise<std::int32_t> {
    return futureToJsPromise(Nt::client().system().getMsfStatus());
}

auto NtSystemApi::computeFileMd5(std::string filePath) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().system().computeFileMd5(std::move(filePath)));
}

auto NtSystemApi::computeFileSha1(std::string filePath) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().system().computeFileSha1(std::move(filePath)));
}

auto NtSystemApi::trimWorkingSet() const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().system().trimWorkingSet());
}

auto NtSystemApi::callOidb(const std::uint32_t          cmd,
                           const std::uint32_t          serviceType,
                           std::vector<std::uint8_t>    body,
                           std::optional<std::uint32_t> timeoutMs) const -> Alka::Promise<std::vector<std::uint8_t>> {
    return futureToJsPromise(
            Nt::client().system().callOidb(cmd, serviceType, std::move(body), timeoutMs.value_or(10000)));
}

auto NtSystemApi::sendMsfRequest(std::string                  command,
                                 std::vector<std::uint8_t>    body,
                                 std::optional<std::uint32_t> timeoutMs) const
        -> Alka::Promise<std::vector<std::uint8_t>> {
    return futureToJsPromise(
            Nt::client().system().sendMsfRequest(std::move(command), std::move(body), timeoutMs.value_or(10000)));
}

bool NtClientApi::isReady() const {
    return Nt::client().isReady();
}

auto NtClientApi::invokeKernel(std::string                serviceName,
                               std::string                methodName,
                               std::optional<std::string> argsJson) const -> Alka::Promise<std::string> {
    return futureToJsPromise(
            Nt::client().invokeKernel(std::move(serviceName), std::move(methodName), argsJson.value_or("[]")));
}

auto NtClientApi::callWrapperService(std::string                serviceGetter,
                                     std::string                methodName,
                                     std::optional<Alka::Value> args) const -> Alka::Value {
    auto* const iso = v8::Isolate::TryGetCurrent();
    if (iso == nullptr || !iso->InContext()) {
        return Alka::Value{};
    }
    const auto       ctx = iso->GetCurrentContext();
    Alka::ConvertCtx cx{iso, ctx};

    const auto svc = NtEngine::resolveKernelService(iso, ctx, serviceGetter);
    if (svc.IsEmpty()) {
        throw Alka::JsException("NT wrapper service '" + serviceGetter + "' is not available");
    }

    std::vector<v8::Local<v8::Value>> argv;
    if (args.has_value() && args->valid() && args->belongsTo(iso)) {
        if (const auto rawArgs = args->local(iso); !rawArgs.IsEmpty() && rawArgs->IsArray()) {
            const auto arr = rawArgs.As<v8::Array>();
            argv.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> item;
                if (arr->Get(ctx, i).ToLocal(&item)) {
                    argv.push_back(item);
                }
            }
        }
    }

    auto res = NtEngine::callMethod(ctx, svc, methodName, argv);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return Alka::Value{cx, *res};
}

} // namespace CloverNT::Core::Modules::bridge
