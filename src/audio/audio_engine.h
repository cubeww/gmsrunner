#pragma once

#include "core/result.h"
#include "wad/game_data.h"

#include <cstdint>
#include <mutex>
#include <vector>

struct SDL_AudioStream;

namespace gms {

struct DecodedSound {
    std::vector<float> pcm_stereo; // Interleaved float32 stereo @ 44100 Hz
    double duration_seconds = 0.0;
    bool loaded = false;
};

// Decode every embedded audio resource and check the SOND references without opening a device.
[[nodiscard]] Result<std::size_t> verify_embedded_audio(const GameData& data);

struct ActiveVoice {
    std::int32_t instance_handle = 0;
    std::int32_t sound_index = -1;
    double sample_pos = 0.0;       // Frame index in stereo frames
    float gain = 1.0f;
    float target_gain = 1.0f;
    float gain_fade_rate = 0.0f;   // Gain delta per second
    float pitch = 1.0f;
    bool looping = false;
    bool paused = false;
    bool active = true;
};

// Cross-platform SDL3 software audio mixer (WAV/OGG/MP3) with silent headless fallback.
class AudioEngine {
public:
    AudioEngine() = default;
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // If enable_device is false (headless mode), tracks playback timers without opening an audio device.
    Status init(const GameData& data, bool enable_device = true);
    void shutdown();

    // Advance silent/headless voice timers or fade envelopes (called once per frame).
    void update(double dt_seconds);

    // GML audio_* / sound_* API
    std::int32_t play_sound(std::int32_t sound_index, double priority, bool loop, float gain = -1.0f, float offset_sec = 0.0f, float pitch = -1.0f);
    void stop_sound(std::int32_t sound_or_instance);
    void stop_all();
    bool is_playing(std::int32_t sound_or_instance) const;
    void set_sound_gain(std::int32_t sound_or_instance, float gain, double time_ms);
    void set_sound_pitch(std::int32_t sound_or_instance, float pitch);
    void pause_sound(std::int32_t sound_or_instance);
    void resume_sound(std::int32_t sound_or_instance);
    void set_master_gain(float gain);
    float get_master_gain() const;

private:
    const DecodedSound* ensure_decoded(std::int32_t sound_index);
    void mix_samples(float* out_stereo, int frame_count);

    static void sdl_audio_callback(void* userdata, SDL_AudioStream* stream, int additional_amount, int total_amount);
    SDL_AudioStream* stream_ = nullptr;

    const GameData* data_ = nullptr;
    std::vector<DecodedSound> sounds_;
    std::vector<ActiveVoice> voices_;
    std::vector<float> mix_scratch_;
    mutable std::mutex mutex_;
    std::int32_t next_instance_handle_ = 100000;
    float master_gain_ = 1.0f;
    bool device_active_ = false;
};

} // namespace gms
