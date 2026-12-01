#include "audio/audio_engine.h"

#include "core/log.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define DR_WAV_IMPLEMENTATION
#include <dr_wav.h>

#define DR_MP3_IMPLEMENTATION
#include <dr_mp3.h>

#define STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.c>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#if defined(GMS_HAS_SDL_AUDIO)
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace gms {

namespace {

constexpr int kOutputSampleRate = 44100;

void resample_to_stereo_44100(
    const float* src,
    std::size_t src_frames,
    int src_channels,
    int src_rate,
    std::vector<float>& out_stereo) {
    if (src == nullptr || src_frames == 0u || src_channels <= 0 || src_rate <= 0) {
        out_stereo.clear();
        return;
    }

    const double ratio = static_cast<double>(src_rate) / static_cast<double>(kOutputSampleRate);
    const std::size_t dst_frames = std::max<std::size_t>(
        1u,
        static_cast<std::size_t>(std::ceil(static_cast<double>(src_frames) / ratio)));
    out_stereo.resize(dst_frames * 2u);

    for (std::size_t i = 0; i < dst_frames; ++i) {
        const double pos = static_cast<double>(i) * ratio;
        const std::size_t idx0 = std::min(src_frames - 1u, static_cast<std::size_t>(pos));
        const std::size_t idx1 = std::min(src_frames - 1u, idx0 + 1u);
        const float frac = static_cast<float>(pos - static_cast<double>(idx0));

        float l0 = 0.0f, r0 = 0.0f, l1 = 0.0f, r1 = 0.0f;
        if (src_channels == 1) {
            l0 = r0 = src[idx0];
            l1 = r1 = src[idx1];
        } else {
            l0 = src[idx0 * static_cast<std::size_t>(src_channels) + 0u];
            r0 = src[idx0 * static_cast<std::size_t>(src_channels) + 1u];
            l1 = src[idx1 * static_cast<std::size_t>(src_channels) + 0u];
            r1 = src[idx1 * static_cast<std::size_t>(src_channels) + 1u];
        }
        out_stereo[i * 2u + 0u] = l0 + (l1 - l0) * frac;
        out_stereo[i * 2u + 1u] = r0 + (r1 - r0) * frac;
    }
}

bool decode_audio_blob(AudioFormat fmt, std::span<const std::uint8_t> bytes, DecodedSound& out) {
    if (bytes.empty()) {
        return false;
    }

    if (fmt == AudioFormat::Wav ||
        (bytes.size() >= 4u && std::memcmp(bytes.data(), "RIFF", 4) == 0)) {
        unsigned int channels = 0;
        unsigned int sample_rate = 0;
        drwav_uint64 total_frames = 0;
        float* pcm = drwav_open_memory_and_read_pcm_frames_f32(
            bytes.data(), bytes.size(), &channels, &sample_rate, &total_frames, nullptr);
        if (pcm != nullptr) {
            resample_to_stereo_44100(pcm, static_cast<std::size_t>(total_frames),
                                     static_cast<int>(channels), static_cast<int>(sample_rate), out.pcm_stereo);
            drwav_free(pcm, nullptr);
            out.duration_seconds = static_cast<double>(out.pcm_stereo.size() / 2u) / static_cast<double>(kOutputSampleRate);
            out.loaded = true;
            return true;
        }
    }

    if (fmt == AudioFormat::Ogg ||
        (bytes.size() >= 4u && std::memcmp(bytes.data(), "OggS", 4) == 0)) {
        int channels = 0;
        int sample_rate = 0;
        short* pcm16 = nullptr;
        const int frames = stb_vorbis_decode_memory(
            bytes.data(), static_cast<int>(bytes.size()), &channels, &sample_rate, &pcm16);
        if (frames > 0 && pcm16 != nullptr) {
            const std::size_t total_samples = static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels);
            std::vector<float> tmp(total_samples);
            for (std::size_t i = 0; i < total_samples; ++i) {
                tmp[i] = static_cast<float>(pcm16[i]) / 32768.0f;
            }
            std::free(pcm16);
            resample_to_stereo_44100(tmp.data(), static_cast<std::size_t>(frames),
                                     channels, sample_rate, out.pcm_stereo);
            out.duration_seconds = static_cast<double>(out.pcm_stereo.size() / 2u) / static_cast<double>(kOutputSampleRate);
            out.loaded = true;
            return true;
        }
        if (pcm16 != nullptr) {
            std::free(pcm16);
        }
    }

    if (fmt == AudioFormat::Mp3) {
        drmp3_config cfg{};
        drmp3_uint64 total_frames = 0;
        float* pcm = drmp3_open_memory_and_read_pcm_frames_f32(
            bytes.data(), bytes.size(), &cfg, &total_frames, nullptr);
        if (pcm != nullptr) {
            resample_to_stereo_44100(pcm, static_cast<std::size_t>(total_frames),
                                     static_cast<int>(cfg.channels), static_cast<int>(cfg.sampleRate), out.pcm_stereo);
            drmp3_free(pcm, nullptr);
            out.duration_seconds = static_cast<double>(out.pcm_stereo.size() / 2u) / static_cast<double>(kOutputSampleRate);
            out.loaded = true;
            return true;
        }
    }

    return false;
}

struct AudioBank {
    std::span<const AudioBlob> blobs;
    std::span<const std::uint8_t> file;

    std::span<const std::uint8_t> bytes(const AudioBlob& blob) const {
        if (blob.data.offset > file.size() || blob.data.size > file.size() - blob.data.offset) {
            return {};
        }
        return file.subspan(blob.data.offset, blob.data.size);
    }
};

AudioBank audio_bank(const GameData& data, std::int32_t group_id) {
    if (group_id == 0) {
        return {data.audio_blobs, data.file_bytes};
    }
    if (group_id > 0 && static_cast<std::size_t>(group_id) < data.audio_groups.size()) {
        const AudioGroup& group = data.audio_groups[static_cast<std::size_t>(group_id)];
        return {group.external_blobs, group.external_file_bytes};
    }
    return {};
}

} // namespace

