#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

template <>
struct Alka::Bind<CloverNT::Nt::FileAssistantItem>
    : ReadonlyRecord<CloverNT::Nt::FileAssistantItem, "FileAssistantItem"> {
    static constexpr auto doc = "QQ File Assistant item.";
};

template <>
struct Alka::Bind<CloverNT::Nt::FlashTransferFileSet>
    : ReadonlyRecord<CloverNT::Nt::FlashTransferFileSet, "FlashTransferFileSet"> {
    static constexpr auto doc = "QQ FlashTransfer file set.";
};
