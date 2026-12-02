#include "audio/audio_engine.h"

#include "core/log.h"
#include "core/utf8.h"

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
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace gms {

using VorbisDecoder = std::unique_ptr<stb_vorbis, decltype(&stb_vorbis_close)>;

struct VorbisPlayback {
    explicit VorbisPlayback(VorbisDecoder decoder) : decoder(std::move(decoder)) {
        mono = stb_vorbis_get_info(this->decoder.get()).channels == 1;
    }

    bool sample(std::uint32_t frame, std::array<float, 2>& out) {
        // Keep the preceding sample for interpolation across block boundaries.
        if (first_frame > 0 && frame == first_frame - 1 && has_previous) {
            out = previous;
            return true;
        }
        if (frame < first_frame || frame - first_frame >= count) {
            const bool sequential = frame == first_frame + count;
            has_previous = sequential && count > 0;
            if (has_previous) previous = at(count - 1);
            if (!sequential && !stb_vorbis_seek(decoder.get(), frame)) return false;
            first_frame = frame;
            count = stb_vorbis_get_samples_float_interleaved(decoder.get(), 2, block.data(),
                                                              static_cast<int>(block.size()));
            if (count == 0) return false;
        }
        out = at(frame - first_frame);
        return true;
    }

private:
    std::array<float, 2> at(std::uint32_t i) const {
        return {block[i * 2], block[i * 2 + (mono ? 0 : 1)]};
    }

    VorbisDecoder decoder;
    std::array<float, 4096> block{};
    std::array<float, 2> previous{};
    std::uint32_t first_frame = 0;
    std::uint32_t count = 0;
    bool has_previous = false;
    bool mono = false;
};

void CloseVorbisPlayback::operator()(VorbisPlayback* playback) const noexcept {
    delete playback;
}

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

std::size_t ogg_page_size(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < 27 || std::memcmp(bytes.data(), "OggS", 4) != 0 || bytes[4] != 0) return 0;
    const std::size_t header = 27u + bytes[26];
    if (header > bytes.size()) return 0;
    std::size_t size = header;
    for (const auto segment : bytes.subspan(27, bytes[26])) size += segment;
    return size <= bytes.size() ? size : 0;
}

// stb_vorbis expects a single logical stream. Multiplexed Ogg files start
// with one beginning-of-stream page per track, before any track's data.
std::span<const std::uint8_t> vorbis_stream(std::span<const std::uint8_t> bytes,
                                           std::vector<std::uint8_t>& track) {
    constexpr std::uint8_t beginning = 2, end = 4;
    const std::size_t first = ogg_page_size(bytes);
    if (first == 0) return {};
    const auto next = bytes.subspan(first);
    if (next.size() < 27 || (next[5] & beginning) == 0) return bytes;

    std::span<const std::uint8_t> serial;
    while (!bytes.empty()) {
        const std::size_t size = ogg_page_size(bytes);
        if (size == 0) return {};
        const auto page = bytes.first(size);
        const auto packet = page.subspan(27u + page[26]);
        if (serial.empty() && (page[5] & beginning) != 0 && packet.size() >= 7 &&
            std::memcmp(packet.data(), "\x01vorbis", 7) == 0) {
            serial = page.subspan(14, 4);
        }
        if (!serial.empty() && std::memcmp(page.data() + 14, serial.data(), 4) == 0) {
            track.insert(track.end(), page.begin(), page.end());
            if ((page[5] & end) != 0) break;
        }
        bytes = bytes.subspan(size);
    }
    return track;
}