Result<std::size_t> verify_embedded_audio(const GameData& data) {
    for (const SoundAsset& sound : data.sounds) {
        if (sound.audio_id >= 0 &&
            static_cast<std::size_t>(sound.audio_id) >= audio_bank(data, sound.group_id).blobs.size()) {
            return Error::make(ErrorCode::InvalidFormat, log_format(
                "SOND '%s' references missing AUDO[%d] in group %d",
                sound.name.c_str(), sound.audio_id, sound.group_id));
        }
    }

    std::size_t count = 0;
    const std::size_t groups = std::max<std::size_t>(1u, data.audio_groups.size());
    for (std::size_t g = 0; g < groups; ++g) {
        const AudioBank bank = audio_bank(data, static_cast<std::int32_t>(g));
        for (std::size_t i = 0; i < bank.blobs.size(); ++i) {
            const AudioBlob& blob = bank.blobs[i];
            if (blob.format == AudioFormat::Empty) continue; // External sound placeholder.
            DecodedSound sound;
            if (!decode_audio_blob(blob.format, bank.bytes(blob), sound) || sound.pcm_stereo.empty()) {
                return Error::make(ErrorCode::AudioError, log_format(
                    "Group %zu AUDO[%zu] (%s) decode failed", g, i, audio_format_name(blob.format)));
            }
            ++count;
        }
    }
    return count;
}

AudioEngine::~AudioEngine() {
    shutdown();
}

Status AudioEngine::init(const GameData& data, bool enable_device) {
    shutdown();
    data_ = &data;
    sounds_.resize(data.sounds.size());
    next_instance_handle_ = 100000;
    master_gain_ = 1.0f;

#if defined(GMS_HAS_SDL_AUDIO)
    if (enable_device) {
        SDL_AudioSpec spec{};
        spec.format = SDL_AUDIO_F32;
        spec.channels = 2;
        spec.freq = kOutputSampleRate;
        stream_ = SDL_OpenAudioDeviceStream(
            SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
            &spec,
            &AudioEngine::sdl_audio_callback,
            this);
        if (stream_ != nullptr) {
            SDL_ResumeAudioStreamDevice(stream_);
            device_active_ = true;
        } else {
            log_warn("audio", log_format("SDL audio unavailable (running silent): %s", SDL_GetError()));
        }
    }
#else
    (void)enable_device;
#endif

    return Status::ok_result();
}

void AudioEngine::shutdown() {
#if defined(GMS_HAS_SDL_AUDIO)
    if (stream_ != nullptr) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
#endif
    std::lock_guard<std::mutex> lock(mutex_);
    device_active_ = false;
    voices_.clear();
    sounds_.clear();
    data_ = nullptr;
}

