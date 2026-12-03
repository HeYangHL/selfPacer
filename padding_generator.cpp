#include "padding_generator.hpp"

#include <algorithm>

PaddingGenerator::PaddingGenerator(size_t max_packet_size)
    : max_packet_size_(max_packet_size)
{
}

std::vector<std::unique_ptr<MediaPacket>> PaddingGenerator::GeneratePadding(
    size_t target_bytes, uint32_t flow_id) const
{
    std::vector<std::unique_ptr<MediaPacket>> packets;
    if (target_bytes == 0 || max_packet_size_ == 0) {
        return packets;
    }

    size_t remaining = target_bytes;
    while (remaining > 0) {
        const size_t packet_size = std::min(remaining, max_packet_size_);
        std::vector<uint8_t> payload(packet_size, 0);
        auto packet = std::make_unique<MediaPacket>();
        packet->set_flow_id(flow_id);
        packet->set_type(RtpPacketMediaType::kPadding);
        packet->set_playload(payload);
        packets.push_back(std::move(packet));
        remaining -= packet_size;
    }
    return packets;
}