bool decode_audio_blob(AudioFormat fmt, std::span<const std::uint8_t> bytes, DecodedSound& out) {
    if (bytes.empty()) {
        return false;
    }

    if (fmt == AudioFormat::Unknown) {
        fmt = detect_audio_format(bytes);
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
        std::vector<std::uint8_t> track;
        const auto vorbis = vorbis_stream(bytes, track);
        if (vorbis.empty() || vorbis.size() > std::numeric_limits<int>::max()) return false;
        const int frames = stb_vorbis_decode_memory(
            vorbis.data(), static_cast<int>(vorbis.size()), &channels, &sample_rate, &pcm16);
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

    if (fmt == AudioFormat::Mp3 || fmt == AudioFormat::Unknown) {
        drmp3_config cfg{};
        drmp3_uint64 total_frames = 0;
        float* pcm = drmp3_open_memory_and_read_pcm_frames_f32(
            bytes.data(), bytes.size(), &cfg, &total_frames, nullptr);
        if (pcm != nullptr && total_frames > 0u) {
            resample_to_stereo_44100(pcm, static_cast<std::size_t>(total_frames),
                                     static_cast<int>(cfg.channels), static_cast<int>(cfg.sampleRate), out.pcm_stereo);
            drmp3_free(pcm, nullptr);
            out.duration_seconds = static_cast<double>(out.pcm_stereo.size() / 2u) / static_cast<double>(kOutputSampleRate);
            out.loaded = true;
            return true;
        }
        if (pcm != nullptr) {
            drmp3_free(pcm, nullptr);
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

bool references_audio_blob(const SoundAsset& sound) {
    // SOND kind 100 streams from the exported filename. Its audio_id can
    // still contain the index of the preceding embedded sound.
    return sound.flags != 100u && sound.audio_id >= 0;
}

VorbisDecoder open_vorbis(std::span<const std::uint8_t> bytes) {
    auto* decoder = bytes.empty() || bytes.size() > std::numeric_limits<int>::max() ? nullptr
        : stb_vorbis_open_memory(bytes.data(), static_cast<int>(bytes.size()), nullptr, nullptr);
    return VorbisDecoder(decoder, stb_vorbis_close);
}

bool prepare_vorbis_stream(std::vector<std::uint8_t> bytes, DecodedSound& out) {
    std::vector<std::uint8_t> track;
    auto decoder = open_vorbis(vorbis_stream(bytes, track));
    if (!decoder) return false;
    const auto frames = stb_vorbis_stream_length_in_samples(decoder.get());
    const auto rate = stb_vorbis_get_info(decoder.get()).sample_rate;
    if (frames == 0 || rate == 0) return false;
    out.stream_frames = frames;
    out.stream_rate = rate;
    out.duration_seconds = static_cast<double>(frames) / rate;
    out.vorbis_bytes = track.empty() ? std::move(bytes) : std::move(track);
    out.loaded = true;
    return true;
}

bool try_load_external_sound_file(const VirtualFileSystem& vfs, std::string_view rel_path, DecodedSound& out,
                                  bool stream_vorbis = false) {
    if (rel_path.empty()) return false;
    auto try_one = [&](std::string_view candidate) -> bool {
        if (candidate.empty()) return false;
        auto bytes = vfs.read_sandbox_file(candidate);
        if (!bytes) return false;
        if (stream_vorbis && detect_audio_format(bytes.value()) == AudioFormat::Ogg) {
            return prepare_vorbis_stream(std::move(bytes.value()), out);
        }
        return decode_audio_blob(AudioFormat::Unknown, bytes.value(), out);
    };
    if (try_one(rel_path)) return true;
    const std::string with_assets = "assets/" + std::string(rel_path);
    return try_one(with_assets);
}

bool try_load_companion_for_asset(const VirtualFileSystem& vfs, const SoundAsset& sa, DecodedSound& out) {
    std::vector<std::string> candidates;
    if (!sa.file_name.empty()) {
        candidates.push_back(sa.file_name);
        if (!sa.type_ext.empty() && ascii_to_lower(sa.file_name).find(ascii_to_lower(sa.type_ext)) == std::string::npos) {
            candidates.push_back(sa.file_name + sa.type_ext);
        }
        // Strip path prefix if the author exported an absolute path
        const std::size_t slash = sa.file_name.find_last_of("/\\");
        if (slash != std::string::npos && slash + 1u < sa.file_name.size()) {
            const std::string base = sa.file_name.substr(slash + 1u);
            candidates.push_back(base);
            if (!sa.type_ext.empty()) {
                candidates.push_back(base + sa.type_ext);
            }
        }
    }
    if (!sa.name.empty()) {
        if (!sa.type_ext.empty()) {
            candidates.push_back(sa.name + sa.type_ext);
        }
        candidates.push_back(sa.name + ".mp3");
        candidates.push_back(sa.name + ".ogg");
        candidates.push_back(sa.name + ".wav");
    }

    for (const std::string& cand : candidates) {
        if (try_load_external_sound_file(vfs, cand, out)) {
            return true;
        }
    }
    return false;
}

} // namespace

Result<std::size_t> verify_embedded_audio(const GameData& data) {
    for (const SoundAsset& sound : data.sounds) {
        if (references_audio_blob(sound) &&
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

Status AudioEngine::init(const GameData& data, bool enable_device, const VirtualFileSystem* vfs) {
    shutdown();
    data_ = &data;
    vfs_ = vfs;
    sounds_.resize(data.sounds.size());
    audio_groups_.clear();
    const std::size_t group_count = std::max<std::size_t>(1u, data.audio_groups.size());
    audio_groups_.resize(group_count);
    for (std::size_t g = 0; g < group_count; ++g) {
        AudioGroupRuntime& ag = audio_groups_[g];
        if (g < data.audio_groups.size()) {
            ag.name = data.audio_groups[g].name;
            ag.loaded = (g == 0u);
        } else {
            ag.name = "audiogroup_default";
            ag.loaded = true;
        }
        ag.gain = 1.0f;
        ag.target_gain = 1.0f;
        ag.gain_fade_rate = 0.0f;
    }

    for (std::size_t i = 0; i < data.sounds.size(); ++i) {
        const SoundAsset& sa = data.sounds[i];
        DecodedSound& ds = sounds_[i];
        ds.valid_slot = true;
        ds.name = sa.name;
        ds.base_gain = sa.volume;
        ds.base_pitch = (sa.pitch > 0.0f) ? sa.pitch : 1.0f;
        ds.kind = (sa.flags & 0x01u) ? 0u : 1u;
        ds.group_id = (sa.group_id >= 0 && static_cast<std::size_t>(sa.group_id) < audio_groups_.size())
            ? sa.group_id : 0;
        audio_groups_[static_cast<std::size_t>(ds.group_id)].sound_ids.push_back(static_cast<std::int32_t>(i));
    }
    play_queues_.clear();
    sync_groups_.clear();
    emitters_.clear();
    listener_ = AudioListenerState{};
    default_listener_mask_ = 1u;
    falloff_model_ = AudioFalloffModel::InverseDistanceClamped;
    next_instance_handle_ = 100000;
    music_voice_handle_ = -1;
    master_gain_ = 1.0f;
    legacy_global_volume_ = 1.0f;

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
    audio_groups_.clear();
    play_queues_.clear();
    sync_groups_.clear();
    emitters_.clear();
    data_ = nullptr;
    vfs_ = nullptr;
    music_voice_handle_ = -1;
}

DecodedSound* AudioEngine::ensure_decoded(std::int32_t sound_index) {
    if (sound_index < 0 || static_cast<std::size_t>(sound_index) >= sounds_.size()) {
        return nullptr;
    }
    DecodedSound& slot = sounds_[static_cast<std::size_t>(sound_index)];
    if (!slot.valid_slot) {
        return nullptr;
    }
    if (slot.loaded) {
        return &slot;
    }

    // Dynamic stream or replaced external sound
    if (!slot.external_path.empty()) {
        if (vfs_ != nullptr) {
            (void)try_load_external_sound_file(*vfs_, slot.external_path, slot);
        }
        slot.loaded = true;
        return &slot;
    }

    if (data_ == nullptr || static_cast<std::size_t>(sound_index) >= data_->sounds.size()) {
        slot.loaded = true;
        return &slot;
    }

    const SoundAsset& sa = data_->sounds[static_cast<std::size_t>(sound_index)];
    bool decoded_ok = false;
    if (references_audio_blob(sa)) {
        const AudioBank bank = audio_bank(*data_, sa.group_id);
        const auto id = static_cast<std::size_t>(sa.audio_id);
        if (id < bank.blobs.size() && bank.blobs[id].format != AudioFormat::Empty) {
            decoded_ok = decode_audio_blob(bank.blobs[id].format, bank.bytes(bank.blobs[id]), slot);
        }
    }
    if (!decoded_ok && vfs_ != nullptr) {
        decoded_ok = try_load_companion_for_asset(*vfs_, sa, slot);
        if (decoded_ok) {
            log_debug("audio", log_format("Loaded external companion audio for SOND[%d] '%s'", sound_index, sa.name.c_str()));
        }
    }
    if (!decoded_ok) {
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
    float pitch,
    bool is_legacy) {
    if (!sound_is_playable(sound_index)) return -1;
    const DecodedSound* ds = ensure_decoded(sound_index);
    if (ds == nullptr) {
        return -1;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    ActiveVoice v{};
    if (device_active_ && !ds->vorbis_bytes.empty()) {
        auto decoder = open_vorbis(ds->vorbis_bytes);
        if (!decoder) return -1;
        v.stream.reset(new VorbisPlayback(std::move(decoder)));
    }
    v.instance_handle = next_instance_handle_++;
    v.sound_index = sound_index;
    const double start = offset_sec == -1.0f ? ds->track_position : std::max(0.0f, offset_sec);
    v.sample_pos = start * kOutputSampleRate;
    v.gain = (gain >= 0.0f) ? gain : ds->base_gain;
    v.target_gain = v.gain;
    v.pitch = (pitch > 0.0f) ? pitch : (ds->base_pitch > 0.0f ? ds->base_pitch : 1.0f);
    v.looping = loop;
    v.paused = false;
    v.is_legacy = is_legacy;
    v.active = (!ds->pcm_stereo.empty() || ds->duration_seconds > 0.0);

    voices_.push_back(std::move(v));
    return voices_.back().instance_handle;
}

std::int32_t AudioEngine::play_sound_at(
    std::int32_t sound_index,
    float x, float y, float z,
    float falloff_ref, float falloff_max, float falloff_factor,
    bool loop, double priority,
    float gain, float offset_sec, float pitch) {
    const std::int32_t handle = play_sound(sound_index, priority, loop, gain, offset_sec, pitch, false);
    if (handle < 0) return -1;
    std::lock_guard<std::mutex> lock(mutex_);
    for (ActiveVoice& v : voices_) {
        if (v.instance_handle == handle) {
            v.positional = true;
            v.pos_x = x;
            v.pos_y = y;
            v.pos_z = z;
            v.falloff_ref = std::max(0.001f, falloff_ref);
            v.falloff_max = std::max(v.falloff_ref, falloff_max);
            v.falloff_factor = std::max(0.0f, falloff_factor);
            break;
        }
    }
    return handle;
}

std::int32_t AudioEngine::play_sound_on(
    std::int32_t emitter_id,
    std::int32_t sound_index,
    bool loop, double priority,
    float gain, float offset_sec, float pitch) {
    float egain = gain;
    float epitch = pitch;
    bool valid_em = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(emitter_id)].alive) {
            const AudioEmitterState& em = emitters_[static_cast<std::size_t>(emitter_id)];
            valid_em = true;
            if (egain < 0.0f) egain = em.gain;
            if (epitch <= 0.0f) epitch = em.pitch;
        }
    }
    const std::int32_t handle = play_sound(sound_index, priority, loop, egain, offset_sec, epitch, false);
    if (handle < 0) return -1;
    if (valid_em) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (ActiveVoice& v : voices_) {
            if (v.instance_handle == handle) {
                v.emitter_id = emitter_id;
                v.positional = true;
                break;
            }
        }
    }
    return handle;
}

void AudioEngine::stop_sound(std::int32_t sound_or_instance) {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_sound_locked(sound_or_instance);
}

void AudioEngine::stop_sound_locked(std::int32_t sound_or_instance) {
    for (ActiveVoice& v : voices_) {
        if (v.instance_handle == sound_or_instance || v.sound_index == sound_or_instance) {
            v.active = false;
            if (v.instance_handle == music_voice_handle_) {
                music_voice_handle_ = -1;
            }
        }
    }
    std::erase_if(voices_, [](const ActiveVoice& v) { return !v.active; });
}

void AudioEngine::stop_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    voices_.clear();
    music_voice_handle_ = -1;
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

bool AudioEngine::is_paused(std::int32_t sound_or_instance) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const ActiveVoice& v : voices_) {
        if (v.active && (v.instance_handle == sound_or_instance || v.sound_index == sound_or_instance)) {
            return v.paused;
        }
    }
    return false;
}

void AudioEngine::set_sound_gain(std::int32_t sound_or_instance, float gain, double time_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const float clamped = std::max(0.0f, gain);
    if (sound_or_instance >= 0 && static_cast<std::size_t>(sound_or_instance) < sounds_.size()) {
        sounds_[static_cast<std::size_t>(sound_or_instance)].base_gain = clamped;
    }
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

float AudioEngine::get_sound_gain(std::int32_t sound_or_instance) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const ActiveVoice& v : voices_) {
        if (v.active && v.instance_handle == sound_or_instance) {
            return v.gain;
        }
    }
    if (sound_or_instance >= 0 && static_cast<std::size_t>(sound_or_instance) < sounds_.size()) {
        return sounds_[static_cast<std::size_t>(sound_or_instance)].base_gain;
    }
    return 1.0f;
}

void AudioEngine::set_sound_pitch(std::int32_t sound_or_instance, float pitch) {
    std::lock_guard<std::mutex> lock(mutex_);
    const float p = std::clamp(pitch, 0.05f, 16.0f);
    if (sound_or_instance >= 0 && static_cast<std::size_t>(sound_or_instance) < sounds_.size()) {
        sounds_[static_cast<std::size_t>(sound_or_instance)].base_pitch = p;
    }
    for (ActiveVoice& v : voices_) {
        if (v.active && (v.instance_handle == sound_or_instance || v.sound_index == sound_or_instance)) {
            v.pitch = p;
        }
    }
}

float AudioEngine::get_sound_pitch(std::int32_t sound_or_instance) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const ActiveVoice& v : voices_) {
        if (v.active && v.instance_handle == sound_or_instance) {
            return v.pitch;
        }
    }
    if (sound_or_instance >= 0 && static_cast<std::size_t>(sound_or_instance) < sounds_.size()) {
        return sounds_[static_cast<std::size_t>(sound_or_instance)].base_pitch;
    }
    return 1.0f;
}

