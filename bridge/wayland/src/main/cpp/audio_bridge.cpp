#include "audio_bridge.h"
#include "audio_ring_buffer.h"

#include <jni.h>
#include <android/log.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <chrono>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <map>
#include <vector>

#define TAG "ALW::AudioBridgeNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

namespace alw {

namespace {

// PulseAudio Native Protocol Constants (protocol v35)
constexpr uint32_t PA_PACKET_HEADER_SIZE = 20;
constexpr uint32_t PA_CHANNEL_CONTROL = 0xFFFFFFFFu;
constexpr uint32_t PA_PROTOCOL_VERSION = 35u;
constexpr uint32_t PA_INVALID_INDEX = 0xFFFFFFFFu;

// pa_command enum
constexpr uint32_t PA_COMMAND_ERROR = 0;
constexpr uint32_t PA_COMMAND_REPLY = 2;
constexpr uint32_t PA_COMMAND_CREATE_PLAYBACK_STREAM = 3;
constexpr uint32_t PA_COMMAND_DELETE_PLAYBACK_STREAM = 4;
constexpr uint32_t PA_COMMAND_EXIT = 7;
constexpr uint32_t PA_COMMAND_AUTH = 8;
constexpr uint32_t PA_COMMAND_SET_CLIENT_NAME = 9;
constexpr uint32_t PA_COMMAND_LOOKUP_SINK = 10;
constexpr uint32_t PA_COMMAND_LOOKUP_SOURCE = 11;
constexpr uint32_t PA_COMMAND_DRAIN_PLAYBACK_STREAM = 12;
constexpr uint32_t PA_COMMAND_STAT = 13;
constexpr uint32_t PA_COMMAND_GET_PLAYBACK_LATENCY = 14;
constexpr uint32_t PA_COMMAND_GET_SERVER_INFO = 20;
constexpr uint32_t PA_COMMAND_GET_SINK_INFO = 21;
constexpr uint32_t PA_COMMAND_GET_SINK_INFO_LIST = 22;
constexpr uint32_t PA_COMMAND_GET_SOURCE_INFO = 23;
constexpr uint32_t PA_COMMAND_GET_SOURCE_INFO_LIST = 24;
constexpr uint32_t PA_COMMAND_GET_MODULE_INFO_LIST = 26;
constexpr uint32_t PA_COMMAND_GET_CLIENT_INFO_LIST = 28;
constexpr uint32_t PA_COMMAND_GET_SINK_INPUT_INFO_LIST = 30;
constexpr uint32_t PA_COMMAND_GET_SOURCE_OUTPUT_INFO_LIST = 32;
constexpr uint32_t PA_COMMAND_GET_SAMPLE_INFO_LIST = 34;
constexpr uint32_t PA_COMMAND_SUBSCRIBE = 35;
constexpr uint32_t PA_COMMAND_SET_SINK_VOLUME = 36;
constexpr uint32_t PA_COMMAND_SET_SINK_INPUT_VOLUME = 37;
constexpr uint32_t PA_COMMAND_SET_SINK_MUTE = 39;
constexpr uint32_t PA_COMMAND_CORK_PLAYBACK_STREAM = 41;
constexpr uint32_t PA_COMMAND_FLUSH_PLAYBACK_STREAM = 42;
constexpr uint32_t PA_COMMAND_TRIGGER_PLAYBACK_STREAM = 43;
constexpr uint32_t PA_COMMAND_SET_PLAYBACK_STREAM_NAME = 46;
constexpr uint32_t PA_COMMAND_PREBUF_PLAYBACK_STREAM = 60;
constexpr uint32_t PA_COMMAND_REQUEST = 61;

// pa_tagstruct wire tags
constexpr uint8_t PA_TAG_STRING = 't';
constexpr uint8_t PA_TAG_STRING_NULL = 'N';
constexpr uint8_t PA_TAG_U32 = 'L';
constexpr uint8_t PA_TAG_U8 = 'B';
constexpr uint8_t PA_TAG_U64 = 'R';
constexpr uint8_t PA_TAG_S64 = 'r';
constexpr uint8_t PA_TAG_SAMPLE_SPEC = 'a';
constexpr uint8_t PA_TAG_BOOLEAN_TRUE = '1';
constexpr uint8_t PA_TAG_BOOLEAN_FALSE = '0';
constexpr uint8_t PA_TAG_TIMEVAL = 'T';
constexpr uint8_t PA_TAG_USEC = 'U';
constexpr uint8_t PA_TAG_CHANNEL_MAP = 'm';
constexpr uint8_t PA_TAG_CVOLUME = 'v';
constexpr uint8_t PA_TAG_PROPLIST = 'P';
constexpr uint8_t PA_TAG_VOLUME = 'V';
constexpr uint8_t PA_TAG_FORMAT_INFO = 'f';

constexpr uint8_t PA_SAMPLE_U8 = 0;
constexpr uint8_t PA_SAMPLE_S16LE = 3;
constexpr uint8_t PA_SAMPLE_FLOAT32LE = 5;
constexpr uint8_t PA_SAMPLE_S32LE = 7;
constexpr uint8_t PA_ENCODING_PCM = 1;

class PaTagStructReader {
public:
    PaTagStructReader(const uint8_t* data, size_t len) : m_data(data), m_len(len) {}

    bool readU32(uint32_t& out) {
        if (m_off + 5 > m_len || m_data[m_off] != PA_TAG_U32) return false;
        uint32_t v = 0;
        std::memcpy(&v, m_data + m_off + 1, 4);
        out = ntohl(v);
        m_off += 5;
        return true;
    }

    bool readU8(uint8_t& out) {
        if (m_off + 2 > m_len || m_data[m_off] != PA_TAG_U8) return false;
        out = m_data[m_off + 1];
        m_off += 2;
        return true;
    }

    bool readBoolean(bool& out) {
        if (m_off >= m_len) return false;
        if (m_data[m_off] == PA_TAG_BOOLEAN_TRUE) { out = true; m_off++; return true; }
        if (m_data[m_off] == PA_TAG_BOOLEAN_FALSE) { out = false; m_off++; return true; }
        return false;
    }

    bool readString(std::string& out, bool& isNull) {
        if (m_off >= m_len) return false;
        if (m_data[m_off] == PA_TAG_STRING_NULL) {
            isNull = true;
            out.clear();
            m_off++;
            return true;
        }
        if (m_data[m_off] != PA_TAG_STRING) return false;
        m_off++;
        size_t start = m_off;
        while (m_off < m_len && m_data[m_off] != '\0') m_off++;
        if (m_off >= m_len) return false;
        out.assign(reinterpret_cast<const char*>(m_data + start), m_off - start);
        m_off++; // skip NUL
        isNull = false;
        return true;
    }

