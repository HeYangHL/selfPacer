#include "pacer_controller.hpp"

#include <algorithm>

#include "padding_generator.hpp"
#include "send_packet_to_network.hpp"

namespace {

int64_t BytesToTimeMs(int64_t bytes, int64_t rate_bps)
{
    if (bytes <= 0 || rate_bps <= 0) {
        return 0;
    }
    return (bytes * 8000 + rate_bps - 1) / rate_bps;
}

}  // namespace

PacerController::PacerController(SystemTimeStamp &clock, const PacerConfig& config)
    : config_(config), clock_(clock)
{
    last_process_time_ms_ = clock_.TimeMillis();
    last_send_time_ms_ = last_process_time_ms_;
}

bool PacerController::BlockedByBackpressure()
{
    if(config_.media_rate_bps <= 0)
        return false;
    return (config_.enable_pacer_backpressure && (queue_.SizeInPayloadBytes()* 8 * 1000/config_.media_rate_bps > config_.max_queue_time_ms));
}

PacerController::EnqueueResult PacerController::EnqueuePacket(std::unique_ptr<MediaPacket> packet)
{
    if(!packet)
        return EnqueueResult::kAccepted;
    //背压检查
    if(BlockedByBackpressure())
        return EnqueueResult::kDroppedBackpressure;

    const int64_t now = clock_.TimeMillis();
    const bool was_empty = queue_.Empty();
    if (was_empty) {
        // 参考 webrtc PacingController::EnqueuePacket：空队列时把预算快进到 now，
        // 避免空闲一段时间后一次性补发大量历史预算。
        UpdateBudgetWithElapsedTime(UpdateTimeAndGetElapsedMs(now));
    }
    seen_first_packet_ = true;
    queue_.Push(now, std::move(packet));
    return EnqueueResult::kAccepted;
}

int64_t PacerController::UpdateTimeAndGetElapsedMs(int64_t now_ms)
{
    const int64_t elapsed_ms = now_ms - last_process_time_ms_;
    last_process_time_ms_ = now_ms;
    return elapsed_ms > 0 ? elapsed_ms : 0;
}

void PacerController::UpdateBudgetWithElapsedTime(int64_t elapsed_ms)
{
    if (elapsed_ms <= 0) {
        return;
    }
    // 参考 webrtc kMaxDebtInTime/kMaxElapsedTime：限制单次可消化的时间，
    // 防止长时间空闲后瞬间把债务全部清空造成突发。
    elapsed_ms = std::min(elapsed_ms, kMaxDebtInTimeMs);

    if (config_.media_rate_bps > 0) {
        const int64_t drain = static_cast<int64_t>(config_.media_rate_bps) * elapsed_ms / 8000;
        media_debt_bytes_ -= std::min(media_debt_bytes_, drain);
    }
    if (config_.padding_rate_bps > 0) {
        const int64_t drain = static_cast<int64_t>(config_.padding_rate_bps) * elapsed_ms / 8000;
        padding_debt_bytes_ -= std::min(padding_debt_bytes_, drain);
    }
}

void PacerController::UpdateBudgetWithSentData(int64_t packet_size)
{
    // 参考 webrtc UpdateBudgetWithSentData / UpdatePaddingBudgetWithSentData。
    // 媒体桶对所有已发包记账；填充桶在启用 padding_rate 时同样对所有包记账。
    media_debt_bytes_ += packet_size;
    if (config_.media_rate_bps > 0) {
        const int64_t cap = static_cast<int64_t>(config_.media_rate_bps) * kMaxDebtInTimeMs / 8000;
        media_debt_bytes_ = std::min(media_debt_bytes_, cap);
    }

    if (config_.padding_rate_bps > 0) {
        padding_debt_bytes_ += packet_size;
        const int64_t cap = static_cast<int64_t>(config_.padding_rate_bps) * kMaxDebtInTimeMs / 8000;
        padding_debt_bytes_ = std::min(padding_debt_bytes_, cap);
    }
}

int64_t PacerController::PaddingToAdd() const
{
    if (config_.padding_rate_bps <= 0 || config_.target_padding_duration_ms <= 0 ||
        config_.max_padding_packet_size == 0) {
        return 0;
    }
    // 参考 webrtc PacingController::PaddingToAdd：只有填充桶耗尽后才补一批，
    // 目标 = padding_rate * kTargetPaddingDuration。
    if (padding_debt_bytes_ != 0) {
        return 0;
    }
    return static_cast<int64_t>(config_.padding_rate_bps) *
           config_.target_padding_duration_ms / 8000;
}

bool PacerController::ShouldSendKeepalive(int64_t now_ms) const
{
    if (!config_.enable_keepalive || !seen_first_packet_ || !queue_.Empty()) {
        return false;
    }
    return now_ms - last_send_time_ms_ >= config_.keepalive_interval_ms;
}