double AudioEngine::get_sound_length(std::int32_t sound_or_instance) {
    std::int32_t sid = sound_or_instance;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const ActiveVoice& v : voices_) {
            if (v.active && v.instance_handle == sound_or_instance) {
                sid = v.sound_index;
                break;
            }
        }
    }
    const DecodedSound* ds = ensure_decoded(sid);
    return (ds != nullptr) ? ds->duration_seconds : 0.0;
}

double AudioEngine::get_track_position(std::int32_t sound_or_instance) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sound_or_instance >= 0 && static_cast<std::size_t>(sound_or_instance) < sounds_.size()) {
        return sounds_[static_cast<std::size_t>(sound_or_instance)].track_position;
    }
    for (const ActiveVoice& v : voices_) {
        if (v.active && v.instance_handle == sound_or_instance) {
            return v.sample_pos / static_cast<double>(kOutputSampleRate);
        }
    }
    return 0.0;
}

void AudioEngine::set_track_position(std::int32_t sound_or_instance, double seconds) {
    const double position = std::max(0.0, seconds);
    if (DecodedSound* ds = ensure_decoded(sound_or_instance)) {
        if (position < ds->duration_seconds) {
            ds->track_position = position;
        }
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (ActiveVoice& v : voices_) {
        if (v.active && v.instance_handle == sound_or_instance) {
            v.sample_pos = position * kOutputSampleRate;
            return;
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

void AudioEngine::pause_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (ActiveVoice& v : voices_) {
        v.paused = true;
    }
}

void AudioEngine::resume_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (ActiveVoice& v : voices_) {
        v.paused = false;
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

void AudioEngine::set_legacy_global_volume(float vol) {
    std::lock_guard<std::mutex> lock(mutex_);
    legacy_global_volume_ = std::clamp(vol, 0.0f, 1.0f);
}

float AudioEngine::get_legacy_global_volume() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return legacy_global_volume_;
}

void AudioEngine::play_music(std::int32_t sound_index, bool loop) {
    stop_music();
    const std::int32_t h = play_sound(sound_index, 0.0, loop);
    if (h >= 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        music_voice_handle_ = h;
        for (ActiveVoice& v : voices_) {
            if (v.instance_handle == h) {
                v.is_music = true;
                break;
            }
        }
    }
}

void AudioEngine::stop_music() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (music_voice_handle_ >= 0) {
        for (ActiveVoice& v : voices_) {
            if (v.instance_handle == music_voice_handle_ || v.is_music) {
                v.active = false;
            }
        }
        std::erase_if(voices_, [](const ActiveVoice& v) { return !v.active; });
        music_voice_handle_ = -1;
    }
}

void AudioEngine::pause_music() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (ActiveVoice& v : voices_) {
        if (v.instance_handle == music_voice_handle_ || v.is_music) {
            v.paused = true;
        }
    }
}

void AudioEngine::resume_music() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (ActiveVoice& v : voices_) {
        if (v.instance_handle == music_voice_handle_ || v.is_music) {
            v.paused = false;
        }
    }
}

