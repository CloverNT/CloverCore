#include <CloverNT/Core/Renderer/RendererNativeLibs.hpp>

#include <CloverNT/API/Reflect/Wire.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

#if !defined(_WIN32)
    #include <unistd.h>
#endif

namespace CloverNT::Core::Renderer {
namespace {

    constexpr std::uint32_t kHeaderMagic   = 0x43524E4Cu; // 'CRNL'
    constexpr std::uint32_t kHeaderVersion = 2u;

    struct alignas(8) ShmHeader {
        std::uint32_t magic;
        std::uint32_t version;
        std::uint32_t seq; // atomic seqlock: odd = writer active, even = consistent
        std::uint32_t payloadBytes;
    };
    static_assert(sizeof(ShmHeader) == 16);

    constexpr std::size_t kMaxPayloadBytes = kRendererNativeLibsShmSize - sizeof(ShmHeader);

    struct PublisherState {
        std::mutex                                     mutex;
        std::shared_ptr<BridgeIpc::NativeSharedMemory> shm;
        std::uint32_t                                  seq{0};
        std::uint64_t                                  generation{0};
    };

    auto GetPublisherState() -> PublisherState& {
        static PublisherState state;
        return state;
    }

    void
    EncodeManifest(Reflect::WireWriter& w, const RendererNativeManifest& manifest, const std::uint64_t generation) {
        w.writePod<std::uint64_t>(generation);

        const auto& h = manifest.host;
        w.writePod<std::uint32_t>(h.mainPid != 0 ? h.mainPid : BridgeIpc::CurrentProcessId());
        w.writeString(h.mode);
        w.writeString(h.platform);
        w.writeString(h.arch);
        w.writeString(h.qqVersion);
        w.writeString(h.buildId);
        w.writeString(h.appId);
        w.writeString(h.qua);
        w.writeString(h.coreDir);
        w.writeString(h.pluginsDir);
        w.writeString(h.configDir);
        w.writeString(h.dataDir);
        w.writeString(h.logsDir);
        w.writeString(h.appDir);

        std::vector<const RendererPluginRecord*> uniqueRecords;
        std::unordered_set<std::string>          seenOwners;
        uniqueRecords.reserve(manifest.plugins.size());
        for (const auto& rec: manifest.plugins) {
            if (rec.entryPath.empty() && rec.stagedPath.empty()) {
                continue;
            }
            const std::string key = !rec.ownerKey.empty()
                                            ? rec.ownerKey
                                            : (!rec.name.empty() ? rec.name : Utils::PathToUtf8(rec.entryPath));
            if (key.empty() || !seenOwners.emplace(key).second) {
                continue;
            }
            uniqueRecords.push_back(&rec);
        }

        w.writeVarUint(uniqueRecords.size());
        for (const auto* rec: uniqueRecords) {
            w.writeString(rec->name);
            w.writeString(rec->ownerKey);
            w.writeString(rec->version);
            w.writeString(Utils::PathToUtf8(rec->entryPath));
            w.writeString(Utils::PathToUtf8(rec->stagedPath.empty() ? rec->entryPath : rec->stagedPath));
            w.writeString(Utils::PathToUtf8(rec->pluginDir));
            w.writeU8(static_cast<std::uint8_t>(rec->loadStage));
            w.writePod<std::uint32_t>(rec->flags);
            w.writePod<std::uint64_t>(rec->generation);
        }
    }

