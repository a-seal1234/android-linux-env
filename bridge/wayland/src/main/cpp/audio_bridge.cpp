#include "audio_bridge.h"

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

#include <cstring>
#include <algorithm>
#include <map>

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

struct StreamFormat {
    uint8_t sampleFormat{PA_SAMPLE_S16LE};
    uint8_t channels{2};
    uint32_t sampleRate{48000};
};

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

void writeSinkInfo(PaTagStructWriter& reply, int sampleRate, int channels) {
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
    reply.writeUsec(5000); // Latency 5ms
    reply.writeString("module-aaudio-sink");
    reply.writeU32(0x0004); // PA_SINK_LATENCY
    reply.writeEmptyProplist();
    reply.writeUsec(5000); // Configured latency
    reply.writeVolume(65536); // Base volume
    reply.writeU32(0); // PA_SINK_RUNNING
    reply.writeU32(65536); // n_volume_steps
    reply.writeU32(PA_INVALID_INDEX); // Card index
    reply.writeU32(0); // n_ports
    reply.writeNull(); // active_port
    reply.writeU8(1); // n_formats
    reply.writeFormatInfoPcm();
}

void writeSourceInfo(PaTagStructWriter& reply, int sampleRate, int channels) {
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
    reply.writeUsec(5000);
    reply.writeString("module-aaudio-sink");
    reply.writeU32(0); // flags
    reply.writeEmptyProplist();
    reply.writeUsec(5000);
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
    m_sampleRate = sampleRate > 0 ? sampleRate : 48000;
    m_channels = channels > 0 ? channels : 2;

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

    AAudioStreamBuilder* builder = nullptr;
    aaudio_result_t result = AAudio_createStreamBuilder(&builder);
    if (result == AAUDIO_OK && builder != nullptr) {
        AAudioStreamBuilder_setSampleRate(builder, m_sampleRate);
        AAudioStreamBuilder_setChannelCount(builder, m_channels);
        AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
        AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
        AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
        AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);

        result = AAudioStreamBuilder_openStream(builder, &m_stream);
        AAudioStreamBuilder_delete(builder);

        if (result == AAUDIO_OK && m_stream != nullptr) {
            result = AAudioStream_requestStart(m_stream);
            if (result == AAUDIO_OK) {
                m_isNullSink.store(false);
                LOGI("AAudio stream active: sampleRate=%d, channels=%d, low-latency", m_sampleRate, m_channels);
            } else {
                LOGW("AAudioStream_requestStart failed (%d), falling back to null sink", result);
                AAudioStream_close(m_stream);
                m_stream = nullptr;
                m_isNullSink.store(true);
            }
        } else {
            LOGW("AAudioStreamBuilder_openStream failed (%d), falling back to null sink", result);
            m_stream = nullptr;
            m_isNullSink.store(true);
        }
    } else {
        LOGW("AAudio_createStreamBuilder failed, falling back to null sink");
        m_stream = nullptr;
        m_isNullSink.store(true);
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

    if (m_stream != nullptr) {
        AAudioStream_requestStop(m_stream);
        AAudioStream_close(m_stream);
        m_stream = nullptr;
    }

    m_isNullSink.store(false);
    LOGI("Audio bridge server stopped");
}