bool AudioEngine::is_music_playing() const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const ActiveVoice& v : voices_) {
        if (v.active && !v.paused && (v.instance_handle == music_voice_handle_ || v.is_music)) {
            return true;
        }
    }
    return false;
}

void AudioEngine::set_music_gain(float gain, double time_ms) {
    if (music_voice_handle_ >= 0) {
        set_sound_gain(music_voice_handle_, gain, time_ms);
    }
}

bool AudioEngine::sound_exists(std::int32_t sound_index) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sound_index >= 0 &&
           static_cast<std::size_t>(sound_index) < sounds_.size() &&
           sounds_[static_cast<std::size_t>(sound_index)].valid_slot;
}

std::string AudioEngine::sound_get_name(std::int32_t sound_index) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sound_index >= 0 && static_cast<std::size_t>(sound_index) < sounds_.size() &&
        sounds_[static_cast<std::size_t>(sound_index)].valid_slot) {
        return sounds_[static_cast<std::size_t>(sound_index)].name;
    }
    return "";
}

std::int32_t AudioEngine::sound_get_kind(std::int32_t sound_index) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sound_index >= 0 && static_cast<std::size_t>(sound_index) < sounds_.size() &&
        sounds_[static_cast<std::size_t>(sound_index)].valid_slot) {
        return static_cast<std::int32_t>(sounds_[static_cast<std::size_t>(sound_index)].kind);
    }
    return -1;
}

std::int32_t AudioEngine::create_stream(std::string_view filename) {
    DecodedSound ds{};
    if (vfs_ == nullptr || !try_load_external_sound_file(*vfs_, filename, ds, true)) {
        return -1;
    }
    ds.name = std::string(filename);
    ds.kind = 1u;

    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t i = data_->sounds.size(); i < sounds_.size(); ++i) {
        if (!sounds_[i].valid_slot) {
            sounds_[i] = std::move(ds);
            return static_cast<std::int32_t>(i);
        }
    }
    const std::int32_t id = static_cast<std::int32_t>(sounds_.size());
    sounds_.push_back(std::move(ds));
    return id;
}

bool AudioEngine::destroy_stream(std::int32_t sound_index) {
    if (sound_index < 0 || data_ == nullptr || static_cast<std::size_t>(sound_index) < data_->sounds.size()) {
        return false;
    }
    return delete_sound(sound_index);
}

bool AudioEngine::delete_sound(std::int32_t sound_index) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sound_index < 0 || static_cast<std::size_t>(sound_index) >= sounds_.size()) {
        return false;
    }
    DecodedSound& ds = sounds_[static_cast<std::size_t>(sound_index)];
    if (!ds.valid_slot) {
        return false;
    }
    stop_sound_locked(sound_index);
    ds = DecodedSound{};
    ds.valid_slot = false;
    return true;
}

bool AudioEngine::replace_sound(std::int32_t sound_index, std::string_view filename, std::uint32_t kind) {
    stop_sound(sound_index);
    DecodedSound replacement{};
    replacement.valid_slot = true;
    replacement.name = std::string(filename);
    replacement.external_path = std::string(filename);
    replacement.kind = kind;
    if (vfs_ != nullptr) {
        (void)try_load_external_sound_file(*vfs_, filename, replacement);
    }
    replacement.loaded = true;

    std::lock_guard<std::mutex> lock(mutex_);
    if (sound_index < 0 || static_cast<std::size_t>(sound_index) >= sounds_.size()) {
        return false;
    }
    sounds_[static_cast<std::size_t>(sound_index)] = std::move(replacement);
    return true;
}

void AudioEngine::set_falloff_model(AudioFalloffModel model) {
    std::lock_guard<std::mutex> lock(mutex_);
    falloff_model_ = model;
}

void AudioEngine::set_listener_position(float x, float y, float z) {
    std::lock_guard<std::mutex> lock(mutex_);
    listener_.x = x;
    listener_.y = y;
    listener_.z = z;
}

void AudioEngine::set_listener_velocity(float vx, float vy, float vz) {
    std::lock_guard<std::mutex> lock(mutex_);
    listener_.vx = vx;
    listener_.vy = vy;
    listener_.vz = vz;
}

void AudioEngine::set_listener_orientation(float lx, float ly, float lz, float ux, float uy, float uz) {
    std::lock_guard<std::mutex> lock(mutex_);
    listener_.look_x = lx;
    listener_.look_y = ly;
    listener_.look_z = lz;
    listener_.up_x = ux;
    listener_.up_y = uy;
    listener_.up_z = uz;
}

