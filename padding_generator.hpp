#ifndef _PADDING_GENERATOR_HPP_
#define _PADDING_GENERATOR_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "media_packet.hpp"

// 参考 webrtc PacketSender::GeneratePadding / RTPSender::GeneratePadding：
// 按目标字节数生成若干个 kPadding 包，负载为 0。
class PaddingGenerator {
public:
    explicit PaddingGenerator(size_t max_packet_size);

    std::vector<std::unique_ptr<MediaPacket>> GeneratePadding(
        size_t target_bytes, uint32_t flow_id) const;

private:
    size_t max_packet_size_;
};

#endif
