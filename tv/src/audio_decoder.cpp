#include "audio_decoder.hpp"

#include <opus/opus.h>

#include <algorithm>
#include <stdexcept>

#include "log.hpp"

namespace xs {

namespace {
constexpr int kMaxFrame = 5760;  // 120 ms at 48 kHz, Opus's largest frame
}

AudioDecoder::AudioDecoder() : pcm_(kMaxFrame * kChannels) {
    int err = 0;
    dec_ = opus_decoder_create(kSampleRate, kChannels, &err);
    if (err != OPUS_OK || !dec_) throw std::runtime_error(std::string("opus_decoder_create: ") + opus_strerror(err));
}

AudioDecoder::~AudioDecoder() {
    if (dec_) opus_decoder_destroy(dec_);
}

void AudioDecoder::reset() {
    opus_decoder_ctl(dec_, OPUS_RESET_STATE);
    have_ts_ = false;
    decoded_ = concealed_ = errors_ = 0;
}

void AudioDecoder::decode(const std::byte *data, size_t size, uint32_t rtp_ts, const Output &out) {
    const auto *bytes = reinterpret_cast<const unsigned char *>(data);
    int frame = opus_packet_get_nb_samples(bytes, static_cast<opus_int32>(size), kSampleRate);
    if (frame <= 0) frame = 960;

    // RTP timestamps advance by samples (48 kHz clock). A forward jump means lost packets:
    // conceal up to 100 ms of them with Opus PLC so playback stays continuous.
    if (have_ts_) {
        auto gap = static_cast<int32_t>(rtp_ts - next_ts_);
        if (gap < 0) return;  // late or duplicate packet: already concealed / played
        int missing = std::min(gap, kSampleRate / 10);
        while (missing >= frame) {
            int n = opus_decode(dec_, nullptr, 0, pcm_.data(), frame, 0);
            if (n <= 0) break;
            concealed_ += n;
            out(pcm_.data(), n);
            missing -= n;
        }
    }
    have_ts_ = true;
    next_ts_ = rtp_ts + static_cast<uint32_t>(frame);

    int n = opus_decode(dec_, bytes, static_cast<opus_int32>(size), pcm_.data(), kMaxFrame, 0);
    if (n < 0) {
        if (errors_++ < 5) LOGW("audio", "opus_decode: %s", opus_strerror(n));
        return;
    }
    decoded_ += n;
    out(pcm_.data(), n);
}

}  // namespace xs