std::int32_t AudioEngine::emitter_create() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t i = 0; i < emitters_.size(); ++i) {
        if (!emitters_[i].alive) {
            emitters_[i] = AudioEmitterState{};
            emitters_[i].alive = true;
            return static_cast<std::int32_t>(i);
        }
    }
    AudioEmitterState em{};
    em.alive = true;
    emitters_.push_back(em);
    return static_cast<std::int32_t>(emitters_.size() - 1u);
}

void AudioEngine::emitter_free(std::int32_t emitter_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size()) {
        emitters_[static_cast<std::size_t>(emitter_id)].alive = false;
    }
    for (ActiveVoice& v : voices_) {
        if (v.emitter_id == emitter_id) {
            v.emitter_id = -1;
        }
    }
}

bool AudioEngine::emitter_exists(std::int32_t emitter_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return emitter_id >= 0 &&
           static_cast<std::size_t>(emitter_id) < emitters_.size() &&
           emitters_[static_cast<std::size_t>(emitter_id)].alive;
}

void AudioEngine::emitter_position(std::int32_t emitter_id, float x, float y, float z) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
        emitters_[static_cast<std::size_t>(emitter_id)].alive) {
        AudioEmitterState& em = emitters_[static_cast<std::size_t>(emitter_id)];
        em.x = x;
        em.y = y;
        em.z = z;
    }
}

void AudioEngine::emitter_velocity(std::int32_t emitter_id, float vx, float vy, float vz) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
        emitters_[static_cast<std::size_t>(emitter_id)].alive) {
        AudioEmitterState& em = emitters_[static_cast<std::size_t>(emitter_id)];
        em.vx = vx;
        em.vy = vy;
        em.vz = vz;
    }
}

void AudioEngine::emitter_falloff(std::int32_t emitter_id, float ref, float max_dist, float factor) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
        emitters_[static_cast<std::size_t>(emitter_id)].alive) {
        AudioEmitterState& em = emitters_[static_cast<std::size_t>(emitter_id)];
        em.falloff_ref = std::max(0.001f, ref);
        em.falloff_max = std::max(em.falloff_ref, max_dist);
        em.falloff_factor = std::max(0.0f, factor);
    }
}

void AudioEngine::emitter_gain(std::int32_t emitter_id, float gain) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
        emitters_[static_cast<std::size_t>(emitter_id)].alive) {
        emitters_[static_cast<std::size_t>(emitter_id)].gain = std::max(0.0f, gain);
    }
}

void AudioEngine::emitter_pitch(std::int32_t emitter_id, float pitch) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
        emitters_[static_cast<std::size_t>(emitter_id)].alive) {
        emitters_[static_cast<std::size_t>(emitter_id)].pitch = std::clamp(pitch, 0.05f, 16.0f);
    }
}

float AudioEngine::emitter_get_gain(std::int32_t emitter_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(emitter_id)].alive)
        ? emitters_[static_cast<std::size_t>(emitter_id)].gain : 0.0f;
}

float AudioEngine::emitter_get_pitch(std::int32_t emitter_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(emitter_id)].alive)
        ? emitters_[static_cast<std::size_t>(emitter_id)].pitch : 1.0f;
}

float AudioEngine::emitter_get_x(std::int32_t emitter_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(emitter_id)].alive)
        ? emitters_[static_cast<std::size_t>(emitter_id)].x : 0.0f;
}

float AudioEngine::emitter_get_y(std::int32_t emitter_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(emitter_id)].alive)
        ? emitters_[static_cast<std::size_t>(emitter_id)].y : 0.0f;
}

float AudioEngine::emitter_get_z(std::int32_t emitter_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(emitter_id)].alive)
        ? emitters_[static_cast<std::size_t>(emitter_id)].z : 0.0f;
}

float AudioEngine::emitter_get_vx(std::int32_t emitter_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(emitter_id)].alive)
        ? emitters_[static_cast<std::size_t>(emitter_id)].vx : 0.0f;
}

float AudioEngine::emitter_get_vy(std::int32_t emitter_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(emitter_id)].alive)
        ? emitters_[static_cast<std::size_t>(emitter_id)].vy : 0.0f;
}

float AudioEngine::emitter_get_vz(std::int32_t emitter_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(emitter_id)].alive)
        ? emitters_[static_cast<std::size_t>(emitter_id)].vz : 0.0f;
}

void AudioEngine::emitter_set_listener_mask(std::int32_t emitter_id, std::uint32_t mask) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
        emitters_[static_cast<std::size_t>(emitter_id)].alive) {
        emitters_[static_cast<std::size_t>(emitter_id)].listener_mask = mask;
    }
}

std::uint32_t AudioEngine::emitter_get_listener_mask(std::int32_t emitter_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (emitter_id >= 0 && static_cast<std::size_t>(emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(emitter_id)].alive)
        ? emitters_[static_cast<std::size_t>(emitter_id)].listener_mask : default_listener_mask_;
}

void AudioEngine::sound_set_listener_mask(std::int32_t sound_or_instance, std::uint32_t mask) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sound_or_instance >= 0 && static_cast<std::size_t>(sound_or_instance) < sounds_.size()) {
        sounds_[static_cast<std::size_t>(sound_or_instance)].listener_mask = mask;
    }
}

std::uint32_t AudioEngine::sound_get_listener_mask(std::int32_t sound_or_instance) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sound_or_instance >= 0 && static_cast<std::size_t>(sound_or_instance) < sounds_.size()) {
        return sounds_[static_cast<std::size_t>(sound_or_instance)].listener_mask;
    }
    return default_listener_mask_;
}

void AudioEngine::set_default_listener_mask(std::uint32_t mask) {
    std::lock_guard<std::mutex> lock(mutex_);
    default_listener_mask_ = mask;
}

std::uint32_t AudioEngine::get_default_listener_mask() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return default_listener_mask_;
}

AudioListenerState AudioEngine::get_listener_state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return listener_;
}

bool AudioEngine::sound_is_playable(std::int32_t sound_index) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sound_index < 0 || static_cast<std::size_t>(sound_index) >= sounds_.size()) return false;
    const DecodedSound& ds = sounds_[static_cast<std::size_t>(sound_index)];
    if (!ds.valid_slot) return false;
    if (ds.group_id >= 0 && static_cast<std::size_t>(ds.group_id) < audio_groups_.size()) {
        return audio_groups_[static_cast<std::size_t>(ds.group_id)].loaded;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Audio Groups (AGRP / audiogroup*.dat)
// ---------------------------------------------------------------------------

bool AudioEngine::audio_group_load(std::int32_t group_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= audio_groups_.size()) return false;
    auto& group = audio_groups_[static_cast<std::size_t>(group_id)];
    if (group.loaded || group.sound_ids.empty()) return false;
    group.loaded = true;
    return true;
}

