#include "rtp_recovery.hpp"

#include <arpa/inet.h>

#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include "log.hpp"

namespace xs {

using clock_type = std::chrono::steady_clock;

RtpRecovery::RtpRecovery(Config config) : config_(std::move(config)) {
    // Test hook: XS_TEST_DROP=<percent> drops that share of incoming (non-RTX) media packets.
    if (const char *d = getenv("XS_TEST_DROP")) {
        test_drop_percent_ = atof(d);
        LOGW("rtp", "TEST: dropping %.1f%% of incoming video packets", test_drop_percent_);
    }
}

// Extend a 16-bit sequence number to 64 bits, choosing the value nearest the newest seen.
int64_t RtpRecovery::unwrap(uint16_t seq) {
    if (highest_ < 0) return seq;
    int64_t base = highest_ & ~int64_t{0xffff};
    int64_t candidate = base | seq;
    if (candidate - highest_ > 0x8000) candidate -= 0x10000;
    else if (highest_ - candidate > 0x8000) candidate += 0x10000;
    return candidate;
}

// RFC 4588: RTX payload = original sequence number (2 bytes) + original payload.
rtc::message_ptr RtpRecovery::unwrap_rtx(const rtc::message_ptr &msg, uint8_t media_pt) {
    auto *h = reinterpret_cast<const rtc::RtpHeader *>(msg->data());
    size_t hdr = h->getSize(msg->size()), total = msg->size();
    if (total < hdr + 2 || media_ssrc_ == 0) return nullptr;
    const auto *body = reinterpret_cast<const uint8_t *>(msg->data()) + hdr;
    uint16_t osn = static_cast<uint16_t>(body[0] << 8 | body[1]);

    rtc::binary out(total - 2);
    memcpy(out.data(), msg->data(), hdr);
    memcpy(out.data() + hdr, msg->data() + hdr + 2, total - hdr - 2);
    auto *oh = reinterpret_cast<rtc::RtpHeader *>(out.data());
    oh->setSeqNumber(osn);
    oh->setPayloadType(media_pt);
    oh->setSsrc(media_ssrc_);
    return rtc::make_message(std::move(out), rtc::Message::Binary);
}

// RFC 4585 Generic NACK: PT=205 FMT=1; FCI = (PID, BLP) pairs covering 17 seqs each.
void RtpRecovery::send_nack(const std::vector<int64_t> &seqs, const rtc::message_callback &send) {
    if (seqs.empty() || media_ssrc_ == 0) return;
    std::vector<std::pair<uint16_t, uint16_t>> parts;
    for (int64_t s : seqs) {
        if (!parts.empty()) {
            int diff = static_cast<uint16_t>(static_cast<uint16_t>(s) - parts.back().first);
            if (diff >= 1 && diff <= 16) {
                parts.back().second |= static_cast<uint16_t>(1u << (diff - 1));
                continue;
            }
        }
        parts.emplace_back(static_cast<uint16_t>(s), 0);
    }
    size_t words = 2 + parts.size();  // sender SSRC + media SSRC + FCI
    rtc::binary pkt(4 * (words + 1));
    auto *p = reinterpret_cast<uint8_t *>(pkt.data());
    p[0] = 0x80 | 1;
    p[1] = 205;
    uint16_t len = htons(static_cast<uint16_t>(words));
    memcpy(p + 2, &len, 2);
    uint32_t sender = htonl(1), media = htonl(media_ssrc_);
    memcpy(p + 4, &sender, 4);
    memcpy(p + 8, &media, 4);
    for (size_t i = 0; i < parts.size(); i++) {
        uint16_t pid = htons(parts[i].first), blp = htons(parts[i].second);
        memcpy(p + 12 + 4 * i, &pid, 2);
        memcpy(p + 14 + 4 * i, &blp, 2);
    }
    send(rtc::make_message(std::move(pkt), rtc::Message::Control));
    stats_.nacks++;
}

// RFC 4585 Picture Loss Indication: PT=206 FMT=1. Rate-limited.
void RtpRecovery::send_pli(const rtc::message_callback &send) {
    auto now = clock_type::now();
    if (media_ssrc_ == 0 || now - last_pli_ < std::chrono::milliseconds(200)) return;
    last_pli_ = now;
    rtc::binary pkt(12);
    auto *p = reinterpret_cast<uint8_t *>(pkt.data());
    p[0] = 0x80 | 1;
    p[1] = 206;
    uint16_t len = htons(2);
    memcpy(p + 2, &len, 2);
    uint32_t sender = htonl(1), media = htonl(media_ssrc_);
    memcpy(p + 4, &sender, 4);
    memcpy(p + 8, &media, 4);
    send(rtc::make_message(std::move(pkt), rtc::Message::Control));
    stats_.plis++;
}

void RtpRecovery::incoming(rtc::message_vector &messages, const rtc::message_callback &send) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto now = clock_type::now();
    rtc::message_vector out;
    std::vector<int64_t> to_nack;
    bool gave_up = false;

