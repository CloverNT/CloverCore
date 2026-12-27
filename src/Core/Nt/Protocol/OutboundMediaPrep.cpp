#include <CloverNT/Core/Nt/Protocol/OutboundMediaPrep.hpp>

#include <filesystem>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Core::Nt::Codec {

auto HasOutboundMediaSegments(const std::span<const CloverNT::Nt::MessageSegment> segments) noexcept -> bool {
    for (const auto& seg: segments) {
        if (seg.is<CloverNT::Nt::ImageSeg>() || seg.is<CloverNT::Nt::VoiceSeg>() || seg.is<CloverNT::Nt::VideoSeg>() ||
            seg.is<CloverNT::Nt::FileSeg>()) {
            return true;
        }
    }
    return false;
}

auto PrepareOutboundMedia(const std::span<const CloverNT::Nt::MessageSegment> segments)
        -> Expected<std::shared_ptr<PreparedOutboundMedia>> {
    auto out = std::make_shared<PreparedOutboundMedia>();
    out->entries.resize(segments.size());

    std::vector<std::filesystem::path> newlyStaged;
    const auto                         cleanupStagedOnFailure = [&newlyStaged]() noexcept {
        for (const auto& p: newlyStaged) {
            std::error_code ec;
            std::filesystem::remove(p, ec);
        }
    };

    for (std::size_t idx = 0; idx < segments.size(); ++idx) {
        Expected<void> stepRes = segments[idx].visit([&]<class SegT>(const SegT& s) -> Expected<void> {
            if constexpr (std::same_as<SegT, CloverNT::Nt::ImageSeg>) {
                const auto& input = !s.file.empty() ? s.file : !s.path.empty() ? s.path : s.url;
                auto        res   = ResolveMediaResource(input, "jpg");
                if (!res) {
                    return Unexpected(std::move(res).error());
                }
                PreparedMediaEntry entry{};
                entry.imageMeta   = InspectImageFile(res->localPath);
                entry.resource    = std::move(*res);
                out->entries[idx] = std::move(entry);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::VoiceSeg>) {
                const auto& input = !s.file.empty() ? s.file : !s.path.empty() ? s.path : s.url;
                auto        res   = ResolveMediaResource(input, "silk");
                if (!res) {
                    return Unexpected(std::move(res).error());
                }
                PreparedMediaEntry entry{};
                entry.audioMeta   = InspectAudioFile(res->localPath);
                entry.resource    = std::move(*res);
                out->entries[idx] = std::move(entry);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::VideoSeg>) {
                const auto& input = !s.file.empty() ? s.file : !s.path.empty() ? s.path : s.url;
                auto        res   = ResolveMediaResource(input, "mp4");
                if (!res) {
                    return Unexpected(std::move(res).error());
                }
                PreparedMediaEntry entry{};
                entry.videoMeta = InspectVideoFile(res->localPath);
                entry.resource  = std::move(*res);
                if (!s.thumb.empty()) {
                    if (auto tRes = ResolveMediaResource(s.thumb, "jpg")) {
                        entry.thumbImageMeta = InspectImageFile(tRes->localPath);
                        entry.thumbResource.emplace(std::move(*tRes));
                    }
                }
                out->entries[idx] = std::move(entry);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::FileSeg>) {
                const auto& input = !s.file.empty() ? s.file : !s.path.empty() ? s.path : s.url;
                auto        res   = ResolveMediaResource(input, "bin");
                if (!res) {
                    return Unexpected(std::move(res).error());
                }
                const bool wasTemp    = res->isTempFile;
                auto       stagedPath = StageTempFileForSend(*res);
                if (!stagedPath) {
                    return Unexpected(std::move(stagedPath).error());
                }
                if (wasTemp) {
                    newlyStaged.push_back(*stagedPath);
                }
                PreparedMediaEntry entry{};
                entry.imageMeta   = InspectImageFile(*stagedPath);
                entry.stagedPath  = std::move(*stagedPath);
                entry.resource    = std::move(*res);
                out->entries[idx] = std::move(entry);
            }
            return {};
        });
        if (!stepRes) {
            cleanupStagedOnFailure();
            return Unexpected(std::move(stepRes).error());
        }
    }

    return out;
}

} // namespace CloverNT::Core::Nt::Codec
