#pragma once

#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <mutex>
#include <cstdint>

#include <aaudio/AAudio.h>

#include "audio_ring_buffer.h"

namespace alw {

struct StreamFormat {
    uint8_t sampleFormat{3}; // PA_SAMPLE_S16LE
    uint8_t channels{2};
    uint32_t sampleRate{48000};
};

/**
 * Native low-latency audio bridge server for PulseAudio and PipeWire clients.
 * Listens on a UNIX domain socket (default: $XDG_RUNTIME_DIR/pulse/native)
 * and streams audio into Android AAudio low-latency sink (48000Hz stereo PCM16).
 *
 * Audio path: PulseAudio protocol thread -> SPSC ring -> AAudio data callback
 * (real-time thread) -> AAudio. The protocol thread never blocks in AAudio
 * writes, so a slow AAudio callback cannot stall PulseAudio packet processing;
 * the ring + explicit flow control (REQUEST credits) absorb jitter without
 * dropping frames.
 */
class AudioBridgeServer {
public:
    AudioBridgeServer();
    ~AudioBridgeServer();

    bool start(const std::string& socketPath, int sampleRate = 48000, int channels = 2);
    void stop();

    bool isRunning() const { return m_running.load(); }
    bool isNullSink() const { return m_isNullSink.load(); }
    int getSampleRate() const { return m_sampleRate; }
    int getChannels() const { return m_channels; }
    float getLatencyMs() const;
    int32_t getUnderrunCount() const;
    int64_t getStarvedFrames() const;
    void setVolume(float volume);
    float getVolume() const { return m_volume.load(); }

private:
    static constexpr int32_t kOutputSampleRate = 48000;
    static constexpr int32_t kOutputChannels = 2;
    static constexpr int32_t kRingCapacityFrames = 2048;      // ~42.7 ms
    static constexpr int32_t kCallbackFrames = 256;            // ~5.3 ms
    static constexpr int32_t kBufferCapacityFrames = 2048;     // ~42.7 ms
    static constexpr int32_t kMaxRequestFrames = 2048;

    static aaudio_data_callback_result_t AAudioDataCallback(AAudioStream* stream, void* userData,
                                                            void* audioData, int32_t numFrames);
    static void AAudioErrorCallback(AAudioStream* stream, void* userData, aaudio_result_t error);
    aaudio_data_callback_result_t onAudioCallback(void* audioData, int32_t numFrames);
    void onAudioError(AAudioStream* stream, aaudio_result_t error);

    bool openAAudioStream();
    void closeAAudioStream();
    void restartStreamIfFailed();
    void sendPlaybackRequest(int clientFd, uint32_t channel, size_t frames);
    void pushPcm(const int16_t* pcm, size_t frames);

    void serverLoop();
    void handleClientData(int clientFd, std::vector<uint8_t>& buffer);
    bool handleAudioPacket(int clientFd, std::vector<uint8_t>& buffer, uint32_t& length,
                           uint32_t channel, const StreamFormat& inputFormat);
    void sendPulseReply(int clientFd, uint32_t reqTag, const std::vector<uint8_t>& payload);

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_isNullSink{false};
    std::string m_socketPath;
    int m_sampleRate{48000};
    int m_channels{2};
    std::atomic<float> m_volume{1.0f};

    int m_serverFd{-1};
    int m_stopPipe[2]{-1, -1};
    std::thread m_serverThread;
    std::mutex m_mutex;

    AAudioStream* m_stream{nullptr};

    // Lock-free handoff from the protocol thread to the AAudio callback thread.
    AudioRingBuffer outputRing_{kRingCapacityFrames};
    std::atomic<int64_t> m_framesRead{0};              // frames accepted from clients
    std::atomic<int64_t> m_framesHandedToAaudio{0};     // frames written into AAudio
    std::atomic<int64_t> m_starvedFrames{0};            // callback padding frames
    std::atomic<int32_t> m_lastError{AAUDIO_OK};
    std::atomic<int32_t> m_restartAttempts{0};
    std::atomic<int64_t> m_lastStatsElapsedMs{0};
};

AudioBridgeServer* getAudioServer();

} // namespace alw
