// =============================================================================
// SYNWAVE - include/synwave/input_bank.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "synwave/async_resampler.hpp"
#include "synwave/detectors.hpp"
#include "synwave/drift_loop.hpp"
#include "synwave/rtp.hpp"
#include "synwave/signal_fm.hpp"

// The inputs of one FM station and the choice of the one on air: a primary and a backup RTP stream, an emergency file and
// a notice held in memory, and silence when there is nothing else. The list and the operator orders come from outside; the
// change on a fault is made here, so it works with the rest of the system stopped.

namespace synwave::mux {

enum class OnAir : std::uint8_t { Primary = 0, Backup = 1, File = 2, Notice = 3, Silence = 4 };

inline const char* name(OnAir source) {
    constexpr const char* kNames[] = {"primary", "backup", "file", "notice", "silence"};
    return kNames[static_cast<std::size_t>(source)];
}

struct SwitchRules {
    double invalid_s = 2.0;         // no usable content for this long: give way
    double none_s = 10.0;           // neither primary nor backup for this long: the file
    double return_s = 30.0;         // good for this long before going back
    double min_between_s = 10.0;    // between automatic changes, unless what plays stops being usable
    double fade_ms = 50.0;          // change after a fault or an order
    double return_fade_ms = 500.0;  // way back
    double silent_off_s = 600.0;    // nothing at all to play for this long: the chain of blocks ends
    DetectorRules detectors;
};

struct SwitchEvent {
    double at_s;
    OnAir from;
    OnAir to;
    const char* reason;
    double lasted_s;  // how long `from` was on air
};

// Audio held whole in memory and played in a loop, with a cross fade of 50 ms between the end and the start.
class Clip {
public:
    static constexpr std::size_t kMaxBytes = 64U * 1024U * 1024U;  // of the file
    static constexpr std::size_t kFade = 2400;                     // 50 ms at 48 kHz

    // Interleaved stereo at `rate_hz`. Empty on success; on failure the clip stays as it was.
    std::string set(const std::vector<float>& stereo, double rate_hz) {
        const std::size_t frames = stereo.size() / 2;
        if (!(rate_hz >= 8000.0 && rate_hz <= 192000.0) || frames == 0 || frames * 4 > kMaxBytes) {
            return "the clip is empty, too long or has an unusable rate";
        }
        const std::size_t wanted = static_cast<std::size_t>(static_cast<double>(frames) * 48000.0 / rate_hz);
        if (wanted < 2 * kFade) {
            return "the clip must last at least 100 ms";
        }
        std::vector<float> at48(2 * wanted, 0.0F);
        if (rate_hz == 48000.0) {
            std::copy(stereo.begin(), stereo.begin() + static_cast<std::ptrdiff_t>(2 * wanted), at48.begin());
        } else {
            AsyncResampler resampler(2, rate_hz, 48000.0, frames + AsyncResampler::kTaps);
            resampler.push(stereo.data(), frames);
            const std::array<float, 2 * AsyncResampler::kHalf> tail{};
            resampler.push(tail.data(), AsyncResampler::kHalf);
            resampler.read(at48.data(), wanted);
        }
        samples_ = std::move(at48);
        position_ = 0;
        return std::string();
    }

    bool loaded() const { return !samples_.empty(); }
    void rewind() { position_ = 0; }

    void read(float* stereo, std::size_t frames) {
        const std::size_t length = samples_.size() / 2;
        if (length == 0) {
            std::fill(stereo, stereo + 2 * frames, 0.0F);
            return;
        }
        for (std::size_t n = 0; n < frames; ++n) {
            // The last 50 ms are blended with the first 50 ms; the next pass goes on after them.
            const bool tail = position_ >= length - kFade;
            const std::size_t head = tail ? position_ - (length - kFade) : 0;
            const float g = tail ? static_cast<float>(head) / static_cast<float>(kFade) : 0.0F;
            for (std::size_t c = 0; c < 2; ++c) {
                stereo[2 * n + c] = samples_[2 * position_ + c] * (1.0F - g) + samples_[2 * head + c] * g;
            }
            if (++position_ == length) {
                position_ = kFade;
            }
        }
    }

private:
    std::vector<float> samples_;
    std::size_t position_ = 0;
};

// One live input: RTP packets in, blocks of 5 ms at 48 kHz out, following the clock of the sender.
class LiveInput {
public:
    static constexpr std::size_t kBlock = SignalFm::kAudioBlock;

    LiveInput(const rtp::Format& format, double buffer_ms, const DetectorRules& rules)
        : stream_(format),
          resampler_(2, format.rate_hz, 48000.0, static_cast<std::size_t>(format.rate_hz * 2.0 * kMaxBufferMs / 1000.0)),
          loop_(buffer_ms),
          detectors_(rules, format.rate_hz),
          buffer_ms_(buffer_ms),
          packet_(2 * rtp::kMaxFramesPerPacket, 0.0F) {}

