#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Renderer/RegisterHelper.hpp>
#include <CloverNT/API/Renderer/RendererPluginBase.hpp>

#include <cstdint>
#include <cstring>
#include <string>

namespace {

class FixtureRendererPlugin final : public CloverNT::Renderer::RendererPluginBase {
public:
    bool load() {
        const auto curBase = CloverNT::Plugin::PluginManager::currentPlugin();
        const auto curRend = CloverNT::Renderer::RendererPlugin::current();
        if (!curBase || !curRend || curBase.get() != &self() || curRend.get() != &self()) {
            return false;
        }

        logger().info("FixtureRendererPlugin loaded gen={}", self().generation());

        deferCleanup([this] { (void) events().emit("cleanup", std::string{"first"}); });
        deferCleanup([this] { (void) events().emit("cleanup", std::string{"second"}); });

        if (auto sub = events().on("FixtureHost:ping",
                                   [this](const int val) {
                                       (void) events().emit("pong", val + static_cast<int>(self().generation()));
                                   });
            sub) {
            (void) sub->release();
        }

        const auto host = bridge().peer("FixtureHost");
        if (const auto targetAddr = host.getValue<std::uint64_t>("targetFnAddr"); targetAddr && *targetAddr != 0) {
            const auto delta = static_cast<int>(self().generation() * 100);
            if (auto h = CloverNT::Memory::Hook::Inline::Create<int(int, int)>(
                        *targetAddr,
                        [delta](const CloverNT::Memory::Hook::OriginalFunction<int(int, int)>& orig,
                                const int                                                      a,
                                const int b) { return orig(a, b) + delta; });
                h) {
                mHook = std::move(*h);
            } else {
                return false;
            }
        }

        if (const auto echo = host.call<std::string>("echo", std::string{"from-renderer"}); echo) {
            (void) events().emit("echo_result", *echo);
        }

        if (const auto wired = host.callWire<std::int32_t>("wireDouble", std::int32_t{21}); wired) {
            (void) events().emit("wire_result", *wired);
        }

        if (auto shm = host.openSharedMemory("fixtureShm", 64, false); shm && shm->valid()) {
            constexpr char kMark[] = "RENDERER_SHM_WRITTEN";
            std::memcpy(shm->data(), kMark, sizeof(kMark));
        }

        if (const auto failFlag = host.getValue<bool>("shouldFailLoad"); failFlag && *failFlag) {
            return false;
        }

        return true;
    }

    bool unload(const CloverNT::UnloadReason reason) {
        logger().info("FixtureRendererPlugin unloading reason={}", static_cast<int>(reason));
        (void) events().emit("unloaded", static_cast<int>(reason));
        return true;
    }

private:
    CloverNT::Memory::Hook::InlineHandle<int(int, int)> mHook;
};

} // namespace

CloverNT_REGISTER_RENDERER_PLUGIN(FixtureRendererPlugin)
