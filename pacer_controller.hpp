#ifndef __PACER_CONTROLLER_HPP__
#define __PACER_CONTROLLER_HPP__

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>

#include "pacer_packet_queue.hpp"
#include "system_timestamp.hpp"

class PacketSender;

struct PacerConfig{
    int media_rate_bps = 2000000; //码率
    int max_queue_time_ms = 500; //背压阈值
    bool enable_pacer_backpressure = true; //是否开启背压
    int padding_rate_bps = 0; //填充码率；0 表示不主动填满，仅保留 keepalive
    int send_burst_interval_ms = 5; //允许一次突发发送的时间窗口
    int target_padding_duration_ms = 5; //每次补充的填充时长
    int keepalive_interval_ms = 500; //空闲时 keepalive 间隔
    bool enable_keepalive = true; //空闲时是否发送 1 字节 padding
    size_t max_padding_packet_size = 1200; //单个 padding 包最大负载
};

class PacerController{
public:
    enum class EnqueueResult {
        kAccepted = 0,
        kDroppedBackpressure = -1,  // 队列过长，丢弃新包
    };

    // 队列为空时 NextSendTimeMs() 的返回值（表示“没有待发时刻”）
    static constexpr int64_t kNoPendingSendTime = std::numeric_limits<int64_t>::max();
    // 初版：单次 ProcessPackets 最多发送的包数，避免长时间占用锁
    static constexpr int kMaxPacketsPerProcess = 64;

    explicit PacerController(SystemTimeStamp &clock, const PacerConfig& config = PacerConfig());
    bool BlockedByBackpressure();
    PacerController::EnqueueResult EnqueuePacket(std::unique_ptr<MediaPacket> packet);

    // ---- 定时层（TimerTask）依赖的接口 ----
    bool Empty() const { return queue_.Empty(); }
    // 下次允许发送的时刻(ms)；无待发工作返回 kNoPendingSendTime
    int64_t NextSendTimeMs() const;
    // 发送所有“已到期”的包；返回本次发送的包数
    int ProcessPackets(int64_t now_ms, PacketSender& sender);

private:
    // webrtc pacing_controller.cc: kMaxBurstSize / kMaxDebtInTime
    static constexpr int64_t kMaxBurstSize = 63000;
    static constexpr int64_t kMaxDebtInTimeMs = 500;

    int64_t UpdateTimeAndGetElapsedMs(int64_t now_ms);
    void UpdateBudgetWithElapsedTime(int64_t elapsed_ms);
    void UpdateBudgetWithSentData(int64_t packet_size);
    int64_t PaddingToAdd() const;
    bool ShouldSendKeepalive(int64_t now_ms) const;

    PacerPacketQueue queue_;
    PacerConfig config_;
    SystemTimeStamp& clock_;

    // 双桶债务（单位：字节），参考 webrtc media_debt_ / padding_debt_
    int64_t media_debt_bytes_ = 0;
    int64_t padding_debt_bytes_ = 0;
    int64_t last_process_time_ms_ = 0;
    int64_t last_send_time_ms_ = 0;
    uint32_t last_send_flow_id_ = 0;
    bool seen_first_packet_ = false;
};


#endif