    rtp::Input& stream() { return stream_; }
    const rtp::Input& stream() const { return stream_; }
    const Detectors& detectors() const { return detectors_; }
    double waiting_ms() const { return resampler_.waiting_frames() / stream_.format().rate_hz * 1000.0; }
    double trim_ppm() const { return resampler_.trim_ppm(); }
    std::uint64_t dropped_frames() const { return dropped_; }
    std::uint64_t underruns() const { return underruns_; }

    // Content arrives now and, for an input module, its signal is there and locked.
    bool valid() const { return stream_.silent_for() <= 0.1 && stream_.signal_present() && stream_.locked(); }
    bool sound() const { return valid() && !detectors_.silent() && !detectors_.frozen(); }

    // Moves the packets that are due into the resampler.
    void pump() {
        std::size_t frames = 0;
        while ((frames = stream_.take(packet_.data())) != 0) {
            detectors_.push(packet_.data(), frames);
            dropped_ += frames - resampler_.push(packet_.data(), frames);
        }
    }

    void block(float* stereo) {
        pump();
        std::size_t got = 0;
        primed_ = primed_ || waiting_ms() >= buffer_ms_;
        if (primed_) {
            got = resampler_.read(stereo, kBlock);
            if (got < kBlock) {
                primed_ = false;  // dry: fill again before going on
                ++underruns_;
            } else {
                level_sum_ += waiting_ms();
                if (++level_count_ == 20) {
                    resampler_.set_trim_ppm(loop_.update(level_sum_ / 20.0));
                    level_sum_ = 0.0;
                    level_count_ = 0;
                }
            }
        }
        std::fill(stereo + 2 * got, stereo + 2 * kBlock, 0.0F);
        stream_.age(0.005);
    }

private:
    rtp::Input stream_;
    AsyncResampler resampler_;
    DriftLoop loop_;
    Detectors detectors_;
    double buffer_ms_;
    std::vector<float> packet_;
    double level_sum_ = 0.0;
    std::uint64_t dropped_ = 0;
    std::uint64_t underruns_ = 0;
    int level_count_ = 0;
    bool primed_ = false;
};

class InputBank : public BlockFeed {
public:
    static constexpr double kBlockSeconds = 0.005;
    static constexpr std::size_t kMaxEvents = 1000;

    InputBank(const rtp::Format& primary, const rtp::Format& backup, double buffer_ms, const SwitchRules& rules = SwitchRules())
        : rules_(rules), buffer_ms_(buffer_ms), live_{LiveInput(primary, buffer_ms, rules.detectors), LiveInput(backup, buffer_ms, rules.detectors)} {
        events_.reserve(kMaxEvents);
    }

    LiveInput& input(OnAir which) { return live_[which == OnAir::Backup ? 1 : 0]; }
    const LiveInput& input(OnAir which) const { return live_[which == OnAir::Backup ? 1 : 0]; }
    Clip& emergency_file() { return file_; }
    Clip& notice() { return notice_; }

    // An operator order, kept until nullopt (automatic). Only primary, backup, file and silence can be ordered. When an
    // ordered stream fails, the emergency file plays until it is good again.
    void order(std::optional<OnAir> source) { ordered_ = source; }

    OnAir on_air() const { return on_air_; }
    double now_s() const { return now_; }
    const std::vector<SwitchEvent>& events() const { return events_; }
    // Nothing is left to play and it has been so for long enough.
    bool exhausted() const override { return silent_for_ >= rules_.silent_off_s; }

    // Full enough to start a chain: the buffer of the primary and the lead of the engine.
    bool ready() override {
        live_[0].pump();
        live_[1].pump();
        return live_[0].waiting_ms() >= buffer_ms_ + 60.0;
    }

    void next_block(float* stereo) override {
        std::array<std::array<float, 2 * LiveInput::kBlock>, 2> blocks{};
        for (std::size_t i = 0; i < 2; ++i) {
            live_[i].block(blocks[i].data());
            Track& t = track_[i];
            t.invalid_s = live_[i].valid() ? 0.0 : t.invalid_s + kBlockSeconds;
            t.good_s = live_[i].sound() ? t.good_s + kBlockSeconds : 0.0;
        }
        now_ += kBlockSeconds;
        none_s_ = live_[0].sound() || live_[1].sound() ? 0.0 : none_s_ + kBlockSeconds;
        choose();
        silent_for_ = on_air_ == OnAir::Silence && none_s_ > 0.0 && !ordered_ ? silent_for_ + kBlockSeconds : 0.0;

        const auto fetch = [&](OnAir source, std::array<float, 2 * LiveInput::kBlock>& out) {
            switch (source) {
                case OnAir::Primary: out = blocks[0]; break;
                case OnAir::Backup: out = blocks[1]; break;
                case OnAir::File: file_.read(out.data(), LiveInput::kBlock); break;
                case OnAir::Notice: notice_.read(out.data(), LiveInput::kBlock); break;
                case OnAir::Silence: out.fill(0.0F); break;
            }
        };
        std::array<float, 2 * LiveInput::kBlock> to{};
        fetch(on_air_, to);
        if (fade_done_ < fade_blocks_) {
            std::array<float, 2 * LiveInput::kBlock> from{};
            fetch(fading_, from);
            const double total = static_cast<double>(fade_blocks_) * static_cast<double>(LiveInput::kBlock);
            for (std::size_t n = 0; n < LiveInput::kBlock; ++n) {
                const float g = static_cast<float>((static_cast<double>(fade_done_) * static_cast<double>(LiveInput::kBlock) +
                                                    static_cast<double>(n)) / total);
                for (std::size_t c = 0; c < 2; ++c) {
                    to[2 * n + c] = from[2 * n + c] * (1.0F - g) + to[2 * n + c] * g;
                }
            }
            ++fade_done_;
        }
        std::copy(to.begin(), to.end(), stereo);
    }

private:
    struct Track {
        double invalid_s = 0.0;
        double good_s = 0.0;
    };

