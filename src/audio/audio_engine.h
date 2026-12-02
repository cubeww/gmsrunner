#pragma once

#include "core/result.h"
#include "platform/vfs.h"
#include "wad/game_data.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

struct SDL_AudioStream;

namespace gms {

struct DecodedSound {
    std::vector<float> pcm_stereo; // Interleaved float32 stereo @ 44100 Hz
    std::vector<std::uint8_t> vorbis_bytes; // Compressed backing shared by playback cursors.
    std::uint32_t stream_frames = 0;
    std::uint32_t stream_rate = 0;
    double duration_seconds = 0.0;
    double track_position = 0.0; // Default start offset for new voices, in seconds.
    bool loaded = false;
    bool valid_slot = true;
    std::string name;
    std::string external_path;
    float base_gain = 1.0f;
    float base_pitch = 1.0f;
    std::uint32_t kind = 0; // 0=normal, 1=background/music, 2=3D, 3=multimedia
    std::int32_t group_id = 0;
    std::uint32_t listener_mask = 1u;
    bool is_buffer_sound = false;
    bool is_play_queue = false;
};

struct AudioGroupRuntime {
    std::string name;
    bool loaded = false;
    float gain = 1.0f;
    float target_gain = 1.0f;
    float gain_fade_rate = 0.0f;
    std::vector<std::int32_t> sound_ids;
};

struct AudioPlayQueueState {
    bool alive = false;
    std::int32_t sound_index = -1;
    int format = 4; // buffer_s16
    int sample_rate = 44100;
    int channels = 1;
};

struct AudioSyncGroupState {
    bool alive = false;
    bool looping = false;
    bool playing = false;
    bool paused = false;
    std::vector<std::int32_t> sound_ids;
    std::vector<std::int32_t> voice_handles;
};

// Decode every embedded audio resource and check the SOND references without opening a device.
[[nodiscard]] Result<std::size_t> verify_embedded_audio(const GameData& data);

enum class AudioFalloffModel : std::int32_t {
    None = 0,
    InverseDistance = 1,
    InverseDistanceClamped = 2,
    LinearDistance = 3,
    LinearDistanceClamped = 4,
    ExponentDistance = 5,
    ExponentDistanceClamped = 6,
};

struct AudioListenerState {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float vz = 0.0f;
    float look_x = 0.0f;
    float look_y = 0.0f;
    float look_z = 1.0f;
    float up_x = 0.0f;
    float up_y = 1.0f;
    float up_z = 0.0f;
};

struct AudioEmitterState {
    bool alive = false;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float vz = 0.0f;
    float falloff_ref = 100.0f;
    float falloff_max = 300.0f;
    float falloff_factor = 1.0f;
    float gain = 1.0f;
    float pitch = 1.0f;
    std::uint32_t listener_mask = 1u;
};

struct VorbisPlayback;
struct CloseVorbisPlayback {
    void operator()(VorbisPlayback* playback) const noexcept;
};

struct ActiveVoice {
    std::unique_ptr<VorbisPlayback, CloseVorbisPlayback> stream;
    std::int32_t instance_handle = 0;
    std::int32_t sound_index = -1;
    std::int32_t emitter_id = -1;
    double sample_pos = 0.0;       // Frame index in stereo frames
    float gain = 1.0f;
    float target_gain = 1.0f;
    float gain_fade_rate = 0.0f;   // Gain delta per second
    float pitch = 1.0f;
    bool looping = false;
    bool paused = false;
    bool active = true;
    bool is_legacy = false;
    bool is_music = false;
    bool positional = false;
    float pos_x = 0.0f;
    float pos_y = 0.0f;
    float pos_z = 0.0f;
    float falloff_ref = 100.0f;
    float falloff_max = 300.0f;
    float falloff_factor = 1.0f;
};

// Cross-platform SDL3 software audio mixer (WAV/OGG/MP3) with silent headless fallback,
// external companion audio loading, legacy sound_* facade, and 3D emitters/listeners.
class AudioEngine {
public:
    AudioEngine() = default;
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // If enable_device is false (headless mode), tracks playback timers without opening an audio device.
    Status init(const GameData& data, bool enable_device = true, const VirtualFileSystem* vfs = nullptr);
    void shutdown();