    for (auto &msg : messages) {
        if (msg->type == rtc::Message::Control || msg->size() < sizeof(rtc::RtpHeader)) {
            out.push_back(std::move(msg));
            continue;
        }
        auto *h = reinterpret_cast<const rtc::RtpHeader *>(msg->data());
        if (msg->size() < h->getSize(msg->size())) continue;
        uint8_t pt = h->payloadType();

        auto rtx = config_.rtx_to_media.find(pt);
        if (rtx != config_.rtx_to_media.end()) {
            stats_.rtx++;
            msg = unwrap_rtx(msg, rtx->second);
            if (!msg) continue;
            h = reinterpret_cast<const rtc::RtpHeader *>(msg->data());
        } else {
            media_ssrc_ = h->ssrc();
            if (test_drop_percent_ > 0) {
                static std::mt19937 rng{12345};
                if (std::uniform_real_distribution<double>(0, 100)(rng) < test_drop_percent_) continue;
            }
        }

        int64_t seq = unwrap(h->seqNumber());
        if (!started_) {
            started_ = true;
            next_ = seq;
            highest_ = seq - 1;
        }
        if (seq > highest_ + 3000 || seq < next_ - 3000) {
            // Discontinuity (stream reset): start over from here.
            LOGW("rtp", "Sequence jump %lld -> %lld, resetting", (long long) next_, (long long) seq);
            for (auto &[s, m] : buffer_) out.push_back(m);
            buffer_.clear();
            missing_.clear();
            next_ = seq;
            highest_ = seq - 1;
        }
        if (seq < next_ || buffer_.count(seq)) continue;  // late or duplicate

        if (missing_.erase(seq)) stats_.recovered++;
        else stats_.packets++;
        buffer_.emplace(seq, msg);

        if (seq > highest_) {
            for (int64_t s = highest_ + 1; s < seq; s++) {
                if (!buffer_.count(s)) {
                    missing_[s] = Missing{now, now, 1};
                    to_nack.push_back(s);
                    stats_.missing++;
                }
            }
            highest_ = seq;
        }
    }

    // Retry NACKs for packets still missing.
    for (auto &[s, m] : missing_) {
        if (m.nacks < config_.max_nacks && now - m.last_nack >= config_.nack_retry) {
            m.last_nack = now;
            m.nacks++;
            to_nack.push_back(s);
        }
    }
    send_nack(to_nack, send);

    // Release packets in order; skip a missing one once it has waited too long.
    while (!buffer_.empty()) {
        auto it = buffer_.find(next_);
        if (it != buffer_.end()) {
            out.push_back(it->second);
            buffer_.erase(it);
            next_++;
            continue;
        }
        auto miss = missing_.find(next_);
        if (miss != missing_.end()) {
            if (now - miss->second.first < config_.max_wait) break;
            missing_.erase(miss);
            stats_.lost++;
            gave_up = true;
            next_++;
            continue;
        }
        next_ = buffer_.begin()->first;  // nothing known about this gap; jump ahead
    }

    if (gave_up) {
        send_pli(send);
        if (on_loss_) on_loss_();
    }
    messages.swap(out);
}

}  // namespace xs