    // The input has stopped being usable.
    bool failed(std::size_t i) const {
        return track_[i].invalid_s >= rules_.invalid_s || live_[i].detectors().silent() || live_[i].detectors().frozen();
    }

    const char* fault(std::size_t i) const {
        return live_[i].detectors().silent() ? "silence" : live_[i].detectors().frozen() ? "frozen" : "lost";
    }

    OnAir fallback() const { return file_.loaded() ? OnAir::File : notice_.loaded() ? OnAir::Notice : OnAir::Silence; }

    void choose() {
        const bool live = on_air_ == OnAir::Primary || on_air_ == OnAir::Backup;
        const std::size_t current = on_air_ == OnAir::Backup ? 1 : 0;
        if (ordered_) {
            const OnAir wanted = *ordered_;
            if (wanted == OnAir::Primary || wanted == OnAir::Backup) {
                const std::size_t i = wanted == OnAir::Backup ? 1 : 0;
                const bool usable = !failed(i) && (on_air_ == wanted || last_order_ != ordered_ || track_[i].good_s >= rules_.return_s);
                change(usable ? wanted : fallback(), usable ? "order" : fault(i), rules_.fade_ms);
            } else {
                change(wanted == OnAir::File && !file_.loaded() ? fallback() : wanted, "order", rules_.fade_ms);
            }
            last_order_ = ordered_;
            return;
        }
        last_order_.reset();
        if (!started_) {
            // The first choice does not wait for a long proof.
            if (live_[0].sound()) {
                change(OnAir::Primary, "start", rules_.fade_ms);
            } else if (now_ >= rules_.invalid_s && live_[1].sound()) {
                change(OnAir::Backup, "lost", rules_.fade_ms);
            } else if (none_s_ >= rules_.none_s) {
                change(fallback(), "no source", rules_.fade_ms);
            }
            return;
        }
        const bool settled = now_ - changed_at_ >= rules_.min_between_s;
        if (live && failed(current)) {
            const std::size_t other = 1 - current;
            if (live_[other].sound()) {
                change(other == 0 ? OnAir::Primary : OnAir::Backup, fault(current), rules_.fade_ms);
            } else if (none_s_ >= rules_.none_s) {
                change(fallback(), "no source", rules_.fade_ms);
            }
        } else if (on_air_ == OnAir::Backup) {
            if (settled && track_[0].good_s >= rules_.return_s) {
                change(OnAir::Primary, "primary back", rules_.return_fade_ms);
            }
        } else if (!live) {
            if (settled && track_[0].good_s >= rules_.return_s) {
                change(OnAir::Primary, "primary back", rules_.return_fade_ms);
            } else if (settled && track_[1].good_s >= rules_.return_s) {
                change(OnAir::Backup, "backup back", rules_.return_fade_ms);
            } else if (on_air_ != fallback()) {
                change(fallback(), "no source", rules_.fade_ms);
            }
        }
    }

    void change(OnAir to, const char* reason, double fade_ms) {
        if (to == on_air_) {
            started_ = true;
            return;
        }
        if (to == OnAir::File) {
            file_.rewind();
        } else if (to == OnAir::Notice) {
            notice_.rewind();
        }
        if (events_.size() == kMaxEvents) {
            events_.erase(events_.begin());
        }
        events_.push_back({now_, on_air_, to, reason, now_ - changed_at_});
        fading_ = on_air_;
        on_air_ = to;
        changed_at_ = now_;
        fade_blocks_ = std::max(1, static_cast<int>(std::lround(fade_ms / 5.0)));
        fade_done_ = 0;
        started_ = true;
    }

    SwitchRules rules_;
    double buffer_ms_;
    std::array<LiveInput, 2> live_;
    std::array<Track, 2> track_{};
    Clip file_;
    Clip notice_;
    std::vector<SwitchEvent> events_;
    std::optional<OnAir> ordered_;
    std::optional<OnAir> last_order_;
    OnAir on_air_ = OnAir::Silence;
    OnAir fading_ = OnAir::Silence;
    double now_ = 0.0;
    double changed_at_ = 0.0;
    double none_s_ = 0.0;
    double silent_for_ = 0.0;
    int fade_blocks_ = 0;
    int fade_done_ = 0;
    bool started_ = false;
};

}  // namespace synwave::mux