bool AudioEngine::audio_group_unload(std::int32_t group_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id <= 0 || static_cast<std::size_t>(group_id) >= audio_groups_.size()) return false;
    AudioGroupRuntime& ag = audio_groups_[static_cast<std::size_t>(group_id)];
    for (std::int32_t sid : ag.sound_ids) {
        stop_sound_locked(sid);
        if (sid >= 0 && static_cast<std::size_t>(sid) < sounds_.size()) {
            sounds_[static_cast<std::size_t>(sid)].pcm_stereo.clear();
            sounds_[static_cast<std::size_t>(sid)].loaded = false;
        }
    }
    ag.loaded = false;
    return true;
}

bool AudioEngine::audio_group_is_loaded(std::int32_t group_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= audio_groups_.size()) return false;
    return audio_groups_[static_cast<std::size_t>(group_id)].loaded;
}

int AudioEngine::audio_group_load_progress(std::int32_t group_id) const {
    return audio_group_is_loaded(group_id) ? 100 : 0;
}

std::string AudioEngine::audio_group_name(std::int32_t group_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= audio_groups_.size()) return {};
    return audio_groups_[static_cast<std::size_t>(group_id)].name;
}

void AudioEngine::audio_group_set_gain(std::int32_t group_id, float gain, double time_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= audio_groups_.size()) return;
    AudioGroupRuntime& ag = audio_groups_[static_cast<std::size_t>(group_id)];
    const float clamped = std::max(0.0f, gain);
    if (time_ms <= 0.0) {
        ag.gain = clamped;
        ag.target_gain = clamped;
        ag.gain_fade_rate = 0.0f;
    } else {
        ag.target_gain = clamped;
        ag.gain_fade_rate = (clamped - ag.gain) / static_cast<float>(time_ms / 1000.0);
    }
}

float AudioEngine::audio_group_get_gain(std::int32_t group_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= audio_groups_.size()) return 1.0f;
    return audio_groups_[static_cast<std::size_t>(group_id)].gain;
}

void AudioEngine::audio_group_stop_all(std::int32_t group_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= audio_groups_.size()) return;
    for (std::int32_t sid : audio_groups_[static_cast<std::size_t>(group_id)].sound_ids) {
        stop_sound_locked(sid);
    }
}

std::vector<std::int32_t> AudioEngine::audio_group_get_assets(std::int32_t group_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= audio_groups_.size()) return {};
    return audio_groups_[static_cast<std::size_t>(group_id)].sound_ids;
}

// ---------------------------------------------------------------------------
// Audio Buffers & Play Queues
// ---------------------------------------------------------------------------

namespace {

bool decode_raw_pcm_buffer(
    const std::uint8_t* bytes, std::size_t byte_len, int format, int sample_rate, int gm_channels,
    std::vector<float>& out_stereo) {
    if (bytes == nullptr || byte_len == 0u || sample_rate <= 0) return false;
    const int ch = (gm_channels == 1) ? 2 : 1; // audio_mono=0, audio_stereo=1, audio_3d=2
    std::vector<float> raw;
    if (format == 1) { // buffer_u8
        const std::size_t samples = byte_len;
        raw.resize(samples);
        for (std::size_t i = 0; i < samples; ++i) {
            raw[i] = (static_cast<float>(bytes[i]) - 128.0f) / 128.0f;
        }
    } else if (format == 4) { // buffer_s16
        const std::size_t samples = byte_len / 2u;
        raw.resize(samples);
        for (std::size_t i = 0; i < samples; ++i) {
            std::int16_t s = 0;
            std::memcpy(&s, bytes + i * 2u, 2u);
            raw[i] = static_cast<float>(s) / 32768.0f;
        }
    } else if (format == 8) { // buffer_f32
        const std::size_t samples = byte_len / 4u;
        raw.resize(samples);
        std::memcpy(raw.data(), bytes, samples * 4u);
    } else {
        return false;
    }
    const std::size_t frames = raw.size() / static_cast<std::size_t>(ch);
    if (frames == 0u) return false;
    resample_to_stereo_44100(raw.data(), frames, ch, sample_rate, out_stereo);
    return !out_stereo.empty();
}

} // namespace

std::int32_t AudioEngine::create_buffer_sound(
    const std::uint8_t* bytes, std::size_t byte_len, int format, int sample_rate, int channels) {
    DecodedSound ds{};
    ds.valid_slot = true;
    ds.loaded = true;
    ds.is_buffer_sound = true;
    ds.name = "buffer_sound";
    if (decode_raw_pcm_buffer(bytes, byte_len, format, sample_rate, channels, ds.pcm_stereo)) {
        ds.duration_seconds = static_cast<double>(ds.pcm_stereo.size() / 2u) / static_cast<double>(kOutputSampleRate);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t base = data_ ? data_->sounds.size() : 0u;
    for (std::size_t i = base; i < sounds_.size(); ++i) {
        if (!sounds_[i].valid_slot) {
            sounds_[i] = std::move(ds);
            return static_cast<std::int32_t>(i);
        }
    }
    const std::int32_t id = static_cast<std::int32_t>(sounds_.size());
    sounds_.push_back(std::move(ds));
    return id;
}

void AudioEngine::free_buffer_sound(std::int32_t sound_index) {
    (void)delete_sound(sound_index);
}

std::int32_t AudioEngine::create_play_queue(int format, int sample_rate, int channels) {
    DecodedSound ds{};
    ds.valid_slot = true;
    ds.loaded = true;
    ds.is_play_queue = true;
    ds.name = "audio_play_queue";

    std::lock_guard<std::mutex> lock(mutex_);
    const std::int32_t sid = static_cast<std::int32_t>(sounds_.size());
    sounds_.push_back(std::move(ds));

    AudioPlayQueueState pq{};
    pq.alive = true;
    pq.sound_index = sid;
    pq.format = format;
    pq.sample_rate = sample_rate > 0 ? sample_rate : kOutputSampleRate;
    pq.channels = channels;
    play_queues_.push_back(pq);
    // In GameMaker, the play queue ID can be passed directly to audio_play_sound(queue_id, ...).
    return sid;
}

void AudioEngine::free_play_queue(std::int32_t queue_id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (AudioPlayQueueState& pq : play_queues_) {
            if (pq.alive && pq.sound_index == queue_id) {
                pq.alive = false;
                break;
            }
        }
    }
    (void)delete_sound(queue_id);
}