const DecodedSound* AudioEngine::ensure_decoded(std::int32_t sound_index) {
    if (data_ == nullptr || sound_index < 0 ||
        static_cast<std::size_t>(sound_index) >= data_->sounds.size()) {
        return nullptr;
    }
    DecodedSound& slot = sounds_[static_cast<std::size_t>(sound_index)];
    if (slot.loaded) {
        return &slot;
    }

    const SoundAsset& sa = data_->sounds[static_cast<std::size_t>(sound_index)];
    if (sa.audio_id < 0) {
        slot.duration_seconds = std::max(0.0, static_cast<double>(sa.audio_length));
        slot.loaded = true;
        return &slot;
    }

    const AudioBank bank = audio_bank(*data_, sa.group_id);
    const auto id = static_cast<std::size_t>(sa.audio_id);
    if (id >= bank.blobs.size() || !decode_audio_blob(bank.blobs[id].format, bank.bytes(bank.blobs[id]), slot)) {
        slot.duration_seconds = std::max(0.0, static_cast<double>(sa.audio_length));
        slot.loaded = true;
    }
    return &slot;
}

std::int32_t AudioEngine::play_sound(
    std::int32_t sound_index,
    double,
    bool loop,
    float gain,
    float offset_sec,
    float pitch) {
    if (data_ == nullptr || sound_index < 0 ||
        static_cast<std::size_t>(sound_index) >= data_->sounds.size()) {
        return -1;
    }

    // Decode outside mixer lock to avoid stalling the audio callback
    const DecodedSound* ds = ensure_decoded(sound_index);
    const SoundAsset& sa = data_->sounds[static_cast<std::size_t>(sound_index)];

    std::lock_guard<std::mutex> lock(mutex_);
    ActiveVoice v{};
    v.instance_handle = next_instance_handle_++;
    v.sound_index = sound_index;
    v.sample_pos = std::max(0.0, static_cast<double>(offset_sec) * static_cast<double>(kOutputSampleRate));
    v.gain = (gain >= 0.0f) ? gain : sa.volume;
    v.target_gain = v.gain;
    v.pitch = (pitch > 0.0f) ? pitch : (sa.pitch > 0.0f ? sa.pitch : 1.0f);
    v.looping = loop;
    v.paused = false;
    v.active = (ds != nullptr && (!ds->pcm_stereo.empty() || ds->duration_seconds > 0.0));

    voices_.push_back(v);
    return v.instance_handle;
}

void AudioEngine::stop_sound(std::int32_t sound_or_instance) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (ActiveVoice& v : voices_) {
        if (v.instance_handle == sound_or_instance || v.sound_index == sound_or_instance) {
            v.active = false;
        }
    }
    std::erase_if(voices_, [](const ActiveVoice& v) { return !v.active; });
}

void AudioEngine::stop_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    voices_.clear();
}

bool AudioEngine::is_playing(std::int32_t sound_or_instance) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const ActiveVoice& v : voices_) {
        if (v.active && (v.instance_handle == sound_or_instance || v.sound_index == sound_or_instance)) {
            return true;
        }
    }
    return false;
}

void AudioEngine::set_sound_gain(std::int32_t sound_or_instance, float gain, double time_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const float clamped = std::max(0.0f, gain);
    for (ActiveVoice& v : voices_) {
        if (v.active && (v.instance_handle == sound_or_instance || v.sound_index == sound_or_instance)) {
            if (time_ms <= 0.0) {
                v.gain = clamped;
                v.target_gain = clamped;
                v.gain_fade_rate = 0.0f;
            } else {
                v.target_gain = clamped;
                v.gain_fade_rate = (clamped - v.gain) / static_cast<float>(time_ms / 1000.0);
            }
        }
    }
}

void AudioEngine::set_sound_pitch(std::int32_t sound_or_instance, float pitch) {
    std::lock_guard<std::mutex> lock(mutex_);
    const float p = std::clamp(pitch, 0.05f, 16.0f);
    for (ActiveVoice& v : voices_) {
        if (v.active && (v.instance_handle == sound_or_instance || v.sound_index == sound_or_instance)) {
            v.pitch = p;
        }
    }
}

void AudioEngine::pause_sound(std::int32_t sound_or_instance) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (ActiveVoice& v : voices_) {
        if (v.active && (v.instance_handle == sound_or_instance || v.sound_index == sound_or_instance)) {
            v.paused = true;
        }
    }
}

void AudioEngine::resume_sound(std::int32_t sound_or_instance) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (ActiveVoice& v : voices_) {
        if (v.active && (v.instance_handle == sound_or_instance || v.sound_index == sound_or_instance)) {
            v.paused = false;
        }
    }
}

void AudioEngine::set_master_gain(float gain) {
    std::lock_guard<std::mutex> lock(mutex_);
    master_gain_ = std::max(0.0f, gain);
}

float AudioEngine::get_master_gain() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return master_gain_;
}