    [[nodiscard]] auto DecodeManifest(const std::span<const std::byte> payload)
            -> std::optional<RendererNativeManifest> {
        Reflect::WireReader    r(payload);
        RendererNativeManifest out{};

        auto gen = r.readPod<std::uint64_t>();
        if (!gen) {
            return std::nullopt;
        }
        out.generation = *gen;

        auto mainPid    = r.readPod<std::uint32_t>();
        auto mode       = r.readString();
        auto platform   = r.readString();
        auto arch       = r.readString();
        auto qqVersion  = r.readString();
        auto buildId    = r.readString();
        auto appId      = r.readString();
        auto qua        = r.readString();
        auto coreDir    = r.readString();
        auto pluginsDir = r.readString();
        auto configDir  = r.readString();
        auto dataDir    = r.readString();
        auto logsDir    = r.readString();
        auto appDir     = r.readString();
        if (!mainPid || !mode || !platform || !arch || !qqVersion || !buildId || !appId || !qua || !coreDir ||
            !pluginsDir || !configDir || !dataDir || !logsDir || !appDir) {
            return std::nullopt;
        }
        out.host = RendererHostSnapshot{
                .mainPid    = *mainPid,
                .mode       = std::move(*mode),
                .platform   = std::move(*platform),
                .arch       = std::move(*arch),
                .qqVersion  = std::move(*qqVersion),
                .buildId    = std::move(*buildId),
                .appId      = std::move(*appId),
                .qua        = std::move(*qua),
                .coreDir    = std::move(*coreDir),
                .pluginsDir = std::move(*pluginsDir),
                .configDir  = std::move(*configDir),
                .dataDir    = std::move(*dataDir),
                .logsDir    = std::move(*logsDir),
                .appDir     = std::move(*appDir),
        };

        auto count = r.readVarUint();
        if (!count || *count > 4096u) {
            return std::nullopt;
        }
        out.plugins.reserve(*count);
        for (std::size_t i = 0; i < *count; ++i) {
            auto name       = r.readString();
            auto ownerKey   = r.readString();
            auto version    = r.readString();
            auto entryUtf8  = r.readString();
            auto stagedUtf8 = r.readString();
            auto dirUtf8    = r.readString();
            auto stageByte  = r.readU8();
            auto flags      = r.readPod<std::uint32_t>();
            auto recGen     = r.readPod<std::uint64_t>();
            if (!name || !ownerKey || !version || !entryUtf8 || !stagedUtf8 || !dirUtf8 || !stageByte || !flags ||
                !recGen) {
                return std::nullopt;
            }
            const auto stage = *stageByte == static_cast<std::uint8_t>(RendererLoadStage::Early)
                                       ? RendererLoadStage::Early
                                       : RendererLoadStage::Ready;
            out.plugins.push_back(RendererPluginRecord{
                    .name       = std::move(*name),
                    .ownerKey   = std::move(*ownerKey),
                    .version    = std::move(*version),
                    .entryPath  = Utils::Utf8ToPath(*entryUtf8),
                    .stagedPath = Utils::Utf8ToPath(*stagedUtf8),
                    .pluginDir  = Utils::Utf8ToPath(*dirUtf8),
                    .loadStage  = stage,
                    .flags      = *flags,
                    .generation = *recGen,
            });
        }
        return out;
    }