bool AudioEngine::queue_sound(std::int32_t queue_id, const std::uint8_t* bytes, std::size_t byte_len) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const AudioPlayQueueState& pq : play_queues_) {
        if (pq.alive && pq.sound_index == queue_id &&
            queue_id >= 0 && static_cast<std::size_t>(queue_id) < sounds_.size()) {
            std::vector<float> chunk;
            if (!decode_raw_pcm_buffer(bytes, byte_len, pq.format, pq.sample_rate, pq.channels, chunk)) {
                return false;
            }
            DecodedSound& ds = sounds_[static_cast<std::size_t>(queue_id)];
            ds.pcm_stereo.insert(ds.pcm_stereo.end(), chunk.begin(), chunk.end());
            ds.duration_seconds = static_cast<double>(ds.pcm_stereo.size() / 2u) / static_cast<double>(kOutputSampleRate);
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Audio Sync Groups
// ---------------------------------------------------------------------------

std::int32_t AudioEngine::create_sync_group(bool loop) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t i = 0; i < sync_groups_.size(); ++i) {
        if (!sync_groups_[i].alive) {
            sync_groups_[i] = AudioSyncGroupState{};
            sync_groups_[i].alive = true;
            sync_groups_[i].looping = loop;
            return static_cast<std::int32_t>(i);
        }
    }
    AudioSyncGroupState sg{};
    sg.alive = true;
    sg.looping = loop;
    sync_groups_.push_back(std::move(sg));
    return static_cast<std::int32_t>(sync_groups_.size() - 1u);
}

void AudioEngine::destroy_sync_group(std::int32_t group_id) {
    stop_sync_group(group_id);
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id >= 0 && static_cast<std::size_t>(group_id) < sync_groups_.size()) {
        sync_groups_[static_cast<std::size_t>(group_id)].alive = false;
        sync_groups_[static_cast<std::size_t>(group_id)].sound_ids.clear();
        sync_groups_[static_cast<std::size_t>(group_id)].voice_handles.clear();
    }
}

std::int32_t AudioEngine::play_in_sync_group(std::int32_t group_id, std::int32_t sound_index) {
    if (ensure_decoded(sound_index) == nullptr) return -1;
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= sync_groups_.size() ||
        !sync_groups_[static_cast<std::size_t>(group_id)].alive) {
        return -1;
    }
    AudioSyncGroupState& sg = sync_groups_[static_cast<std::size_t>(group_id)];
    sg.sound_ids.push_back(sound_index);
    return static_cast<std::int32_t>(sg.sound_ids.size() - 1u);
}

void AudioEngine::start_sync_group(std::int32_t group_id) {
    std::vector<std::int32_t> sids;
    bool looping = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (group_id < 0 || static_cast<std::size_t>(group_id) >= sync_groups_.size() ||
            !sync_groups_[static_cast<std::size_t>(group_id)].alive) return;
        AudioSyncGroupState& sg = sync_groups_[static_cast<std::size_t>(group_id)];
        for (std::int32_t vh : sg.voice_handles) stop_sound_locked(vh);
        sg.voice_handles.clear();
        sids = sg.sound_ids;
        looping = sg.looping;
    }
    std::vector<std::int32_t> handles;
    handles.reserve(sids.size());
    for (std::int32_t sid : sids) {
        const std::int32_t vh = play_sound(sid, 0.0, looping);
        if (vh >= 0) handles.push_back(vh);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id >= 0 && static_cast<std::size_t>(group_id) < sync_groups_.size()) {
        sync_groups_[static_cast<std::size_t>(group_id)].voice_handles = std::move(handles);
        sync_groups_[static_cast<std::size_t>(group_id)].playing = true;
        sync_groups_[static_cast<std::size_t>(group_id)].paused = false;
    }
}

void AudioEngine::stop_sync_group(std::int32_t group_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= sync_groups_.size() ||
        !sync_groups_[static_cast<std::size_t>(group_id)].alive) return;
    AudioSyncGroupState& sg = sync_groups_[static_cast<std::size_t>(group_id)];
    for (std::int32_t vh : sg.voice_handles) stop_sound_locked(vh);
    sg.voice_handles.clear();
    sg.playing = false;
    sg.paused = false;
}

void AudioEngine::pause_sync_group(std::int32_t group_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= sync_groups_.size() ||
        !sync_groups_[static_cast<std::size_t>(group_id)].alive) return;
    AudioSyncGroupState& sg = sync_groups_[static_cast<std::size_t>(group_id)];
    for (std::int32_t vh : sg.voice_handles) {
        for (ActiveVoice& v : voices_) {
            if (v.instance_handle == vh) v.paused = true;
        }
    }
    sg.paused = true;
}

void AudioEngine::resume_sync_group(std::int32_t group_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= sync_groups_.size() ||
        !sync_groups_[static_cast<std::size_t>(group_id)].alive) return;
    AudioSyncGroupState& sg = sync_groups_[static_cast<std::size_t>(group_id)];
    for (std::int32_t vh : sg.voice_handles) {
        for (ActiveVoice& v : voices_) {
            if (v.instance_handle == vh) v.paused = false;
        }
    }
    sg.paused = false;
}

double AudioEngine::sync_group_get_track_pos(std::int32_t group_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= sync_groups_.size() ||
        !sync_groups_[static_cast<std::size_t>(group_id)].alive) return 0.0;
    const AudioSyncGroupState& sg = sync_groups_[static_cast<std::size_t>(group_id)];
    for (std::int32_t vh : sg.voice_handles) {
        for (const ActiveVoice& v : voices_) {
            if (v.active && v.instance_handle == vh) {
                return v.sample_pos / static_cast<double>(kOutputSampleRate);
            }
        }
    }
    return 0.0;
}

bool AudioEngine::sync_group_is_playing(std::int32_t group_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= sync_groups_.size() ||
        !sync_groups_[static_cast<std::size_t>(group_id)].alive) return false;
    const AudioSyncGroupState& sg = sync_groups_[static_cast<std::size_t>(group_id)];
    for (std::int32_t vh : sg.voice_handles) {
        for (const ActiveVoice& v : voices_) {
            if (v.active && !v.paused && v.instance_handle == vh) return true;
        }
    }
    return false;
}

bool AudioEngine::sync_group_is_paused(std::int32_t group_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (group_id < 0 || static_cast<std::size_t>(group_id) >= sync_groups_.size() ||
        !sync_groups_[static_cast<std::size_t>(group_id)].alive) return false;
    return sync_groups_[static_cast<std::size_t>(group_id)].paused;
}

