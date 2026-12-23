#include <CloverNT/Core/Bindings/Nt/SystemBinding.hpp>
#include <CloverNT/Core/Nt/Bindings/NtModuleBindings.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <utility>
#include <vector>

namespace CloverNT::Core::Bindings {

auto NtSystemApi::getVersionInfo() const -> CloverNT::Nt::VersionInfo {
    return CloverNT::Nt::Client().system().getVersionInfo();
}

auto NtSystemApi::getStatus() const -> CloverNT::Nt::RuntimeStatusInfo {
    return CloverNT::Nt::Client().system().getStatus();
}

auto NtSystemApi::getDeviceInfo() const -> CloverNT::Nt::DeviceInfo {
    return CloverNT::Nt::Client().system().getDeviceInfo();
}

bool NtSystemApi::canSendImage() const {
    return CloverNT::Nt::Client().system().canSendImage();
}

bool NtSystemApi::canSendRecord() const {
    return CloverNT::Nt::Client().system().canSendRecord();
}

auto NtSystemApi::getServerTimeMs() const -> Alka::Promise<std::int64_t> {
    return FutureToJsPromise(CloverNT::Nt::Client().system().getServerTimeMs());
}

auto NtSystemApi::getMsfStatus() const -> Alka::Promise<std::int32_t> {
    return FutureToJsPromise(CloverNT::Nt::Client().system().getMsfStatus());
}

auto NtSystemApi::computeFileMd5(std::string filePath) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(CloverNT::Nt::Client().system().computeFileMd5(std::move(filePath)));
}

auto NtSystemApi::computeFileSha1(std::string filePath) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(CloverNT::Nt::Client().system().computeFileSha1(std::move(filePath)));
}

auto NtSystemApi::trimWorkingSet() const -> Alka::Promise<void> {
    return FutureToJsPromise(CloverNT::Nt::Client().system().trimWorkingSet());
}

auto NtSystemApi::callOidb(const std::uint32_t          cmd,
                           const std::uint32_t          serviceType,
                           std::vector<std::uint8_t>    body,
                           std::optional<std::uint32_t> timeoutMs) const -> Alka::Promise<std::vector<std::uint8_t>> {
    return FutureToJsPromise(
            CloverNT::Nt::Client().system().callOidb(cmd, serviceType, std::move(body), timeoutMs.value_or(10000)));
}

auto NtSystemApi::sendMsfRequest(std::string                  command,
                                 std::vector<std::uint8_t>    body,
                                 std::optional<std::uint32_t> timeoutMs) const
        -> Alka::Promise<std::vector<std::uint8_t>> {
    return FutureToJsPromise(CloverNT::Nt::Client().system().sendMsfRequest(
            std::move(command), std::move(body), timeoutMs.value_or(10000)));
}

bool NtClientApi::isReady() const {
    return CloverNT::Nt::Client().isReady();
}

auto NtClientApi::invokeKernel(std::string                serviceName,
                               std::string                methodName,
                               std::optional<std::string> argsJson) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(CloverNT::Nt::Client().invokeKernel(
            std::move(serviceName), std::move(methodName), argsJson.value_or("[]")));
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

    const auto svc = Core::Nt::ResolveKernelService(iso, ctx, serviceGetter);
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

    auto res = Nt::CallMethod(ctx, svc, methodName, argv);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return Alka::Value{cx, *res};
}

void RegisterNtAlkaClasses(v8::Isolate* isolate) {
    Alka::registerClass<NtAuthApi,
                        NtTicketApi,
                        NtMessageApi,
                        NtRichMediaApi,
                        NtGroupApi,
                        NtFriendApi,
                        NtFileApi,
                        NtUserApi,
                        NtOnlineStatusApi,
                        NtRecentApi,
                        NtAvatarApi,
                        NtEmojiApi,
                        NtOcrApi,
                        NtSearchApi,
                        NtCollectionApi,
                        NtAlbumApi,
                        NtFileAssistantApi,
                        NtFlashTransferApi,
                        NtSettingApi,
                        NtCacheCleanApi,
                        NtRobotApi,
                        NtGuildApi,
                        NtVasApi,
                        NtSystemApi,
                        NtClientApi>(isolate);
}

} // namespace CloverNT::Core::Bindings