    bool readSampleSpec(uint8_t& format, uint8_t& channels, uint32_t& rate) {
        if (m_off + 7 > m_len || m_data[m_off] != PA_TAG_SAMPLE_SPEC) return false;
        format = m_data[m_off + 1];
        channels = m_data[m_off + 2];
        uint32_t netRate = 0;
        std::memcpy(&netRate, m_data + m_off + 3, 4);
        rate = ntohl(netRate);
        m_off += 7;
        return true;
    }

    bool skipChannelMap() {
        if (m_off + 2 > m_len || m_data[m_off] != PA_TAG_CHANNEL_MAP) return false;
        uint8_t ch = m_data[m_off + 1];
        if (m_off + 2 + ch > m_len) return false;
        m_off += 2 + ch;
        return true;
    }

    bool readTimeval(uint32_t& sec, uint32_t& usec) {
        if (m_off + 9 > m_len || m_data[m_off] != PA_TAG_TIMEVAL) return false;
        uint32_t ns = 0, nu = 0;
        std::memcpy(&ns, m_data + m_off + 1, 4);
        std::memcpy(&nu, m_data + m_off + 5, 4);
        sec = ntohl(ns);
        usec = ntohl(nu);
        m_off += 9;
        return true;
    }

private:
    const uint8_t* m_data;
    size_t m_len;
    size_t m_off{0};
};

class PaTagStructWriter {
public:
    void writeU32(uint32_t val) {
        m_bytes.push_back(PA_TAG_U32);
        uint32_t netVal = htonl(val);
        appendRaw(&netVal, sizeof(netVal));
    }

    void writeU8(uint8_t val) {
        m_bytes.push_back(PA_TAG_U8);
        m_bytes.push_back(val);
    }

    void writeU64(uint64_t val) {
        m_bytes.push_back(PA_TAG_U64);
        writeBe64(val);
    }

    void writeS64(int64_t val) {
        m_bytes.push_back(PA_TAG_S64);
        writeBe64(static_cast<uint64_t>(val));
    }

    void writeUsec(uint64_t val) {
        m_bytes.push_back(PA_TAG_USEC);
        writeBe64(val);
    }

    void writeTimeval(uint32_t sec, uint32_t usec) {
        m_bytes.push_back(PA_TAG_TIMEVAL);
        uint32_t ns = htonl(sec);
        uint32_t nu = htonl(usec);
        appendRaw(&ns, sizeof(ns));
        appendRaw(&nu, sizeof(nu));
    }

    void writeString(const std::string& str) {
        m_bytes.push_back(PA_TAG_STRING);
        appendRaw(str.c_str(), str.length() + 1);
    }

    void writeNull() {
        m_bytes.push_back(PA_TAG_STRING_NULL);
    }

    void writeSampleSpec(uint8_t format, uint8_t channels, uint32_t rate) {
        m_bytes.push_back(PA_TAG_SAMPLE_SPEC);
        m_bytes.push_back(format);
        m_bytes.push_back(channels);
        uint32_t netRate = htonl(rate);
        appendRaw(&netRate, sizeof(netRate));
    }

    void writeChannelMap(uint8_t channels) {
        m_bytes.push_back(PA_TAG_CHANNEL_MAP);
        m_bytes.push_back(channels);
        if (channels == 1) {
            m_bytes.push_back(0); // PA_CHANNEL_POSITION_MONO
        } else {
            for (uint8_t i = 0; i < channels; ++i) {
                m_bytes.push_back(static_cast<uint8_t>(i + 1)); // FRONT_LEFT=1, FRONT_RIGHT=2...
            }
        }
    }

    void writeCVolume(uint8_t channels, uint32_t volume) {
        m_bytes.push_back(PA_TAG_CVOLUME);
        m_bytes.push_back(channels);
        uint32_t netVol = htonl(volume);
        for (uint8_t i = 0; i < channels; ++i) {
            appendRaw(&netVol, sizeof(netVol));
        }
    }

    void writeVolume(uint32_t volume) {
        m_bytes.push_back(PA_TAG_VOLUME);
        uint32_t netVol = htonl(volume);
        appendRaw(&netVol, sizeof(netVol));
    }

    void writeBoolean(bool val) {
        m_bytes.push_back(val ? PA_TAG_BOOLEAN_TRUE : PA_TAG_BOOLEAN_FALSE);
    }

    void writeEmptyProplist() {
        m_bytes.push_back(PA_TAG_PROPLIST);
        m_bytes.push_back(PA_TAG_STRING_NULL);
    }

    void writeFormatInfoPcm() {
        m_bytes.push_back(PA_TAG_FORMAT_INFO);
        writeU8(PA_ENCODING_PCM);
        writeEmptyProplist();
    }

    const std::vector<uint8_t>& data() const { return m_bytes; }

private:
    void writeBe64(uint64_t val) {
        uint32_t hi = htonl(static_cast<uint32_t>(val >> 32));
        uint32_t lo = htonl(static_cast<uint32_t>(val & 0xFFFFFFFFu));
        appendRaw(&hi, sizeof(hi));
        appendRaw(&lo, sizeof(lo));
    }

    void appendRaw(const void* src, size_t size) {
        const uint8_t* p = static_cast<const uint8_t*>(src);
        m_bytes.insert(m_bytes.end(), p, p + size);
    }