void AudioEngine::compute_spatial_gains(const ActiveVoice& v, float& out_left, float& out_right) const noexcept {
    out_left = 1.0f;
    out_right = 1.0f;
    if (!v.positional) return;

    float px = v.pos_x;
    float py = v.pos_y;
    float pz = v.pos_z;
    float ref = v.falloff_ref;
    float max_d = v.falloff_max;
    float factor = v.falloff_factor;
    float em_gain = 1.0f;
    if (v.emitter_id >= 0 && static_cast<std::size_t>(v.emitter_id) < emitters_.size() &&
        emitters_[static_cast<std::size_t>(v.emitter_id)].alive) {
        const AudioEmitterState& em = emitters_[static_cast<std::size_t>(v.emitter_id)];
        px = em.x;
        py = em.y;
        pz = em.z;
        ref = em.falloff_ref;
        max_d = em.falloff_max;
        factor = em.falloff_factor;
        em_gain = em.gain;
    }

    const float dx = px - listener_.x;
    const float dy = py - listener_.y;
    const float dz = pz - listener_.z;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

    float atten = 1.0f;
    switch (falloff_model_) {
        case AudioFalloffModel::None:
            atten = 1.0f;
            break;
        case AudioFalloffModel::InverseDistance:
        case AudioFalloffModel::InverseDistanceClamped: {
            const float d = (falloff_model_ == AudioFalloffModel::InverseDistanceClamped)
                ? std::clamp(dist, ref, max_d) : std::max(dist, ref);
            const float denom = ref + factor * (d - ref);
            atten = (denom > 1e-4f) ? (ref / denom) : 1.0f;
            break;
        }
        case AudioFalloffModel::LinearDistance:
        case AudioFalloffModel::LinearDistanceClamped: {
            const float d = (falloff_model_ == AudioFalloffModel::LinearDistanceClamped)
                ? std::clamp(dist, ref, max_d) : std::min(dist, max_d);
            const float span = std::max(1e-4f, max_d - ref);
            atten = 1.0f - factor * std::max(0.0f, d - ref) / span;
            break;
        }
        case AudioFalloffModel::ExponentDistance:
        case AudioFalloffModel::ExponentDistanceClamped: {
            const float d = (falloff_model_ == AudioFalloffModel::ExponentDistanceClamped)
                ? std::clamp(dist, ref, max_d) : std::max(dist, ref);
            atten = std::pow(std::max(1e-4f, d / std::max(1e-4f, ref)), -factor);
            break;
        }
    }
    atten = std::clamp(atten, 0.0f, 1.0f) * em_gain;

    // Simple stereo pan based on listener right vector (cross(up, look))
    float rx = listener_.up_y * listener_.look_z - listener_.up_z * listener_.look_y;
    float ry = listener_.up_z * listener_.look_x - listener_.up_x * listener_.look_z;
    float rz = listener_.up_x * listener_.look_y - listener_.up_y * listener_.look_x;
    const float rlen = std::sqrt(rx * rx + ry * ry + rz * rz);
    float pan = 0.0f;
    if (rlen > 1e-4f && dist > 1e-4f) {
        rx /= rlen;
        ry /= rlen;
        rz /= rlen;
        pan = std::clamp((dx * rx + dy * ry + dz * rz) / dist, -1.0f, 1.0f);
    }
    out_left = atten * std::min(1.0f, 1.0f - pan * 0.5f);
    out_right = atten * std::min(1.0f, 1.0f + pan * 0.5f);
}

void AudioEngine::update(double dt_seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (AudioGroupRuntime& ag : audio_groups_) {
        if (ag.gain_fade_rate != 0.0f) {
            ag.gain += ag.gain_fade_rate * static_cast<float>(dt_seconds);
            if ((ag.gain_fade_rate > 0.0f && ag.gain >= ag.target_gain) ||
                (ag.gain_fade_rate < 0.0f && ag.gain <= ag.target_gain)) {
                ag.gain = ag.target_gain;
                ag.gain_fade_rate = 0.0f;
            }
        }
    }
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
        const std::size_t total_frames = v.stream ? ds.stream_frames : ds.pcm_stereo.size() / 2u;
        if (total_frames == 0u) {
            v.active = false;
            continue;
        }

        float sl = 1.0f, sr = 1.0f;
        compute_spatial_gains(v, sl, sr);
        float group_gain = 1.0f;
        if (ds.group_id >= 0 && static_cast<std::size_t>(ds.group_id) < audio_groups_.size()) {
            group_gain = audio_groups_[static_cast<std::size_t>(ds.group_id)].gain;
        }
        const float g_base = v.gain * group_gain * master * (v.is_legacy ? legacy_global_volume_ : 1.0f);
        const float gl = g_base * sl;
        const float gr = g_base * sr;
        float pitch = v.pitch;
        if (v.emitter_id >= 0 && static_cast<std::size_t>(v.emitter_id) < emitters_.size() &&
            emitters_[static_cast<std::size_t>(v.emitter_id)].alive) {
            pitch = emitters_[static_cast<std::size_t>(v.emitter_id)].pitch;
        }
        const double rate_ratio = v.stream ? static_cast<double>(ds.stream_rate) / kOutputSampleRate : 1.0;
        const double output_frames = static_cast<double>(total_frames) / rate_ratio;
        for (int i = 0; i < frame_count; ++i) {
            if (v.sample_pos >= output_frames) {
                if (v.looping) {
                    v.sample_pos = std::fmod(v.sample_pos, output_frames);
                } else {
                    v.active = false;
                    break;
                }
            }
            const double source_pos = v.sample_pos * rate_ratio;
            const std::size_t idx0 = std::min(static_cast<std::size_t>(source_pos), total_frames - 1u);
            const std::size_t idx1 = (idx0 + 1u < total_frames) ? (idx0 + 1u) : (v.looping ? 0u : idx0);
            const float frac = static_cast<float>(source_pos - static_cast<double>(idx0));
            std::array<float, 2> a, b;
            if (v.stream) {
                if (!v.stream->sample(static_cast<std::uint32_t>(idx0), a) ||
                    !v.stream->sample(static_cast<std::uint32_t>(idx1), b)) {
                    v.active = false;
                    break;
                }
            } else {
                a = {ds.pcm_stereo[idx0 * 2u], ds.pcm_stereo[idx0 * 2u + 1u]};
                b = {ds.pcm_stereo[idx1 * 2u], ds.pcm_stereo[idx1 * 2u + 1u]};
            }
            const float l = a[0] + (b[0] - a[0]) * frac;
            const float r = a[1] + (b[1] - a[1]) * frac;
            out_stereo[i * 2 + 0] += l * gl;
            out_stereo[i * 2 + 1] += r * gr;
            v.sample_pos += pitch;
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