void AudioBridgeServer::serverLoop() {
    pthread_setname_np(pthread_self(), "alw-audio-loop");
    std::map<int, std::vector<uint8_t>> clientBuffers;

    while (m_running.load()) {
        std::vector<struct pollfd> pollFds;
        pollFds.push_back({m_stopPipe[0], POLLIN, 0});
        pollFds.push_back({m_serverFd, POLLIN, 0});

        for (const auto& pair : clientBuffers) {
            pollFds.push_back({pair.first, POLLIN | POLLHUP | POLLERR, 0});
        }

        int ret = poll(pollFds.data(), pollFds.size(), -1);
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
                } else if (bytesRead == 0 || (bytesRead < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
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
    }

    for (const auto& pair : clientBuffers) {
        close(pair.first);
    }
    g_clientStreams.clear();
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

        uint32_t totalPacketSize = PA_PACKET_HEADER_SIZE + length;
        if (buffer.size() < totalPacketSize) {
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
                    reply.writeSampleSpec(PA_SAMPLE_S16LE, static_cast<uint8_t>(m_channels), static_cast<uint32_t>(m_sampleRate));
                    reply.writeString("alw_output");
                    reply.writeString("alw_output.monitor");
                    reply.writeU32(0x414C5700u);
                    reply.writeChannelMap(static_cast<uint8_t>(m_channels));
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_GET_SINK_INFO || command == PA_COMMAND_GET_SINK_INFO_LIST) {
                    writeSinkInfo(reply, m_sampleRate, m_channels);
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_GET_SOURCE_INFO || command == PA_COMMAND_GET_SOURCE_INFO_LIST) {
                    writeSourceInfo(reply, m_sampleRate, m_channels);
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
                    int64_t bytesWritten = m_framesWritten.load() * m_channels * static_cast<int64_t>(sizeof(int16_t));
                    uint32_t streamIdx = 0;
                    uint32_t localSec = 0, localUsec = 0;
                    (void)reader.readU32(streamIdx);
                    if (!reader.readTimeval(localSec, localUsec)) {
                        struct timeval tvNow {};
                        gettimeofday(&tvNow, nullptr);
                        localSec = static_cast<uint32_t>(tvNow.tv_sec);
                        localUsec = static_cast<uint32_t>(tvNow.tv_usec);
                    }
                    struct timeval tv {};
                    gettimeofday(&tv, nullptr);
                    reply.writeUsec(5000); // sink_usec
                    reply.writeUsec(0);    // source_usec
                    reply.writeBoolean(true); // playing
                    reply.writeTimeval(localSec, localUsec); // local (echoed from client)
                    reply.writeTimeval(static_cast<uint32_t>(tv.tv_sec), static_cast<uint32_t>(tv.tv_usec)); // remote
                    reply.writeS64(bytesWritten); // write_index
                    reply.writeS64(bytesWritten); // read_index
                    reply.writeU64(0); // underrun_for (v13+)
                    reply.writeU64(0); // playing_for (v13+)
                    sendPulseReply(clientFd, reqTag, reply.data());
                } else if (command == PA_COMMAND_CREATE_PLAYBACK_STREAM) {
                    StreamFormat fmt;
                    fmt.sampleFormat = PA_SAMPLE_S16LE;
                    fmt.channels = static_cast<uint8_t>(m_channels);
                    fmt.sampleRate = static_cast<uint32_t>(m_sampleRate);

                    uint8_t reqFmt = 0, reqCh = 0;
                    uint32_t reqRate = 0;
                    if (reader.readSampleSpec(reqFmt, reqCh, reqRate)) {
                        if ((reqFmt == PA_SAMPLE_S16LE || reqFmt == PA_SAMPLE_FLOAT32LE ||
                             reqFmt == PA_SAMPLE_S32LE || reqFmt == PA_SAMPLE_U8) &&
                            (reqCh == 1 || reqCh == 2) &&
                            reqRate >= 8000 && reqRate <= 192000) {
                            fmt.sampleFormat = reqFmt;
                            fmt.channels = reqCh;
                            fmt.sampleRate = reqRate;
                        }
                    }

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
                    reply.writeUsec(5000);    // Configured sink latency
                    reply.writeFormatInfoPcm();
                    sendPulseReply(clientFd, reqTag, reply.data());
                    LOGI("Playback stream created (fd=%d chan=%u fmt=%u ch=%u rate=%u)",
                         clientFd, chanId, fmt.sampleFormat, fmt.channels, fmt.sampleRate);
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
        } else {
            // Audio PCM data stream packet
            const uint8_t* pcmBytes = buffer.data() + PA_PACKET_HEADER_SIZE;
            StreamFormat fmt;
            auto& streams = g_clientStreams[clientFd];
            auto it = streams.find(channel);
            if (it != streams.end()) {
                fmt = it->second;
            }

            const size_t bytesPerSample =
                (fmt.sampleFormat == PA_SAMPLE_U8) ? 1 :
                (fmt.sampleFormat == PA_SAMPLE_S16LE) ? 2 : 4;
            const size_t inFrameBytes = bytesPerSample * fmt.channels;
            const size_t inFrames = (inFrameBytes > 0) ? (length / inFrameBytes) : 0;

            if (inFrames > 0) {
                if (fmt.sampleFormat == PA_SAMPLE_S16LE &&
                    fmt.channels == m_channels &&
                    fmt.sampleRate == static_cast<uint32_t>(m_sampleRate)) {
                    writeAudio(reinterpret_cast<const int16_t*>(pcmBytes), static_cast<int32_t>(inFrames));
                } else {
                    std::vector<int16_t> stereoIn(inFrames * 2);
                    for (size_t i = 0; i < inFrames; ++i) {
                        int16_t l = 0, r = 0;
                        auto readSample = [&](size_t ch) -> int16_t {
                            const uint8_t* p = pcmBytes + (i * fmt.channels + ch) * bytesPerSample;
                            if (fmt.sampleFormat == PA_SAMPLE_S16LE) {
                                int16_t v = 0;
                                std::memcpy(&v, p, 2);
                                return v;
                            } else if (fmt.sampleFormat == PA_SAMPLE_FLOAT32LE) {
                                float f = 0.0f;
                                std::memcpy(&f, p, 4);
                                f = std::clamp(f, -1.0f, 1.0f);
                                return static_cast<int16_t>(f * 32767.0f);
                            } else if (fmt.sampleFormat == PA_SAMPLE_S32LE) {
                                int32_t v = 0;
                                std::memcpy(&v, p, 4);
                                return static_cast<int16_t>(v >> 16);
                            } else {
                                return static_cast<int16_t>((static_cast<int>(p[0]) - 128) << 8);
                            }
                        };
                        l = readSample(0);
                        r = (fmt.channels > 1) ? readSample(1) : l;
                        stereoIn[i * 2] = l;
                        stereoIn[i * 2 + 1] = r;
                    }

                    if (fmt.sampleRate == static_cast<uint32_t>(m_sampleRate)) {
                        writeAudio(stereoIn.data(), static_cast<int32_t>(inFrames));
                    } else {
                        const size_t outFrames = std::max<size_t>(
                            1,
                            static_cast<size_t>((static_cast<uint64_t>(inFrames) * m_sampleRate) / fmt.sampleRate)
                        );
                        std::vector<int16_t> resampled(outFrames * 2);
                        for (size_t i = 0; i < outFrames; ++i) {
                            double srcPos = (static_cast<double>(i) * fmt.sampleRate) / m_sampleRate;
                            size_t idx0 = std::min(static_cast<size_t>(srcPos), inFrames - 1);
                            size_t idx1 = std::min(idx0 + 1, inFrames - 1);
                            double frac = srcPos - static_cast<double>(idx0);
                            resampled[i * 2] = static_cast<int16_t>(
                                stereoIn[idx0 * 2] * (1.0 - frac) + stereoIn[idx1 * 2] * frac);
                            resampled[i * 2 + 1] = static_cast<int16_t>(
                                stereoIn[idx0 * 2 + 1] * (1.0 - frac) + stereoIn[idx1 * 2 + 1] * frac);
                        }
                        writeAudio(resampled.data(), static_cast<int32_t>(outFrames));
                    }
                }
            }

            // Replenish client send quota so streaming continues
            PaTagStructWriter req;
            req.writeU32(PA_COMMAND_REQUEST);
            req.writeU32(0);
            req.writeU32(channel);
            req.writeU32(length);
            sendRawPacket(clientFd, PA_CHANNEL_CONTROL, req.data());
        }

        buffer.erase(buffer.begin(), buffer.begin() + totalPacketSize);
    }
}