void AudioEngine::update(double dt_seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (ActiveVoice& v : voices_) {
        if (!v.active || v.paused) continue;
        if (v.gain_fade_rate != 0.0f) {
            v.gain += v.gain_fade_rate * static_cast<float>(dt_seconds);
            if ((v.gain_fade_rate > 0.0f && v.gain >= v.target_gain) ||
                (v.gain_fade_rate < 0.0f && v.gain <= v.target_gain)) {
                v.gain = v.target_gain;
                v.gain_fade_rate = 0.0f;
            }
        }
        if (!device_active_) {
            // Advance playback timer in headless / silent mode
            if (v.sound_index >= 0 && static_cast<std::size_t>(v.sound_index) < sounds_.size()) {
                const DecodedSound& ds = sounds_[static_cast<std::size_t>(v.sound_index)];
                const double total_frames = !ds.pcm_stereo.empty()
                    ? static_cast<double>(ds.pcm_stereo.size() / 2u)
                    : (ds.duration_seconds * static_cast<double>(kOutputSampleRate));
                v.sample_pos += dt_seconds * static_cast<double>(kOutputSampleRate) * static_cast<double>(v.pitch);
                if (total_frames <= 0.0) {
                    v.active = false;
                } else if (v.sample_pos >= total_frames) {
                    if (v.looping) {
                        v.sample_pos = std::fmod(v.sample_pos, total_frames);
                    } else {
                        v.active = false;
                    }
                }
            }
        }
    }
    std::erase_if(voices_, [](const ActiveVoice& v) { return !v.active; });
}

void AudioEngine::mix_samples(float* out_stereo, int frame_count) {
    std::memset(out_stereo, 0, static_cast<std::size_t>(frame_count) * 2u * sizeof(float));

    std::lock_guard<std::mutex> lock(mutex_);
    const float master = master_gain_;
    for (ActiveVoice& v : voices_) {
        if (!v.active || v.paused) continue;
        if (v.sound_index < 0 || static_cast<std::size_t>(v.sound_index) >= sounds_.size()) {
            v.active = false;
            continue;
        }
        const DecodedSound& ds = sounds_[static_cast<std::size_t>(v.sound_index)];
        const std::size_t total_frames = ds.pcm_stereo.size() / 2u;
        if (total_frames == 0u) {
            v.active = false;
            continue;
        }

        const float g = v.gain * master;
        const double step = static_cast<double>(v.pitch);
        for (int i = 0; i < frame_count; ++i) {
            if (v.sample_pos >= static_cast<double>(total_frames)) {
                if (v.looping) {
                    v.sample_pos = std::fmod(v.sample_pos, static_cast<double>(total_frames));
                } else {
                    v.active = false;
                    break;
                }
            }
            const std::size_t idx0 = static_cast<std::size_t>(v.sample_pos);
            const std::size_t idx1 = (idx0 + 1u < total_frames) ? (idx0 + 1u) : (v.looping ? 0u : idx0);
            const float frac = static_cast<float>(v.sample_pos - static_cast<double>(idx0));
            const float l = ds.pcm_stereo[idx0 * 2u + 0u] + (ds.pcm_stereo[idx1 * 2u + 0u] - ds.pcm_stereo[idx0 * 2u + 0u]) * frac;
            const float r = ds.pcm_stereo[idx0 * 2u + 1u] + (ds.pcm_stereo[idx1 * 2u + 1u] - ds.pcm_stereo[idx0 * 2u + 1u]) * frac;
            out_stereo[i * 2 + 0] += l * g;
            out_stereo[i * 2 + 1] += r * g;
            v.sample_pos += step;
        }
    }

    for (int i = 0; i < frame_count * 2; ++i) {
        out_stereo[i] = std::clamp(out_stereo[i], -1.0f, 1.0f);
    }
    std::erase_if(voices_, [](const ActiveVoice& v) { return !v.active; });
}

#if defined(GMS_HAS_SDL_AUDIO)
void AudioEngine::sdl_audio_callback(void* userdata, SDL_AudioStream* stream, int additional_amount, int) {
    auto* self = static_cast<AudioEngine*>(userdata);
    if (self == nullptr || additional_amount <= 0) return;

    const int bytes_per_frame = 2 * static_cast<int>(sizeof(float));
    const int frames = (additional_amount + bytes_per_frame - 1) / bytes_per_frame;
    if (frames <= 0) return;

    self->mix_scratch_.resize(static_cast<std::size_t>(frames) * 2u);
    self->mix_samples(self->mix_scratch_.data(), frames);
    SDL_PutAudioStreamData(stream, self->mix_scratch_.data(), frames * bytes_per_frame);
}
#endif

} // namespace gms