    // Advance silent/headless voice timers or fade envelopes (called once per frame).
    void update(double dt_seconds);

    // Core sound & voice playback
    std::int32_t play_sound(
        std::int32_t sound_index,
        double priority,
        bool loop,
        float gain = -1.0f,
        float offset_sec = -1.0f,
        float pitch = -1.0f,
        bool is_legacy = false);
    std::int32_t play_sound_at(
        std::int32_t sound_index,
        float x, float y, float z,
        float falloff_ref, float falloff_max, float falloff_factor,
        bool loop, double priority,
        float gain = -1.0f, float offset_sec = -1.0f, float pitch = -1.0f);
    std::int32_t play_sound_on(
        std::int32_t emitter_id,
        std::int32_t sound_index,
        bool loop, double priority,
        float gain = -1.0f, float offset_sec = -1.0f, float pitch = -1.0f);

    void stop_sound(std::int32_t sound_or_instance);
    void stop_all();
    bool is_playing(std::int32_t sound_or_instance) const;
    bool is_paused(std::int32_t sound_or_instance) const;
    void set_sound_gain(std::int32_t sound_or_instance, float gain, double time_ms);
    float get_sound_gain(std::int32_t sound_or_instance) const;
    void set_sound_pitch(std::int32_t sound_or_instance, float pitch);
    float get_sound_pitch(std::int32_t sound_or_instance) const;
    double get_sound_length(std::int32_t sound_or_instance);
    double get_track_position(std::int32_t sound_or_instance) const;
    void set_track_position(std::int32_t sound_or_instance, double seconds);
    void pause_sound(std::int32_t sound_or_instance);
    void resume_sound(std::int32_t sound_or_instance);
    void pause_all();
    void resume_all();
    void set_master_gain(float gain);
    float get_master_gain() const;
    void set_legacy_global_volume(float vol);
    float get_legacy_global_volume() const;

    // Legacy GMS 1.x music channel (audio_play_music / audio_stop_music / etc.)
    void play_music(std::int32_t sound_index, bool loop);
    void stop_music();
    void pause_music();
    void resume_music();
    bool is_music_playing() const;
    void set_music_gain(float gain, double time_ms);

    // Sound asset queries & dynamic streams / sound_add
    bool sound_exists(std::int32_t sound_index) const;
    std::string sound_get_name(std::int32_t sound_index) const;
    std::int32_t sound_get_kind(std::int32_t sound_index) const;
    std::int32_t create_stream(std::string_view filename);
    bool destroy_stream(std::int32_t sound_index);
    bool delete_sound(std::int32_t sound_index);
    bool replace_sound(std::int32_t sound_index, std::string_view filename, std::uint32_t kind);

    // 3D Audio Listener & Emitters
    void set_falloff_model(AudioFalloffModel model);
    void set_listener_position(float x, float y, float z);
    void set_listener_velocity(float vx, float vy, float vz);
    void set_listener_orientation(float lx, float ly, float lz, float ux, float uy, float uz);

    std::int32_t emitter_create();
    void emitter_free(std::int32_t emitter_id);
    bool emitter_exists(std::int32_t emitter_id) const;
    void emitter_position(std::int32_t emitter_id, float x, float y, float z);
    void emitter_velocity(std::int32_t emitter_id, float vx, float vy, float vz);
    void emitter_falloff(std::int32_t emitter_id, float ref, float max_dist, float factor);
    void emitter_gain(std::int32_t emitter_id, float gain);
    void emitter_pitch(std::int32_t emitter_id, float pitch);
    float emitter_get_gain(std::int32_t emitter_id) const;
    float emitter_get_pitch(std::int32_t emitter_id) const;
    float emitter_get_x(std::int32_t emitter_id) const;
    float emitter_get_y(std::int32_t emitter_id) const;
    float emitter_get_z(std::int32_t emitter_id) const;
    float emitter_get_vx(std::int32_t emitter_id) const;
    float emitter_get_vy(std::int32_t emitter_id) const;
    float emitter_get_vz(std::int32_t emitter_id) const;
    void emitter_set_listener_mask(std::int32_t emitter_id, std::uint32_t mask);
    std::uint32_t emitter_get_listener_mask(std::int32_t emitter_id) const;