void AudioBridgeServer::sendPulseReply(int clientFd, uint32_t reqTag, const std::vector<uint8_t>& payload) {
    PaTagStructWriter writer;
    writer.writeU32(PA_COMMAND_REPLY);
    writer.writeU32(reqTag);

    std::vector<uint8_t> body = writer.data();
    body.insert(body.end(), payload.begin(), payload.end());
    sendRawPacket(clientFd, PA_CHANNEL_CONTROL, body);
}

void AudioBridgeServer::writeAudio(const int16_t* pcmData, int32_t numFrames) {
    if (numFrames <= 0 || pcmData == nullptr) return;

    float vol = m_volume.load();
    std::vector<int16_t> adjusted;
    const int16_t* writePtr = pcmData;

    if (vol < 0.999f) {
        adjusted.resize(numFrames * m_channels);
        for (size_t i = 0; i < adjusted.size(); ++i) {
            adjusted[i] = static_cast<int16_t>(pcmData[i] * vol);
        }
        writePtr = adjusted.data();
    }

    if (m_stream != nullptr && !m_isNullSink.load()) {
        int64_t timeoutNanoseconds = 50000000; // 50ms
        int32_t offset = 0;
        while (offset < numFrames) {
            aaudio_result_t res = AAudioStream_write(
                m_stream,
                writePtr + offset * m_channels,
                numFrames - offset,
                timeoutNanoseconds
            );
            if (res > 0) {
                m_framesWritten.fetch_add(res);
                offset += res;
            } else {
                if (res < 0) {
                    LOGW("AAudioStream_write error: %d", res);
                }
                break;
            }
        }
    }
}

float AudioBridgeServer::getLatencyMs() const {
    if (m_stream == nullptr || m_isNullSink.load()) {
        return 0.0f;
    }
    int32_t framesPerBurst = AAudioStream_getFramesPerBurst(m_stream);
    int32_t bufferSize = AAudioStream_getBufferSizeInFrames(m_stream);
    if (m_sampleRate > 0 && bufferSize > 0) {
        return (static_cast<float>(bufferSize) / static_cast<float>(m_sampleRate)) * 1000.0f;
    }
    return (framesPerBurst > 0 && m_sampleRate > 0)
        ? (static_cast<float>(framesPerBurst) / static_cast<float>(m_sampleRate)) * 1000.0f
        : 0.0f;
}

int32_t AudioBridgeServer::getUnderrunCount() const {
    if (m_stream == nullptr || m_isNullSink.load()) {
        return 0;
    }
    return AAudioStream_getXRunCount(m_stream);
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

JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_audio_AudioBridgeManager_nativeSetAudioVolume(
    JNIEnv* /* env */, jobject /* thiz */, jfloat volume) {
    alw::getAudioServer()->setVolume(volume);
}

} // extern "C"