    std::vector<uint8_t> m_bytes;
};

void sendRawPacket(int clientFd, uint32_t channel, const std::vector<uint8_t>& body) {
    uint32_t header[5];
    header[0] = htonl(static_cast<uint32_t>(body.size()));
    header[1] = htonl(channel);
    header[2] = 0;
    header[3] = 0;
    header[4] = 0;

    std::vector<uint8_t> fullPacket(PA_PACKET_HEADER_SIZE + body.size());
    std::memcpy(fullPacket.data(), header, PA_PACKET_HEADER_SIZE);
    if (!body.empty()) {
        std::memcpy(fullPacket.data() + PA_PACKET_HEADER_SIZE, body.data(), body.size());
    }

    size_t sent = 0;
    while (sent < fullPacket.size()) {
        ssize_t n = send(clientFd, fullPacket.data() + sent, fullPacket.size() - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            struct pollfd pfd { clientFd, POLLOUT, 0 };
            if (poll(&pfd, 1, 100) <= 0) break;
        } else {
            break;
        }
    }
}

// The sink is fixed at 48 kHz S16 stereo; every client stream is converted to
// this format before it enters the ring. Keeping the ring and AAudio in one
// format makes the latency indices exact (4 bytes/frame).
constexpr size_t kOutputFrameBytes = 4; // S16LE stereo

size_t sampleBytesPerSample(uint8_t format) {
    switch (format) {
        case PA_SAMPLE_U8: return 1;
        case PA_SAMPLE_S16LE: return 2;
        case PA_SAMPLE_S32LE:
        case PA_SAMPLE_FLOAT32LE: return 4;
        default: return 2;
    }
}

int16_t sampleToS16(const uint8_t* p, uint8_t format) {
    switch (format) {
        case PA_SAMPLE_U8: {
            uint8_t v = p[0];
            return static_cast<int16_t>((static_cast<int>(v) - 128) << 8);
        }
        case PA_SAMPLE_S16LE: {
            int16_t v = 0;
            std::memcpy(&v, p, sizeof(v));
            return v;
        }
        case PA_SAMPLE_S32LE: {
            int32_t v = 0;
            std::memcpy(&v, p, sizeof(v));
            return static_cast<int16_t>(v >> 16);
        }
        case PA_SAMPLE_FLOAT32LE: {
            float v = 0.0f;
            std::memcpy(&v, p, sizeof(v));
            v = std::clamp(v, -1.0f, 1.0f);
            return static_cast<int16_t>(v * 32767.0f);
        }
        default: {
            int16_t v = 0;
            std::memcpy(&v, p, sizeof(v));
            return v;
        }
    }
}

// Convert [srcFrameOffset, srcFrameOffset + outFrames) of srcFrames into
// output-format frames (S16LE stereo 48k), linear-interpolating on rate
// changes. The 48k/stereo path is a direct copy (ratio == 1, frac == 0).
void convertPcmToOutput(const uint8_t* src, size_t srcBytes, const StreamFormat& fmt,
                        int16_t* dst, size_t outFrames, double srcFrameOffset) {
    const size_t bytesPerSample = sampleBytesPerSample(fmt.sampleFormat);
    const size_t inFrameBytes = bytesPerSample * fmt.channels;
    if (inFrameBytes == 0) return;
    const size_t inFramesTotal = srcBytes / inFrameBytes;
    if (inFramesTotal == 0) return;

    const double ratio = static_cast<double>(fmt.sampleRate) / 48000.0;
    if (ratio <= 0.0) return;

    auto readAt = [&](size_t frame, size_t channel) -> int16_t {
        if (frame >= inFramesTotal) frame = inFramesTotal - 1;
        if (channel >= fmt.channels) channel = 0;
        return sampleToS16(src + frame * inFrameBytes + channel * bytesPerSample,
                           fmt.sampleFormat);
    };

    for (size_t i = 0; i < outFrames; ++i) {
        const double srcPos = (static_cast<double>(srcFrameOffset) + static_cast<double>(i)) * ratio;
        size_t idx0 = static_cast<size_t>(srcPos);
        if (idx0 >= inFramesTotal) idx0 = inFramesTotal - 1;
        const size_t idx1 = std::min(idx0 + 1, inFramesTotal - 1);
        const double frac = srcPos - static_cast<double>(idx0);

        const int16_t l0 = readAt(idx0, 0);
        const int16_t r0 = fmt.channels > 1 ? readAt(idx0, 1) : l0;
        const int16_t l1 = readAt(idx1, 0);
        const int16_t r1 = fmt.channels > 1 ? readAt(idx1, 1) : l1;

        const auto mix = [frac](int16_t a, int16_t b) -> int16_t {
            if (frac == 0.0) return a;
            const double v = static_cast<double>(a) + (static_cast<double>(b) - static_cast<double>(a)) * frac;
            return static_cast<int16_t>(std::clamp(v, -32768.0, 32767.0));
        };

        dst[i * 2] = mix(l0, l1);
        dst[i * 2 + 1] = mix(r0, r1);
    }
}

uint32_t currentSinkLatencyUs(int sampleRate, int channels) {
    // AAudio buffer (kBufferCapacityFrames) + a small margin; reported in the
    // sink/stream descriptions so clients do not size their buffers for a 0 ms
    // sink. The authoritative dynamic queue depth is in GET_PLAYBACK_LATENCY.
    const int32_t frames = 2048; // kBufferCapacityFrames
    if (sampleRate <= 0) sampleRate = 48000;
    return static_cast<uint32_t>((static_cast<uint64_t>(frames) * 1000000ULL /
                                 static_cast<uint64_t>(sampleRate)) +
                                (channels > 2 ? 2000ULL : 0ULL));
}

void writeSinkInfo(PaTagStructWriter& reply, int sampleRate, int channels, uint32_t latencyUs) {
    reply.writeU32(0); // Sink index
    reply.writeString("alw_output");
    reply.writeString("Android Low-Latency AAudio Output");
    reply.writeSampleSpec(PA_SAMPLE_S16LE, static_cast<uint8_t>(channels), static_cast<uint32_t>(sampleRate));
    reply.writeChannelMap(static_cast<uint8_t>(channels));
    reply.writeU32(0); // Module index
    reply.writeCVolume(static_cast<uint8_t>(channels), 65536);
    reply.writeBoolean(false); // Not muted
    reply.writeU32(0); // Monitor source index
    reply.writeString("alw_output.monitor");
    reply.writeUsec(latencyUs);
    reply.writeString("module-aaudio-sink");
    reply.writeU32(0x0004); // PA_SINK_LATENCY
    reply.writeEmptyProplist();
    reply.writeUsec(latencyUs); // Configured latency
    reply.writeVolume(65536); // Base volume
    reply.writeU32(0); // PA_SINK_RUNNING
    reply.writeU32(65536); // n_volume_steps
    reply.writeU32(PA_INVALID_INDEX); // Card index
    reply.writeU32(0); // n_ports
    reply.writeNull(); // active_port
    reply.writeU8(1); // n_formats
    reply.writeFormatInfoPcm();
}

void writeSourceInfo(PaTagStructWriter& reply, int sampleRate, int channels, uint32_t latencyUs) {
    reply.writeU32(0); // Source index
    reply.writeString("alw_output.monitor");
    reply.writeString("Monitor of Android Low-Latency AAudio Output");
    reply.writeSampleSpec(PA_SAMPLE_S16LE, static_cast<uint8_t>(channels), static_cast<uint32_t>(sampleRate));
    reply.writeChannelMap(static_cast<uint8_t>(channels));
    reply.writeU32(0); // Module index
    reply.writeCVolume(static_cast<uint8_t>(channels), 65536);
    reply.writeBoolean(false); // Not muted
    reply.writeU32(0); // Monitor of sink
    reply.writeString("alw_output");
    reply.writeUsec(latencyUs);
    reply.writeString("module-aaudio-sink");
    reply.writeU32(0); // flags
    reply.writeEmptyProplist();
    reply.writeUsec(latencyUs);
    reply.writeVolume(65536);
    reply.writeU32(0); // PA_SOURCE_RUNNING
    reply.writeU32(65536);
    reply.writeU32(PA_INVALID_INDEX);
    reply.writeU32(0); // n_ports
    reply.writeNull(); // active_port
    reply.writeU8(1); // n_formats
    reply.writeFormatInfoPcm();
}

std::map<int, std::map<uint32_t, StreamFormat>> g_clientStreams;

} // namespace

AudioBridgeServer::AudioBridgeServer() = default;

AudioBridgeServer::~AudioBridgeServer() {
    stop();
}

bool AudioBridgeServer::start(const std::string& socketPath, int sampleRate, int channels) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_running.load()) {
        LOGW("AudioBridgeServer already running");
        return true;
    }

    m_socketPath = socketPath;
    // The bridge intentionally exposes a single 48 kHz/stereo sink; forcing the
    // format keeps the ring, PA indices and AAudio stream identical.
    m_sampleRate = kOutputSampleRate;
    m_channels = kOutputChannels;
    if (sampleRate != kOutputSampleRate || channels != kOutputChannels) {
        LOGW("Audio bridge requested %d Hz/%d ch; forcing %d Hz/%d ch",
             sampleRate, channels, kOutputSampleRate, kOutputChannels);
    }

    size_t slashPos = m_socketPath.find_last_of('/');
    if (slashPos != std::string::npos && slashPos > 0) {
        std::string parentDir = m_socketPath.substr(0, slashPos);
        mkdir(parentDir.c_str(), 0755);
    }

    unlink(m_socketPath.c_str());

    m_serverFd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (m_serverFd < 0) {
        LOGE("Failed to create audio UNIX socket: %s", strerror(errno));
        return false;
    }

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, m_socketPath.c_str(), sizeof(addr.sun_path) - 1);

    if (bind(m_serverFd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        LOGE("Failed to bind audio UNIX socket (%s): %s", m_socketPath.c_str(), strerror(errno));
        close(m_serverFd);
        m_serverFd = -1;
        return false;
    }

    chmod(m_socketPath.c_str(), 0777);

    if (listen(m_serverFd, 8) < 0) {
        LOGE("Failed to listen on audio socket: %s", strerror(errno));
        close(m_serverFd);
        unlink(m_socketPath.c_str());
        m_serverFd = -1;
        return false;
    }

    if (pipe2(m_stopPipe, O_CLOEXEC | O_NONBLOCK) < 0) {
        LOGE("Failed to create audio stop pipe: %s", strerror(errno));
        close(m_serverFd);
        unlink(m_socketPath.c_str());
        m_serverFd = -1;
        return false;
    }

    m_framesRead.store(0);
    m_framesHandedToAaudio.store(0);
    m_starvedFrames.store(0);
    m_lastError.store(AAUDIO_OK);
    m_restartAttempts.store(0);
    outputRing_.reset();

    if (!openAAudioStream()) {
        // Keep the PA server alive in null-sink mode so clients fail softly.
        m_isNullSink.store(true);
        LOGW("AAudio unavailable; audio bridge running in null-sink mode");
    } else {
        // Pre-fill one callback period of silence so the first callback cannot
        // underrun before the client's first packet arrives.
        std::vector<int16_t> silence(static_cast<size_t>(kCallbackFrames), 0);
        pushPcm(silence.data(), silence.size());
        m_isNullSink.store(false);
        LOGI("AAudio stream active: %d Hz, %d ch, buffer=%d frames, burst=%d, callback=%d",
             AAudioStream_getSampleRate(m_stream),
             AAudioStream_getChannelCount(m_stream),
             AAudioStream_getBufferCapacityInFrames(m_stream),
             AAudioStream_getFramesPerBurst(m_stream),
             AAudioStream_getFramesPerDataCallback(m_stream));
    }

    m_running.store(true);
    m_serverThread = std::thread(&AudioBridgeServer::serverLoop, this);
    LOGI("Audio bridge server listening on %s (nullSink=%d)", m_socketPath.c_str(), m_isNullSink.load());
    return true;
}

