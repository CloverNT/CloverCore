#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/Segments.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace CloverNT::Core::Nt::Codec {

struct PreparedMediaEntry {
    ResolvedResource                resource;
    ImageInspection                 imageMeta;
    AudioInspection                 audioMeta;
    VideoInspection                 videoMeta;
    std::optional<ResolvedResource> thumbResource;
    ImageInspection                 thumbImageMeta;
    std::filesystem::path           stagedPath;
};

struct PreparedOutboundMedia {
    std::vector<std::optional<PreparedMediaEntry>> entries;
};

[[nodiscard]] auto HasOutboundMediaSegments(std::span<const CloverNT::Nt::MessageSegment> segments) noexcept -> bool;

[[nodiscard]] auto PrepareOutboundMedia(std::span<const CloverNT::Nt::MessageSegment> segments)
        -> Expected<std::shared_ptr<PreparedOutboundMedia>>;

} // namespace CloverNT::Core::Nt::Codec
