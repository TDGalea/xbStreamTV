// Receive-side packet-loss recovery for the video track (libdatachannel only ships the sender
// side): detects RTP sequence gaps, sends RTCP NACKs, unwraps RTX retransmissions (RFC 4588)
// and releases packets in order to the depacketizer, waiting briefly for missing ones. If a
// packet can't be recovered in time it is skipped and a keyframe is requested (PLI).
//
// Chain it between RtcpReceivingSession and the depacketizer (incoming runs last-to-first):
//   track->setMediaHandler(depacketizer); track->chainMediaHandler(recovery);
//   track->chainMediaHandler(rtcpSession);
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>

#include <rtc/rtc.hpp>

namespace xs {

struct RecoveryStats {
    std::atomic<uint64_t> packets{0};      // media packets received (first copy)
    std::atomic<uint64_t> missing{0};      // sequence numbers detected missing
    std::atomic<uint64_t> recovered{0};    // missing packets that arrived later (RTX or reordered)
    std::atomic<uint64_t> rtx{0};          // RTX packets received
    std::atomic<uint64_t> lost{0};         // given up on (frame damaged, keyframe requested)
    std::atomic<uint64_t> nacks{0};        // NACK packets sent
    std::atomic<uint64_t> plis{0};         // keyframe requests sent
};

class RtpRecovery : public rtc::MediaHandler {
public:
    struct Config {
        std::map<uint8_t, uint8_t> rtx_to_media;  // RTX payload type -> original payload type
        std::chrono::milliseconds max_wait{80};   // how long to hold later packets for a missing one
        std::chrono::milliseconds nack_retry{25}; // re-send a NACK if still missing after this
        int max_nacks = 3;
    };

    explicit RtpRecovery(Config config);

    void incoming(rtc::message_vector &messages, const rtc::message_callback &send) override;

    const RecoveryStats &stats() const { return stats_; }
    // Called (from the network thread) when a packet was given up on.
    void on_loss(std::function<void()> cb) { on_loss_ = std::move(cb); }

private:
    struct Missing {
        std::chrono::steady_clock::time_point first, last_nack;
        int nacks = 0;
    };

    int64_t unwrap(uint16_t seq);
    rtc::message_ptr unwrap_rtx(const rtc::message_ptr &msg, uint8_t media_pt);
    void send_nack(const std::vector<int64_t> &seqs, const rtc::message_callback &send);
    void send_pli(const rtc::message_callback &send);

    Config config_;
    std::mutex mutex_;
    bool started_ = false;
    int64_t next_ = 0, highest_ = -1;
    uint32_t media_ssrc_ = 0;
    std::map<int64_t, rtc::message_ptr> buffer_;
    std::map<int64_t, Missing> missing_;
    std::chrono::steady_clock::time_point last_pli_{};
    RecoveryStats stats_;
    std::function<void()> on_loss_;
    double test_drop_percent_ = 0;
};

}  // namespace xs