void AudioBridgeServer::stop() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_running.load()) {
        return;
    }

    m_running.store(false);

    if (m_stopPipe[1] >= 0) {
        char dummy = 1;
        write(m_stopPipe[1], &dummy, 1);
    }

    if (m_serverThread.joinable()) {
        m_serverThread.join();
    }

    if (m_stopPipe[0] >= 0) { close(m_stopPipe[0]); m_stopPipe[0] = -1; }
    if (m_stopPipe[1] >= 0) { close(m_stopPipe[1]); m_stopPipe[1] = -1; }

    if (m_serverFd >= 0) {
        close(m_serverFd);
        m_serverFd = -1;
    }

    if (!m_socketPath.empty()) {
        unlink(m_socketPath.c_str());
    }

    closeAAudioStream();
    outputRing_.reset();
    m_framesRead.store(0);
    m_framesHandedToAaudio.store(0);
    m_starvedFrames.store(0);
    m_lastError.store(AAUDIO_OK);
    m_isNullSink.store(false);
    LOGI("Audio bridge server stopped");
}

aaudio_data_callback_result_t AudioBridgeServer::AAudioDataCallback(AAudioStream* /*stream*/, void* userData,
                                                                    void* audioData, int32_t numFrames) {
    return static_cast<AudioBridgeServer*>(userData)->onAudioCallback(audioData, numFrames);
}

void AudioBridgeServer::AAudioErrorCallback(AAudioStream* stream, void* userData, aaudio_result_t error) {
    static_cast<AudioBridgeServer*>(userData)->onAudioError(stream, error);
}