int64_t PacerController::NextSendTimeMs() const
{
    if (!queue_.Empty()) {
        const int64_t drain_ms = BytesToTimeMs(media_debt_bytes_, config_.media_rate_bps);
        int64_t burst_ms = 0;
        if (config_.send_burst_interval_ms > 0 && config_.media_rate_bps > 0) {
            const int64_t max_burst_ms = BytesToTimeMs(kMaxBurstSize, config_.media_rate_bps);
            burst_ms = std::min<int64_t>(config_.send_burst_interval_ms, max_burst_ms);
        }
        // 参考 webrtc PacingController::NextSendTime：
        // 债务不超过突发窗口时允许立即继续发（burst），否则等债务消化。
        // 注意：本项目时间粒度为 ms，drain 向上取整后可能与 burst 相等；
        // 用 >= 抵消取整误差（webrtc 用微秒，等价于 4.08ms < 5ms）。
        return last_process_time_ms_ + (burst_ms >= drain_ms ? 0 : drain_ms);
    }

    if (!seen_first_packet_) {
        return kNoPendingSendTime;
    }

    int64_t next_send_time_ms = kNoPendingSendTime;
    if (config_.padding_rate_bps > 0) {
        const int64_t media_drain_ms = BytesToTimeMs(media_debt_bytes_, config_.media_rate_bps);
        const int64_t padding_drain_ms = BytesToTimeMs(padding_debt_bytes_, config_.padding_rate_bps);
        next_send_time_ms = last_process_time_ms_ + std::max(media_drain_ms, padding_drain_ms);
    }

    if (config_.enable_keepalive) {
        const int64_t keepalive_time_ms = last_send_time_ms_ + config_.keepalive_interval_ms;
        if (next_send_time_ms == kNoPendingSendTime || keepalive_time_ms < next_send_time_ms) {
            next_send_time_ms = keepalive_time_ms;
        }
    }
    return next_send_time_ms;
}

int PacerController::ProcessPackets(int64_t now_ms, PacketSender& sender)
{
    int sent = 0;

    // 参考 webrtc pacing_controller.cc:400：keepalive 在正常发送循环之前处理。
    if (ShouldSendKeepalive(now_ms)) {
        auto packet = std::make_unique<MediaPacket>();
        packet->set_flow_id(last_send_flow_id_);
        packet->set_type(RtpPacketMediaType::kPadding);
        const uint8_t zero = 0;
        packet->set_playload(&zero, 1);
        sender.SendPacket(std::move(packet));
        ++sent;
        last_send_time_ms_ = now_ms;
        UpdateBudgetWithSentData(1);
    }

    int64_t target_send_time_ms = NextSendTimeMs();
    if (target_send_time_ms == kNoPendingSendTime || target_send_time_ms > now_ms) {
        // 未到期：只推进预算，不发送。
        UpdateBudgetWithElapsedTime(UpdateTimeAndGetElapsedMs(now_ms));
        if (sent > 0) {
            sender.OnBatchComplete();
        }
        return sent;
    }

    // 参考 webrtc：把 last_process 推进到“计划发送时刻”而不是 now，
    // 这样定时器晚醒时可以按槽位补发，而不是把延迟永久累积下去。
    UpdateBudgetWithElapsedTime(UpdateTimeAndGetElapsedMs(target_send_time_ms));

    while (sent < kMaxPacketsPerProcess) {
        if (queue_.Empty()) {
            // 参考 webrtc pacing_controller.cc:475：按 padding_rate 补齐填充。
            const int64_t padding_to_add = PaddingToAdd();
            if (padding_to_add <= 0) {
                break;
            }
            PaddingGenerator generator(config_.max_padding_packet_size);
            auto packets = generator.GeneratePadding(padding_to_add, last_send_flow_id_);
            if (packets.empty()) {
                break;
            }
            for (auto& packet : packets) {
                queue_.Push(now_ms, std::move(packet));
            }
            continue;
        }

        std::unique_ptr<MediaPacket> packet = queue_.Pop();
        if (!packet) {
            break;
        }
        const bool is_padding = packet->get_type() == RtpPacketMediaType::kPadding;
        const int64_t packet_size = static_cast<int64_t>(packet->get_size());
        if (!is_padding) {
            last_send_flow_id_ = packet->get_flow_id();
        }
        sender.SendPacket(std::move(packet));
        ++sent;
        last_send_time_ms_ = now_ms;
        UpdateBudgetWithSentData(packet_size);

        target_send_time_ms = NextSendTimeMs();
        if (target_send_time_ms == kNoPendingSendTime || target_send_time_ms > now_ms) {
            break;
        }
        UpdateBudgetWithElapsedTime(UpdateTimeAndGetElapsedMs(target_send_time_ms));
    }

    if (sent > 0) {
        sender.OnBatchComplete();
    }
    return sent;
}
