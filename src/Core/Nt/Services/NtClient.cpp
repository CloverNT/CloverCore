#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>

#include <utility>

namespace CloverNT::Nt {

auto Client() noexcept -> NtClient& {
    static NtClient sClient{};
    return sClient;
}

bool NtClient::isReady() const noexcept {
    return Core::Nt::NtSessionBridge::instance().isSessionReady();
}

auto NtClient::invokeKernel(std::string serviceName, std::string methodName, std::string argsJson) const
        -> Async::Future<std::string> {
    return Core::Nt::InvokeKernelJson(std::move(serviceName), std::move(methodName), std::move(argsJson));
}

} // namespace CloverNT::Nt