aaudio_data_callback_result_t AudioBridgeServer::onAudioCallback(void* audioData, int32_t numFrames) {
    if (numFrames <= 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;
    int16_t* out = static_cast<int16_t*>(audioData);
    const size_t want = static_cast<size_t>(numFrames);
    size_t got = outputRing_.read(out, want);
    if (got < want) {
        // The ring was briefly empty (producer stalled). Pad silence and count
        // it: this is a real glitch, never a silent drop.
        std::memset(out + got * 2, 0, (want - got) * sizeof(int16_t) * 2);
        m_starvedFrames.fetch_add(static_cast<int64_t>(want - got), std::memory_order_relaxed);
    }
    m_framesHandedToAaudio.fetch_add(numFrames, std::memory_order_relaxed);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AudioBridgeServer::onAudioError(AAudioStream* /*stream*/, aaudio_result_t error) {
    if (m_lastError.load() != error) {
        LOGW("AAudio stream error: %d (%s)", error, AAudio_convertResultToText(error));
    }
    m_lastError.store(error);
}

bool AudioBridgeServer::openAAudioStream() {
    AAudioStreamBuilder* builder = nullptr;
    aaudio_result_t result = AAudio_createStreamBuilder(&builder);
    if (result != AAUDIO_OK || builder == nullptr) {
        LOGE("AAudio_createStreamBuilder failed: %d", result);
        return false;
    }

    AAudioStreamBuilder_setSampleRate(builder, kOutputSampleRate);
    AAudioStreamBuilder_setChannelCount(builder, kOutputChannels);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);

    // Explicit low-latency configuration: a bounded buffer and a fixed callback
    // period. 2048 frames (~42.7 ms) gives the audio thread scheduling slack;
    // 256 frames (~5.3 ms) keeps the callback period small.
    AAudioStreamBuilder_setBufferCapacityInFrames(builder, kBufferCapacityFrames);
    AAudioStreamBuilder_setFramesPerDataCallback(builder, kCallbackFrames);
    AAudioStreamBuilder_setDataCallback(builder, &AudioBridgeServer::AAudioDataCallback, this);
    AAudioStreamBuilder_setErrorCallback(builder, &AudioBridgeServer::AAudioErrorCallback, this);

    AAudioStream* stream = nullptr;
    result = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);

    if (result != AAUDIO_OK || stream == nullptr) {
        LOGE("AAudioStreamBuilder_openStream failed: %d (%s)", result, AAudio_convertResultToText(result));
        m_lastError.store(result);
        return false;
    }

    m_stream = stream;
    result = AAudioStream_requestStart(m_stream);
    if (result != AAUDIO_OK) {
        LOGE("AAudioStream_requestStart failed: %d (%s)", result, AAudio_convertResultToText(result));
        closeAAudioStream();
        m_lastError.store(result);
        return false;
    }

    m_lastError.store(AAUDIO_OK);
    LOGI("AAudio stream configured: capacity=%d burst=%d callback=%d mode=%d actualRate=%d",
         AAudioStream_getBufferCapacityInFrames(m_stream),
         AAudioStream_getFramesPerBurst(m_stream),
         AAudioStream_getFramesPerDataCallback(m_stream),
         static_cast<int>(AAudioStream_getPerformanceMode(m_stream)),
         AAudioStream_getSampleRate(m_stream));
    return true;
}

void AudioBridgeServer::closeAAudioStream() {
    if (m_stream != nullptr) {
        AAudioStream_requestStop(m_stream);
        AAudioStream_close(m_stream);
        m_stream = nullptr;
    }
}

void AudioBridgeServer::restartStreamIfFailed() {
    const int32_t attempts = m_restartAttempts.load();
    if (attempts >= 10) {
        LOGE("AAudio restart attempts exhausted (last error %d)", m_lastError.load());
        return;
    }

    LOGW("Restarting AAudio stream after error %d (%s), attempt %d",
         m_lastError.load(), AAudio_convertResultToText(m_lastError.load()), attempts + 1);
    closeAAudioStream();
    // Do not reset the ring here: the data callback may still be draining it,
    // and resetting a lock-free ring from another thread is unsafe. The new
    // stream simply resumes from whatever is buffered.

    std::this_thread::sleep_for(std::chrono::milliseconds(200 + attempts * 200));
    if (openAAudioStream()) {
        std::vector<int16_t> silence(static_cast<size_t>(kCallbackFrames), 0);
        pushPcm(silence.data(), silence.size());
        m_restartAttempts.store(0);
        LOGI("AAudio stream restored");
    } else {
        m_restartAttempts.store(attempts + 1);
    }
}

void AudioBridgeServer::pushPcm(const int16_t* pcm, size_t frames) {
    if (pcm == nullptr || frames == 0) return;
    const size_t written = outputRing_.write(pcm, frames);
    m_framesRead.fetch_add(static_cast<int64_t>(written), std::memory_order_relaxed);
}

void AudioBridgeServer::sendPlaybackRequest(int clientFd, uint32_t channel, size_t frames) {
    // The credit is expressed in the stream's own format (bytes/frame), so a
    // mono or 44.1 kHz client is not told to write 48 kHz/stereo-sized packets.
    auto streamIt = g_clientStreams[clientFd].find(channel);
    const StreamFormat fmt = (streamIt != g_clientStreams[clientFd].end())
                                 ? streamIt->second
                                 : StreamFormat{PA_SAMPLE_S16LE, 2, kOutputSampleRate};
    const size_t inFrameBytes =
        sampleBytesPerSample(fmt.sampleFormat) * fmt.channels;
    uint32_t bytes = static_cast<uint32_t>(
        std::min<size_t>(frames, (1024 * 1024) / std::max<size_t>(inFrameBytes, 1)) *
        inFrameBytes);
    PaTagStructWriter req;
    req.writeU32(PA_COMMAND_REQUEST);
    req.writeU32(0);
    req.writeU32(channel);
    req.writeU32(bytes);
    sendRawPacket(clientFd, PA_CHANNEL_CONTROL, req.data());
}

bool AudioBridgeServer::handleAudioPacket(int clientFd, std::vector<uint8_t>& buffer, uint32_t& length,
                                          uint32_t channel, const StreamFormat& inputFormat) {
    // The ring/AAudio format is fixed to 48k S16 stereo; the client's packet
    // format (requested in CREATE_PLAYBACK_STREAM) is converted here.
    const size_t bytesPerSample = sampleBytesPerSample(inputFormat.sampleFormat);
    const size_t inFrameBytes = bytesPerSample * inputFormat.channels;
    if (inFrameBytes == 0) {
        buffer.erase(buffer.begin(), buffer.begin() + PA_PACKET_HEADER_SIZE + length);
        return true;
    }
    const size_t totalInFrames = length / inFrameBytes;
    if (totalInFrames == 0) {
        buffer.erase(buffer.begin(), buffer.begin() + PA_PACKET_HEADER_SIZE + length);
        return true;
    }

    const double ratio = static_cast<double>(inputFormat.sampleRate) / 48000.0;
    if (ratio <= 0.0) {
        buffer.erase(buffer.begin(), buffer.begin() + PA_PACKET_HEADER_SIZE + length);
        return true;
    }

    // Convert the packet's input frames to 48k stereo output. The ring may not
    // hold all output frames at once; leave the remainder for the next drain.
    double inFramePos = 0.0; // fractional input frame offset (resampler continuity)
    while (inFramePos < static_cast<double>(totalInFrames)) {
        const size_t space = outputRing_.freeFrames();
        if (space == 0) {
            sendPlaybackRequest(clientFd, channel, 0);
            return false;
        }
        const double remainingIn = static_cast<double>(totalInFrames) - inFramePos;
        const size_t maxOut = static_cast<size_t>(remainingIn / ratio);
        const size_t outFrames = std::min({space, maxOut, static_cast<size_t>(4096)});
        if (outFrames == 0) {
            sendPlaybackRequest(clientFd, channel, 0);
            return false;
        }

        std::vector<int16_t> converted(outFrames * 2);
        convertPcmToOutput(buffer.data() + PA_PACKET_HEADER_SIZE, length,
                           inputFormat, converted.data(), outFrames, inFramePos);

        const size_t pushed = outputRing_.write(converted.data(), outFrames);
        if (pushed == 0) {
            sendPlaybackRequest(clientFd, channel, 0);
            return false;
        }
        m_framesRead.fetch_add(static_cast<int64_t>(pushed), std::memory_order_relaxed);

        // Advance the input position by the input frames consumed.
        inFramePos += static_cast<double>(pushed) * ratio;
    }

    // The whole packet has been consumed.
    buffer.erase(buffer.begin(), buffer.begin() + PA_PACKET_HEADER_SIZE + length);
    return true;
}

