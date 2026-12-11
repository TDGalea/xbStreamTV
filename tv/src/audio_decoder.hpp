// Opus -> interleaved 16-bit PCM (48 kHz stereo), with packet-loss concealment for gaps
// detected from RTP timestamps. Not thread-safe; call from one thread (the audio track's).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

struct OpusDecoder;

namespace xs {

class AudioDecoder {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kChannels = 2;

    AudioDecoder();
    ~AudioDecoder();
    AudioDecoder(const AudioDecoder &) = delete;
    AudioDecoder &operator=(const AudioDecoder &) = delete;

    // Decodes one packet; calls `out` with each block of PCM (concealment first, if any gap).
    using Output = std::function<void(const int16_t *pcm, int samples_per_channel)>;
    void decode(const std::byte *data, size_t size, uint32_t rtp_ts, const Output &out);

    // Forget stream state (timestamps, decoder history) before a new stream.
    void reset();

    uint64_t decoded() const { return decoded_; }
    uint64_t concealed() const { return concealed_; }
    uint64_t errors() const { return errors_; }

private:
    OpusDecoder *dec_ = nullptr;
    std::vector<int16_t> pcm_;
    bool have_ts_ = false;
    uint32_t next_ts_ = 0;
    uint64_t decoded_ = 0, concealed_ = 0, errors_ = 0;
};

}  // namespace xs