    void sound_set_listener_mask(std::int32_t sound_or_instance, std::uint32_t mask);
    std::uint32_t sound_get_listener_mask(std::int32_t sound_or_instance) const;
    void set_default_listener_mask(std::uint32_t mask);
    std::uint32_t get_default_listener_mask() const;
    AudioListenerState get_listener_state() const;
    bool sound_is_playable(std::int32_t sound_index) const;

    // Audio Groups (AGRP / audiogroup*.dat)
    bool audio_group_load(std::int32_t group_id);
    bool audio_group_unload(std::int32_t group_id);
    bool audio_group_is_loaded(std::int32_t group_id) const;
    int audio_group_load_progress(std::int32_t group_id) const;
    std::string audio_group_name(std::int32_t group_id) const;
    void audio_group_set_gain(std::int32_t group_id, float gain, double time_ms);
    float audio_group_get_gain(std::int32_t group_id) const;
    void audio_group_stop_all(std::int32_t group_id);
    std::vector<std::int32_t> audio_group_get_assets(std::int32_t group_id) const;

    // Audio Buffers & Play Queues
    std::int32_t create_buffer_sound(const std::uint8_t* bytes, std::size_t byte_len, int format, int sample_rate, int channels);
    void free_buffer_sound(std::int32_t sound_index);
    std::int32_t create_play_queue(int format, int sample_rate, int channels);
    void free_play_queue(std::int32_t queue_id);
    bool queue_sound(std::int32_t queue_id, const std::uint8_t* bytes, std::size_t byte_len);

    // Audio Sync Groups
    std::int32_t create_sync_group(bool loop);
    void destroy_sync_group(std::int32_t group_id);
    std::int32_t play_in_sync_group(std::int32_t group_id, std::int32_t sound_index);
    void start_sync_group(std::int32_t group_id);
    void stop_sync_group(std::int32_t group_id);
    void pause_sync_group(std::int32_t group_id);
    void resume_sync_group(std::int32_t group_id);
    double sync_group_get_track_pos(std::int32_t group_id) const;
    bool sync_group_is_playing(std::int32_t group_id) const;
    bool sync_group_is_paused(std::int32_t group_id) const;

private:
    DecodedSound* ensure_decoded(std::int32_t sound_index);
    void stop_sound_locked(std::int32_t sound_or_instance);
    void compute_spatial_gains(const ActiveVoice& v, float& out_left, float& out_right) const noexcept;
    void mix_samples(float* out_stereo, int frame_count);

    static void sdl_audio_callback(void* userdata, SDL_AudioStream* stream, int additional_amount, int total_amount);
    SDL_AudioStream* stream_ = nullptr;

    const GameData* data_ = nullptr;
    const VirtualFileSystem* vfs_ = nullptr;
    std::vector<DecodedSound> sounds_;
    std::vector<AudioGroupRuntime> audio_groups_;
    std::vector<AudioPlayQueueState> play_queues_;
    std::vector<AudioSyncGroupState> sync_groups_;
    std::vector<ActiveVoice> voices_;
    std::vector<AudioEmitterState> emitters_;
    AudioListenerState listener_{};
    std::uint32_t default_listener_mask_ = 1u;
    AudioFalloffModel falloff_model_ = AudioFalloffModel::InverseDistanceClamped;
    std::vector<float> mix_scratch_;
    mutable std::mutex mutex_;
    std::int32_t next_instance_handle_ = 100000;
    std::int32_t music_voice_handle_ = -1;
    float master_gain_ = 1.0f;
    float legacy_global_volume_ = 1.0f;
    bool device_active_ = false;
};

} // namespace gms