void AudioBridgeServer::handleClientData(int clientFd, std::vector<uint8_t>& buffer) {
    while (buffer.size() >= PA_PACKET_HEADER_SIZE) {
        uint32_t hdr[5];
        std::memcpy(hdr, buffer.data(), PA_PACKET_HEADER_SIZE);
        uint32_t length = ntohl(hdr[0]);
        uint32_t channel = ntohl(hdr[1]);

        if (length > 4 * 1024 * 1024) {
            LOGW("Corrupt packet length %u, dropping client data", length);
            buffer.clear();
            return;
        }

        if (buffer.size() < PA_PACKET_HEADER_SIZE + length) {
            return;
        }

        if (channel == PA_CHANNEL_CONTROL) {
            const uint8_t* payload = buffer.data() + PA_PACKET_HEADER_SIZE;
            PaTagStructReader reader(payload, length);
            uint32_t command = 0;
            uint32_t reqTag = 0;
            if (reader.readU32(command) && reader.readU32(reqTag)) {
                LOGI("PA rx cmd=%u tag=%u len=%u (fd=%d)", command, reqTag, length, clientFd);
                PaTagStructWriter reply;
                if (command == PA_COMMAND_AUTH) {
                    reply.writeU32(PA_PROTOCOL_VERSION);
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_SET_CLIENT_NAME) {
                    reply.writeU32(1); // Client index
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_GET_SERVER_INFO) {
                    reply.writeString("pulseaudio");
                    reply.writeString("17.0");
                    reply.writeString("alw");
                    reply.writeString("alw-workstation");
                    reply.writeSampleSpec(PA_SAMPLE_S16LE, static_cast<uint8_t>(m_channels),
                                         static_cast<uint32_t>(m_sampleRate));
                    reply.writeString("alw_output");
                    reply.writeString("alw_output.monitor");
                    reply.writeU32(0x414C5700u);
                    reply.writeChannelMap(static_cast<uint8_t>(m_channels));
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_GET_SINK_INFO || command == PA_COMMAND_GET_SINK_INFO_LIST) {
                    writeSinkInfo(reply, m_sampleRate, m_channels,
                                  currentSinkLatencyUs(m_sampleRate, m_channels));
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_GET_SOURCE_INFO || command == PA_COMMAND_GET_SOURCE_INFO_LIST) {
                    writeSourceInfo(reply, m_sampleRate, m_channels,
                                    currentSinkLatencyUs(m_sampleRate, m_channels));
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_LOOKUP_SINK || command == PA_COMMAND_LOOKUP_SOURCE) {
                    reply.writeU32(0);
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_STAT) {
                    reply.writeU32(0);
                    reply.writeU32(0);
                    reply.writeU32(0);
                    reply.writeU32(0);
                    reply.writeU32(0);
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_GET_PLAYBACK_LATENCY) {
                    int64_t written = m_framesRead.load(std::memory_order_relaxed);
                    int64_t handed = m_framesHandedToAaudio.load(std::memory_order_relaxed);
                    uint32_t streamIdx = 0;
                    uint32_t localSec = 0, localUsec = 0;
                    (void)reader.readU32(streamIdx);
                    // Report the indices in the stream's own format so a mono or
                    // 44.1 kHz client computes a sane latency, not 48k/stereo bytes.
                    auto streamIt = g_clientStreams[clientFd].find(streamIdx);
                    const StreamFormat fmt = (streamIt != g_clientStreams[clientFd].end())
                                                 ? streamIt->second
                                                 : StreamFormat{PA_SAMPLE_S16LE, 2, kOutputSampleRate};
                    const size_t inFrameBytes =
                        sampleBytesPerSample(fmt.sampleFormat) * fmt.channels;
                    const double rateRatio = static_cast<double>(fmt.sampleRate) / 48000.0;
                    const int64_t writtenBytes = static_cast<int64_t>(
                        static_cast<double>(written) * rateRatio * static_cast<double>(inFrameBytes));
                    const int64_t handedBytes = static_cast<int64_t>(
                        static_cast<double>(handed) * rateRatio * static_cast<double>(inFrameBytes));
                    if (!reader.readTimeval(localSec, localUsec)) {
                        struct timeval tvNow {};
                        gettimeofday(&tvNow, nullptr);
                        localSec = static_cast<uint32_t>(tvNow.tv_sec);
                        localUsec = static_cast<uint32_t>(tvNow.tv_usec);
                    }
                    struct timeval tv {};
                    gettimeofday(&tv, nullptr);

                    reply.writeUsec(currentSinkLatencyUs(m_sampleRate, m_channels)); // sink_usec: never report 0
                    reply.writeUsec(0); // source_usec
                    reply.writeBoolean(true); // playing
                    reply.writeTimeval(localSec, localUsec);
                    reply.writeTimeval(static_cast<uint32_t>(tv.tv_sec), static_cast<uint32_t>(tv.tv_usec));
                    reply.writeS64(writtenBytes);
                    reply.writeS64(handedBytes);
                    reply.writeU64(0); // underrun_for (v13+)
                    reply.writeU64(0); // playing_for (v13+)
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_CREATE_PLAYBACK_STREAM) {
                    // The sink is a fixed 48 kHz/S16/stereo endpoint. Validate
                    // the client's request, but advertise/use the sink format so
                    // the ring and the PA latency indices are exact.
                    StreamFormat requested;
                    requested.sampleFormat = PA_SAMPLE_S16LE;
                    requested.channels = static_cast<uint8_t>(m_channels);
                    requested.sampleRate = static_cast<uint32_t>(m_sampleRate);

                    uint8_t reqFmt = 0, reqCh = 0;
                    uint32_t reqRate = 0;
                    if (reader.readSampleSpec(reqFmt, reqCh, reqRate)) {
                        if ((reqFmt == PA_SAMPLE_S16LE || reqFmt == PA_SAMPLE_FLOAT32LE ||
                             reqFmt == PA_SAMPLE_S32LE || reqFmt == PA_SAMPLE_U8) &&
                            (reqCh == 1 || reqCh == 2) &&
                            reqRate >= 8000 && reqRate <= 192000) {
                            requested.sampleFormat = reqFmt;
                            requested.channels = reqCh;
                            requested.sampleRate = reqRate;
                        }
                    }

                    // Honor the client's requested format (e.g. mono 48 kHz or
                    // 44.1 kHz stereo); the converter in handleAudioPacket maps
                    // it onto the fixed 48 kHz/S16/stereo AAudio ring.
                    StreamFormat fmt = requested;
                    uint32_t chanId = static_cast<uint32_t>(g_clientStreams[clientFd].size());
                    g_clientStreams[clientFd][chanId] = fmt;

                    reply.writeU32(chanId);   // Stream index
                    reply.writeU32(chanId);   // Channel ID
                    reply.writeU32(65536);    // Requested bytes
                    reply.writeU32(131072);   // Maxlength
                    reply.writeU32(32768);    // Tlength
                    reply.writeU32(4096);     // Prebuf
                    reply.writeU32(4096);     // Minreq
                    reply.writeSampleSpec(fmt.sampleFormat, fmt.channels, fmt.sampleRate);
                    reply.writeChannelMap(fmt.channels);
                    reply.writeU32(0);        // Sink index
                    reply.writeString("alw_output");
                    reply.writeBoolean(false); // Not suspended
                    reply.writeUsec(5000);     // configured sink latency (legacy PA value; dynamic latency is reported by GET_PLAYBACK_LATENCY)
                    reply.writeFormatInfoPcm();
                    sendPulseReply(clientFd, reqTag, reply.data());
                    LOGI("Playback stream created (fd=%d chan=%u fmt=%u/%u/%u, tlength=32768, sinkLat=5000us)",
                         clientFd, chanId, fmt.sampleFormat, fmt.channels, fmt.sampleRate);
                    // First flow-control credit: whatever free ring space exists.
                    sendPlaybackRequest(clientFd, chanId,
                                        std::min<size_t>(outputRing_.freeFrames(), kMaxRequestFrames));
                } else if (command == PA_COMMAND_DELETE_PLAYBACK_STREAM) {
                    uint32_t streamIdx = 0;
                    if (reader.readU32(streamIdx)) {
                        g_clientStreams[clientFd].erase(streamIdx);
                    }
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_GET_MODULE_INFO_LIST ||
                           command == PA_COMMAND_GET_CLIENT_INFO_LIST ||
                           command == PA_COMMAND_GET_SINK_INPUT_INFO_LIST ||
                           command == PA_COMMAND_GET_SOURCE_OUTPUT_INFO_LIST ||
                           command == PA_COMMAND_GET_SAMPLE_INFO_LIST ||
                           command == PA_COMMAND_SUBSCRIBE ||
                           command == PA_COMMAND_SET_SINK_VOLUME ||
                           command == PA_COMMAND_SET_SINK_INPUT_VOLUME ||
                           command == PA_COMMAND_SET_SINK_MUTE ||
                           command == PA_COMMAND_DRAIN_PLAYBACK_STREAM ||
                           command == PA_COMMAND_CORK_PLAYBACK_STREAM ||
                           command == PA_COMMAND_FLUSH_PLAYBACK_STREAM ||
                           command == PA_COMMAND_TRIGGER_PLAYBACK_STREAM ||
                           command == PA_COMMAND_SET_PLAYBACK_STREAM_NAME ||
                           command == PA_COMMAND_PREBUF_PLAYBACK_STREAM) {
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_EXIT) {
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else {
                    LOGW("Unhandled PulseAudio command=%u tag=%u", command, reqTag);
                    PaTagStructWriter errReply;
                    errReply.writeU32(PA_COMMAND_ERROR);
                    errReply.writeU32(reqTag);
                    errReply.writeU32(15); // PA_ERR_NOTSUPPORTED
                    sendRawPacket(clientFd, PA_CHANNEL_CONTROL, errReply.data());
                }
            } else {
                LOGW("Malformed PulseAudio control packet (len=%u)", length);
            }
            buffer.erase(buffer.begin(), buffer.begin() + PA_PACKET_HEADER_SIZE + length);
        } else {
            // Audio PCM data stream packet. handleAudioPacket may split it when
            // the ring is full and leaves the remaining length in the buffer.
            auto streamIt = g_clientStreams[clientFd].find(channel);
            const StreamFormat inputFormat = (streamIt != g_clientStreams[clientFd].end())
                                                ? streamIt->second
                                                : StreamFormat{PA_SAMPLE_S16LE, 2, kOutputSampleRate};
            if (!handleAudioPacket(clientFd, buffer, length, channel, inputFormat)) {
                return;
            }
        }
    }
}

void AudioBridgeServer::serverLoop() {
    pthread_setname_np(pthread_self(), "alw-audio-loop");
    std::map<int, std::vector<uint8_t>> clientBuffers;

    using clock = std::chrono::steady_clock;
    auto lastRequestBeat = clock::now();
    auto lastStats = clock::now();
    auto lastRestart = clock::now();

    while (m_running.load()) {
        std::vector<struct pollfd> pollFds;
        pollFds.push_back({m_stopPipe[0], POLLIN, 0});
        pollFds.push_back({m_serverFd, POLLIN, 0});

        for (const auto& pair : clientBuffers) {
            pollFds.push_back({pair.first, POLLIN | POLLHUP | POLLERR, 0});
        }

        // 50 ms timeout: wake up for flow-control heartbeats, stats and restarts.
        int ret = poll(pollFds.data(), pollFds.size(), 50);
        if (ret < 0) {
            if (errno == EINTR) continue;
            LOGE("poll() failed in audio serverLoop: %s", strerror(errno));
            break;
        }

        if (pollFds[0].revents & POLLIN) {
            break;
        }

        if (pollFds[1].revents & POLLIN) {
            int clientFd = accept4(m_serverFd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (clientFd >= 0) {
                clientBuffers[clientFd] = std::vector<uint8_t>();
                g_clientStreams[clientFd].clear();
                LOGI("PulseAudio client connected (fd=%d)", clientFd);
            }
        }

        std::vector<int> clientsToRemove;
        for (size_t i = 2; i < pollFds.size(); ++i) {
            int cFd = pollFds[i].fd;
            short revents = pollFds[i].revents;

            if (revents & (POLLHUP | POLLERR)) {
                clientsToRemove.push_back(cFd);
                continue;
            }

            if (revents & POLLIN) {
                uint8_t readBuf[16384];
                ssize_t bytesRead = read(cFd, readBuf, sizeof(readBuf));
                if (bytesRead > 0) {
                    auto& buf = clientBuffers[cFd];
                    buf.insert(buf.end(), readBuf, readBuf + bytesRead);
                    handleClientData(cFd, buf);
                } else if (bytesRead == 0 ||
                           (bytesRead < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                    clientsToRemove.push_back(cFd);
                }
            }
        }

        for (int cFd : clientsToRemove) {
            close(cFd);
            clientBuffers.erase(cFd);
            g_clientStreams.erase(cFd);
            LOGI("PulseAudio client disconnected (fd=%d)", cFd);
        }

        const auto now = clock::now();

        // Flow-control heartbeat: clients that are idle (or whose ring credit
        // was zeroed when the ring filled) get a fresh REQUEST at least every
        // 50 ms. Credit is capped by the free ring space, so this cannot make
        // the client run past the buffer.
        if (now - lastRequestBeat >= std::chrono::milliseconds(50)) {
            lastRequestBeat = now;
            for (const auto& pair : clientBuffers) {
                int cFd = pair.first;
                auto it = g_clientStreams.find(cFd);
                if (it == g_clientStreams.end()) continue;
                for (const auto& stream : it->second) {
                    sendPlaybackRequest(cFd, stream.first,
                                        std::min<size_t>(outputRing_.freeFrames(), kMaxRequestFrames));
                }
            }
        }

        // Recover from AAudio stream errors/disconnects without restarting the
        // PulseAudio clients or dropping their stream state.
        if (m_lastError.load() != AAUDIO_OK && now - lastRestart >= std::chrono::seconds(1)) {
            lastRestart = now;
            restartStreamIfFailed();
        }

        if (now - lastStats >= std::chrono::seconds(1)) {
            lastStats = now;
            LOGI("AAudio stats: xrun=%d starvedFrames=%lld ring=%zu/%zu latency=%.1fms "
                 "read=%lld handed=%lld",
                 getUnderrunCount(),
                 static_cast<long long>(m_starvedFrames.load(std::memory_order_relaxed)),
                 outputRing_.available(), outputRing_.capacity(), getLatencyMs(),
                 static_cast<long long>(m_framesRead.load(std::memory_order_relaxed)),
                 static_cast<long long>(m_framesHandedToAaudio.load(std::memory_order_relaxed)));
        }
    }

    for (const auto& pair : clientBuffers) {
        close(pair.first);
    }
    g_clientStreams.clear();
}

void AudioBridgeServer::sendPulseReply(int clientFd, uint32_t reqTag, const std::vector<uint8_t>& payload) {
    PaTagStructWriter writer;
    writer.writeU32(PA_COMMAND_REPLY);
    writer.writeU32(reqTag);

    std::vector<uint8_t> body = writer.data();
    body.insert(body.end(), payload.begin(), payload.end());
    sendRawPacket(clientFd, PA_CHANNEL_CONTROL, body);
}

float AudioBridgeServer::getLatencyMs() const {
    if (m_stream == nullptr || m_isNullSink.load()) {
        return 0.0f;
    }
    const int64_t written = m_framesRead.load(std::memory_order_relaxed);
    const int64_t handed = m_framesHandedToAaudio.load(std::memory_order_relaxed);
    int64_t queuedFrames = written - handed;
    if (queuedFrames < 0) queuedFrames = 0;
    return (static_cast<float>(queuedFrames) / static_cast<float>(m_sampleRate)) * 1000.0f;
}

int32_t AudioBridgeServer::getUnderrunCount() const {
    if (m_stream == nullptr || m_isNullSink.load()) {
        return 0;
    }
    return AAudioStream_getXRunCount(m_stream);
}

int64_t AudioBridgeServer::getStarvedFrames() const {
    return m_starvedFrames.load(std::memory_order_relaxed);
}

void AudioBridgeServer::setVolume(float volume) {
    m_volume.store(std::clamp(volume, 0.0f, 1.0f));
}

AudioBridgeServer* getAudioServer() {
    static AudioBridgeServer s_server;
    return &s_server;
}

} // namespace alw

extern "C" {

JNIEXPORT jboolean JNICALL
Java_com_alw_workstation_bridge_wayland_audio_AudioBridgeManager_nativeStartAudioServer(
    JNIEnv* env, jobject /* thiz */, jstring socketPath, jint sampleRate, jint channels) {
    if (socketPath == nullptr) return JNI_FALSE;
    const char* cPath = env->GetStringUTFChars(socketPath, nullptr);
    if (cPath == nullptr) return JNI_FALSE;
    std::string path(cPath);
    env->ReleaseStringUTFChars(socketPath, cPath);

    return alw::getAudioServer()->start(path, sampleRate, channels) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_audio_AudioBridgeManager_nativeStopAudioServer(
    JNIEnv* /* env */, jobject /* thiz */) {
    alw::getAudioServer()->stop();
}

JNIEXPORT jboolean JNICALL
Java_com_alw_workstation_bridge_wayland_audio_AudioBridgeManager_nativeIsAudioRunning(
    JNIEnv* /* env */, jobject /* thiz */) {
    return alw::getAudioServer()->isRunning() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_alw_workstation_bridge_wayland_audio_AudioBridgeManager_nativeIsAudioNullSink(
    JNIEnv* /* env */, jobject /* thiz */) {
    return alw::getAudioServer()->isNullSink() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jfloat JNICALL
Java_com_alw_workstation_bridge_wayland_audio_AudioBridgeManager_nativeGetAudioLatencyMs(
    JNIEnv* /* env */, jobject /* thiz */) {
    return alw::getAudioServer()->getLatencyMs();
}

JNIEXPORT jint JNICALL
Java_com_alw_workstation_bridge_wayland_audio_AudioBridgeManager_nativeGetAudioUnderruns(
    JNIEnv* /* env */, jobject /* thiz */) {
    return alw::getAudioServer()->getUnderrunCount();
}

JNIEXPORT jlong JNICALL
Java_com_alw_workstation_bridge_wayland_audio_AudioBridgeManager_nativeGetAudioStarvedFrames(
    JNIEnv* /* env */, jobject /* thiz */) {
    return static_cast<jlong>(alw::getAudioServer()->getStarvedFrames());
}

JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_audio_AudioBridgeManager_nativeSetAudioVolume(
    JNIEnv* /* env */, jobject /* thiz */, jfloat volume) {
    alw::getAudioServer()->setVolume(volume);
}

} // extern "C"