    [[nodiscard]] auto ReadFromPid(const std::uint32_t pid) -> std::optional<RendererNativeManifest> {
        if (pid == 0) {
            return std::nullopt;
        }
        const auto osName = RendererNativeLibsShmName(pid);
        const auto opened = BridgeIpc::NativeSharedMemory::open(osName, kRendererNativeLibsShmSize);
        if (!opened || !(*opened)->valid()) {
            return std::nullopt;
        }
        auto* const       hdr = reinterpret_cast<ShmHeader*>((*opened)->data());
        const auto* const src = reinterpret_cast<const std::byte*>((*opened)->data() + sizeof(ShmHeader));

        std::vector<std::byte> copy;
        for (int attempt = 0; attempt < 8; ++attempt) {
            const std::uint32_t seq1 = std::atomic_ref(hdr->seq).load(std::memory_order_acquire);
            if ((seq1 & 1u) != 0u) {
                continue;
            }
            const std::uint32_t magic   = hdr->magic;
            const std::uint32_t version = hdr->version;
            const std::uint32_t bytes   = hdr->payloadBytes;
            if (magic != kHeaderMagic || version != kHeaderVersion || bytes > kMaxPayloadBytes) {
                return std::nullopt;
            }
            copy.resize(bytes);
            if (bytes > 0) {
                std::memcpy(copy.data(), src, bytes);
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            if (const std::uint32_t seq2 = std::atomic_ref(hdr->seq).load(std::memory_order_acquire); seq1 == seq2) {
                if (bytes == 0) {
                    return RendererNativeManifest{};
                }
                return DecodeManifest(copy);
            }
        }
        return std::nullopt;
    }

} // namespace

auto RendererNativeLibsShmName(const std::uint32_t mainPid) -> std::string {
#if defined(_WIN32)
    return std::format(R"(Local\CloverNT_RendererNativeLibs_{})", mainPid);
#else
    return std::format("/clovernt_rnl_{}_{}", static_cast<unsigned>(::getuid()), mainPid);
#endif
}

auto PublishRendererNativeManifest(const RendererNativeManifest& manifest) -> std::uint64_t {
    auto& [mutex, shm, seq, generation] = GetPublisherState();
    std::lock_guard lock(mutex);

    const std::uint64_t nextGen = manifest.generation > generation ? manifest.generation : (generation + 1u);
    generation                  = nextGen;

    Reflect::WireWriter w(512);
    EncodeManifest(w, manifest, nextGen);
    const auto payload = w.span();
    if (payload.size() > kMaxPayloadBytes) {
        return generation;
    }

    if (!shm) {
        const auto osName  = RendererNativeLibsShmName(BridgeIpc::CurrentProcessId());
        auto       created = BridgeIpc::NativeSharedMemory::create(osName, kRendererNativeLibsShmSize);
        if (!created) {
            return generation;
        }
        shm = std::move(*created);
        std::memset(shm->data(), 0, sizeof(ShmHeader));
    }

    auto* const hdr = reinterpret_cast<ShmHeader*>(shm->data());
    auto* const dst = shm->data() + sizeof(ShmHeader);

    seq = (seq + 1u) | 1u; // odd = write in progress
    std::atomic_ref(hdr->seq).store(seq, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_acq_rel);

    hdr->magic        = kHeaderMagic;
    hdr->version      = kHeaderVersion;
    hdr->payloadBytes = static_cast<std::uint32_t>(payload.size());
    if (!payload.empty()) {
        std::memcpy(dst, payload.data(), payload.size());
    }

    std::atomic_thread_fence(std::memory_order_release);
    ++seq; // even = consistent
    std::atomic_ref(hdr->seq).store(seq, std::memory_order_release);
    return generation;
}

void ClearRendererNativeManifest() noexcept {
    try {
        auto& [mutex, shm, seq, generation] = GetPublisherState();
        std::lock_guard lock(mutex);
        if (shm && shm->valid()) {
            auto* const hdr = reinterpret_cast<ShmHeader*>(shm->data());
            seq             = (seq + 1u) | 1u;
            std::atomic_ref(hdr->seq).store(seq, std::memory_order_release);
            hdr->magic        = kHeaderMagic;
            hdr->version      = kHeaderVersion;
            hdr->payloadBytes = 0u;
            ++seq;
            std::atomic_ref(hdr->seq).store(seq, std::memory_order_release);
        }
        shm.reset();
        generation = 0;
    } catch (...) {}
}

auto ReadRendererNativeManifest(const std::uint32_t mainPidOverride) -> std::optional<RendererNativeManifest> {
    if (mainPidOverride != 0) {
        return ReadFromPid(mainPidOverride);
    }
    for (const auto pid: BridgeIpc::AncestorProcessIds(4)) {
        if (auto manifest = ReadFromPid(pid)) {
            return manifest;
        }
    }
    return std::nullopt;
}

} // namespace CloverNT::Core::Renderer
