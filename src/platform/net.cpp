#include "platform/net.h"

#include "core/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <span>
#include <limits>
#include <unordered_map>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#include <emscripten/fetch.h>
#include <emscripten/websocket.h>
#elif defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#else
#include <curl/curl.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#endif

namespace gms {

namespace {

constexpr std::uint32_t kGmPacketMagic = 0xDEADC0DEu;

std::vector<std::uint8_t> wrap_gm_packet(const std::uint8_t* data, std::size_t size) {
    std::vector<std::uint8_t> out(12u + size);
    const std::uint32_t hdr[3] = {kGmPacketMagic, 12u, static_cast<std::uint32_t>(size)};
    std::memcpy(out.data(), hdr, 12u);
    if (size > 0u && data) {
        std::memcpy(out.data() + 12u, data, size);
    }
    return out;
}

enum class Handshake { Ready, Greeting, ClientResponse, Confirmation };

constexpr char kGreeting[] = "GM:Studio-Connect";
constexpr std::uint32_t kResponse[] = {0xCAFEBABEu, 0xDEADB00Bu, 16u, 0u};
constexpr std::uint32_t kConfirmation[] = {0xDEAFBEADu, 0xF00DBEEBu, 12u};

struct PacketStream {
    Handshake handshake = Handshake::Ready;
    std::vector<std::uint8_t> received;

    template<class Send, class Ready, class Deliver>
    bool consume(std::span<const std::uint8_t> bytes, Send send, Ready ready, Deliver deliver) {
        received.insert(received.end(), bytes.begin(), bytes.end());
        std::size_t pos = 0;
        while (pos < received.size()) {
            const auto* ptr = received.data() + pos;
            const auto remaining = received.size() - pos;
            if (handshake == Handshake::Ready) {
                std::uint32_t header[3]{};
                if (remaining < sizeof(header)) break;
                std::memcpy(header, ptr, sizeof(header));
                if (header[0] != kGmPacketMagic || header[1] != sizeof(header)) return false;
                if (header[2] > remaining - sizeof(header)) break;
                deliver(ptr + sizeof(header), header[2]);
                pos += sizeof(header) + header[2];
                continue;
            }
            if (handshake == Handshake::Greeting) {
                if (remaining < sizeof(kGreeting)) break;
                if (std::memcmp(ptr, kGreeting, sizeof(kGreeting)) != 0 ||
                    !send(kResponse, sizeof(kResponse))) return false;
                pos += sizeof(kGreeting);
                handshake = Handshake::Confirmation;
            } else if (handshake == Handshake::ClientResponse) {
                if (remaining < sizeof(kResponse)) break;
                if (std::memcmp(ptr, kResponse, 12) != 0 ||
                    !send(kConfirmation, sizeof(kConfirmation))) return false;
                pos += sizeof(kResponse);
                handshake = Handshake::Ready;
                ready();
            } else {
                if (remaining < sizeof(kConfirmation)) break;
                if (std::memcmp(ptr, kConfirmation, sizeof(kConfirmation)) != 0) return false;
                pos += sizeof(kConfirmation);
                handshake = Handshake::Ready;
                ready();
            }
        }
        received.erase(received.begin(), received.begin() + static_cast<std::ptrdiff_t>(pos));
        return true;
    }
};

#if !defined(__EMSCRIPTEN__)

#if defined(_WIN32)
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalidSocket = INVALID_SOCKET;
inline void close_native_socket(NativeSocket s) noexcept {
    if (s != INVALID_SOCKET) ::closesocket(s);
}
inline bool set_nonblocking(NativeSocket s, bool nb) noexcept {
    u_long mode = nb ? 1u : 0u;
    return ::ioctlsocket(s, FIONBIO, &mode) == 0;
}
inline bool last_err_would_block() noexcept {
    const int e = ::WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
#else
using NativeSocket = int;
constexpr NativeSocket kInvalidSocket = -1;
inline void close_native_socket(NativeSocket s) noexcept {
    if (s >= 0) ::close(s);
}
inline bool set_nonblocking(NativeSocket s, bool nb) noexcept {
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(s, F_SETFL, nb ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK)) == 0;
}
inline bool last_err_would_block() noexcept {
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS;
}
#endif

struct HttpJob {
    std::int32_t id = -1;
    std::string url;
    std::string method;
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<std::uint8_t> body;
    std::string save_file_path;
    int timeout_ms = 5000;
};

#if defined(_WIN32)
std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int needed = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

HttpEvent execute_http_job_native(const HttpJob& job) {
    HttpEvent ev{};
    ev.save_file_path = job.save_file_path;
    ev.id = job.id;
    ev.url = job.url;
    ev.status = -1;
    ev.http_status = 0;

    const std::wstring wurl = utf8_to_wide(job.url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host_buf[512]{};
    wchar_t path_buf[2048]{};
    uc.lpszHostName = host_buf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(host_buf));
    uc.lpszUrlPath = path_buf;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(path_buf));
    if (!::WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        return ev;
    }

    HINTERNET session = ::WinHttpOpen(
        L"gmsrunner/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return ev;

    ::WinHttpSetTimeouts(session, job.timeout_ms, job.timeout_ms, job.timeout_ms, job.timeout_ms);

    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    const std::wstring path = (uc.dwUrlPathLength > 0u) ? std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength) : L"/";
    HINTERNET conn = ::WinHttpConnect(session, host.c_str(), uc.nPort, 0);
    if (!conn) {
        ::WinHttpCloseHandle(session);
        return ev;
    }

    const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0u;
    const std::wstring wmethod = utf8_to_wide(job.method.empty() ? "GET" : job.method);
    HINTERNET req = ::WinHttpOpenRequest(
        conn, wmethod.c_str(), path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!req) {
        ::WinHttpCloseHandle(conn);
        ::WinHttpCloseHandle(session);
        return ev;
    }

    for (const auto& [k, v] : job.headers) {
        const std::wstring hdr = utf8_to_wide(k + ": " + v + "\r\n");
        ::WinHttpAddRequestHeaders(req, hdr.c_str(), static_cast<DWORD>(hdr.size()),
                                   WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    const LPVOID body_ptr = job.body.empty() ? WINHTTP_NO_REQUEST_DATA
                                             : const_cast<std::uint8_t*>(job.body.data());
    const DWORD body_len = static_cast<DWORD>(job.body.size());
    BOOL ok = ::WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, body_ptr, body_len, body_len, 0);
    if (ok) ok = ::WinHttpReceiveResponse(req, nullptr);

    if (ok) {
        DWORD status_code = 0;
        DWORD status_len = sizeof(status_code);
        ::WinHttpQueryHeaders(
            req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &status_len, WINHTTP_NO_HEADER_INDEX);
        ev.http_status = static_cast<std::int32_t>(status_code);

        DWORD hdr_bytes = 0;
        ::WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                              nullptr, &hdr_bytes, WINHTTP_NO_HEADER_INDEX);
        if (hdr_bytes > 0u) {
            std::wstring raw_hdrs(hdr_bytes / sizeof(wchar_t), L'\0');
            if (::WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                                      raw_hdrs.data(), &hdr_bytes, WINHTTP_NO_HEADER_INDEX)) {
                const std::string hdr_utf8 = wide_to_utf8(raw_hdrs);
                std::size_t pos = 0;
                while (pos < hdr_utf8.size()) {
                    const std::size_t eol = hdr_utf8.find("\r\n", pos);
                    const std::string_view line = (eol == std::string::npos)
                        ? std::string_view(hdr_utf8).substr(pos)
                        : std::string_view(hdr_utf8).substr(pos, eol - pos);
                    if (const std::size_t colon = line.find(':'); colon != std::string_view::npos) {
                        std::string_view key = line.substr(0, colon);
                        std::string_view val = line.substr(colon + 1);
                        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
                        ev.response_headers.emplace_back(std::string(key), std::string(val));
                    }
                    if (eol == std::string::npos) break;
                    pos = eol + 2u;
                }
            }
        }

        std::string body_data;
        bool complete = false;
        for (;;) {
            DWORD avail = 0;
            if (!::WinHttpQueryDataAvailable(req, &avail)) break;
            if (avail == 0u) { complete = true; break; }
            const std::size_t old_sz = body_data.size();
            body_data.resize(old_sz + avail);
            DWORD got = 0;
            if (!::WinHttpReadData(req, body_data.data() + old_sz, avail, &got)) {
                body_data.resize(old_sz);
                break;
            }
            body_data.resize(old_sz + got);
            if (got == 0u) break;
        }
        ev.content_length = body_data.size();
        ev.size_downloaded = body_data.size();

        ev.result = std::move(body_data);
        ev.status = complete ? 0 : -1;
    }

    ::WinHttpCloseHandle(req);
    ::WinHttpCloseHandle(conn);
    ::WinHttpCloseHandle(session);
    return ev;
}

#else

HttpEvent execute_http_job_native(const HttpJob& job) {
    HttpEvent ev{};
    ev.id = job.id;
    ev.url = job.url;
    ev.save_file_path = job.save_file_path;
    static const CURLcode initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (initialized != CURLE_OK) return ev;
    CURL* curl = curl_easy_init();
    if (!curl) return ev;
    curl_slist* headers = nullptr;
    for (const auto& [k, v] : job.headers) {
        headers = curl_slist_append(headers, (k + ": " + v).c_str());
    }
    curl_easy_setopt(curl, CURLOPT_URL, job.url.c_str());
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(job.timeout_ms));
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    if (!job.body.empty()) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, job.body.data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(job.body.size()));
    }
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, job.method.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ev.result);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* ptr, size_t sz, size_t count, void* ctx) -> size_t {
        static_cast<std::string*>(ctx)->append(ptr, sz * count);
        return sz * count;
    });
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ev);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, +[](char* ptr, size_t sz, size_t count, void* ctx) -> size_t {
        auto& result = *static_cast<HttpEvent*>(ctx);
        std::string_view line(ptr, sz * count);
        if (line.starts_with("HTTP/")) result.response_headers.clear();
        if (const auto colon = line.find(':'); colon != std::string_view::npos) {
            auto value = line.substr(colon + 1u);
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1u);
            while (!value.empty() && (value.back() == '\r' || value.back() == '\n')) value.remove_suffix(1u);
            result.response_headers.emplace_back(line.substr(0, colon), value);
        }
        return sz * count;
    });
    const CURLcode status = curl_easy_perform(curl);
    long response = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response);
    ev.http_status = static_cast<std::int32_t>(response);
    ev.status = status == CURLE_OK ? 0 : -1;
    ev.content_length = ev.size_downloaded = ev.result.size();
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    return ev;
}
#endif

#endif // !__EMSCRIPTEN__

} // namespace

// ---------------------------------------------------------------------------
// NetManager::Impl
// ---------------------------------------------------------------------------

struct NetManager::Impl {
    std::int32_t next_http_id = 1;
    std::int32_t next_sock_id = 1;
    int connect_timeout_ms = 4000;
    bool default_non_blocking = false;
    bool initialized = false;

#if defined(__EMSCRIPTEN__)
    struct FetchState {
        std::shared_ptr<bool> alive;
        Impl* impl = nullptr;
        std::int32_t id = -1;
        std::string url;
        std::string save_file;
    };
    struct WsSocket {
        std::int32_t id = -1;
        int type = kNetSocketTcp;
        EMSCRIPTEN_WEBSOCKET_T ws = 0;
        bool raw = false;
        bool open = false;
        PacketStream stream;
        std::string ip;
        int port = 0;
    };
    std::shared_ptr<bool> alive_token = std::make_shared<bool>(true);
    std::vector<HttpEvent> completed_http;
    std::vector<NetworkEvent> completed_net;
    std::unordered_map<std::int32_t, WsSocket> sockets;
#else
    struct SocketEntry {
        std::int32_t id = -1;
        NativeSocket fd = kInvalidSocket;
        int type = kNetSocketTcp;
        bool is_server = false;
        bool is_raw = false;
        bool connecting = false;
        bool connected = false;
        std::string remote_ip;
        int remote_port = 0;
        std::int32_t parent_server_id = -1;
        PacketStream stream;
        std::vector<std::uint8_t> outgoing;
        bool notify_connect = false;
        std::chrono::steady_clock::time_point handshake_deadline;

        bool flush_output() {
            if (outgoing.empty()) return true;
            const auto amount = std::min<std::size_t>(outgoing.size(), std::numeric_limits<int>::max());
#ifdef MSG_NOSIGNAL
            constexpr int send_flags = MSG_NOSIGNAL;
#else
            constexpr int send_flags = 0;
#endif
            const auto sent = ::send(fd, reinterpret_cast<const char*>(outgoing.data()), static_cast<int>(amount), send_flags);
            if (sent < 0) return last_err_would_block();
            outgoing.erase(outgoing.begin(), outgoing.begin() + sent);
            return true;
        }

        bool send_bytes(const void* data, std::size_t size) {
            const auto* p = static_cast<const std::uint8_t*>(data);
            if (size) outgoing.insert(outgoing.end(), p, p + size);
            return flush_output();
        }

        NetworkEvent event(int kind, bool success = true) const {
            NetworkEvent ev{};
            ev.id = kind == kNetEventConnect && parent_server_id >= 0 ? parent_server_id : id;
            ev.socket = id;
            ev.ip = remote_ip;
            ev.port = remote_port;
            ev.type = kind;
            ev.succeeded = success;
            return ev;
        }

        bool receive(const std::uint8_t* bytes, std::size_t size, std::vector<NetworkEvent>& events) {
            auto deliver = [&](const std::uint8_t* ptr, std::size_t len) {
                auto ev = event(kNetEventData);
                ev.data.assign(ptr, ptr + len);
                events.push_back(std::move(ev));
            };
            if (is_raw) {
                deliver(bytes, size);
                return true;
            }
            return stream.consume({bytes, size}, [&](const void* ptr, std::size_t len) { return send_bytes(ptr, len); },
                [&] {
                    if (parent_server_id >= 0) events.push_back(event(kNetEventConnect));
                    else if (notify_connect) events.push_back(event(kNetEventNonBlockingConnect));
                }, deliver);
        }
    };

    bool wsa_started = false;
    std::unordered_map<std::int32_t, SocketEntry> sockets;
    std::vector<NetworkEvent> pending_net;

    std::mutex http_mutex;
    std::condition_variable http_cv;
    std::deque<HttpJob> http_queue;
    std::vector<HttpEvent> completed_http;
    std::thread http_thread;
    bool http_worker_started = false;
    bool stop_worker = false;

    void ensure_http_worker() {
        if (http_worker_started) return;
        stop_worker = false;
        http_worker_started = true;
        http_thread = std::thread([this]() {
            for (;;) {
                HttpJob job{};
                {
                    std::unique_lock<std::mutex> lk(http_mutex);
                    http_cv.wait(lk, [this]() { return stop_worker || !http_queue.empty(); });
                    if (stop_worker) break;
                    job = std::move(http_queue.front());
                    http_queue.pop_front();
                }
                HttpEvent ev = execute_http_job_native(job);
                {
                    std::lock_guard<std::mutex> lk(http_mutex);
                    completed_http.push_back(std::move(ev));
                }
            }
        });
    }
#endif
};

NetManager::NetManager() : impl_(std::make_unique<Impl>()) {}
NetManager::~NetManager() { shutdown(); }

void NetManager::init() {
    if (impl_->initialized) return;
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
        impl_->wsa_started = true;
    }
#endif
    impl_->initialized = true;
}

void NetManager::shutdown() {
    if (!impl_) return;
#if defined(__EMSCRIPTEN__)
    if (impl_->alive_token) *impl_->alive_token = false;
    for (auto& [id, s] : impl_->sockets) {
        if (s.ws > 0) {
            emscripten_websocket_close(s.ws, 1000, "shutdown");
            emscripten_websocket_delete(s.ws);
            s.ws = 0;
        }
    }
    impl_->sockets.clear();
    impl_->completed_http.clear();
    impl_->completed_net.clear();
#else
    if (impl_->http_worker_started) {
        {
            std::lock_guard<std::mutex> lk(impl_->http_mutex);
            impl_->stop_worker = true;
            impl_->http_queue.clear();
        }
        impl_->http_cv.notify_all();
        if (impl_->http_thread.joinable()) impl_->http_thread.join();
        impl_->http_worker_started = false;
    }
    for (auto& [id, s] : impl_->sockets) {
        close_native_socket(s.fd);
    }
    impl_->sockets.clear();
    impl_->pending_net.clear();
    {
        std::lock_guard<std::mutex> lk(impl_->http_mutex);
        impl_->completed_http.clear();
    }
#if defined(_WIN32)
    if (impl_->wsa_started) {
        ::WSACleanup();
        impl_->wsa_started = false;
    }
#endif
#endif
    impl_->initialized = false;
}

std::int32_t NetManager::http_request(
    std::string url,
    std::string method,
    std::vector<std::pair<std::string, std::string>> headers,
    std::vector<std::uint8_t> body,
    std::string save_file_path) {
    init();
    const std::int32_t id = impl_->next_http_id++;

#if defined(__EMSCRIPTEN__)
    auto* state = new Impl::FetchState{impl_->alive_token, impl_.get(), id, url, std::move(save_file_path)};
    emscripten_fetch_attr_t attr;
    emscripten_fetch_attr_init(&attr);
    const std::string m = method.empty() ? "GET" : method;
    std::strncpy(attr.requestMethod, m.c_str(), sizeof(attr.requestMethod) - 1u);
    attr.attributes = EMSCRIPTEN_FETCH_LOAD_TO_MEMORY;
    attr.timeoutMSecs = static_cast<unsigned long>(impl_->connect_timeout_ms);
    attr.userData = state;

    std::vector<std::string> hdr_storage;
    std::vector<const char*> hdr_ptrs;
    if (!headers.empty()) {
        hdr_storage.reserve(headers.size() * 2u);
        hdr_ptrs.reserve(headers.size() * 2u + 1u);
        for (const auto& [k, v] : headers) {
            hdr_storage.push_back(k);
            hdr_storage.push_back(v);
        }
        for (const std::string& s : hdr_storage) hdr_ptrs.push_back(s.c_str());
        hdr_ptrs.push_back(nullptr);
        attr.requestHeaders = hdr_ptrs.data();
    }
    if (!body.empty()) {
        attr.requestData = reinterpret_cast<const char*>(body.data());
        attr.requestDataSize = body.size();
    }

    attr.onsuccess = [](emscripten_fetch_t* fetch) {
        auto* st = static_cast<Impl::FetchState*>(fetch->userData);
        if (st && st->alive && *st->alive && st->impl) {
            HttpEvent ev{};
            ev.id = st->id;
            ev.url = st->url;
            ev.status = 0;
            ev.http_status = static_cast<std::int32_t>(fetch->status);
            ev.content_length = static_cast<std::size_t>(fetch->numBytes);
            ev.size_downloaded = static_cast<std::size_t>(fetch->numBytes);
            ev.save_file_path = st->save_file;
            if (fetch->data && fetch->numBytes > 0) {
                ev.result.assign(fetch->data, static_cast<std::size_t>(fetch->numBytes));
            }
            st->impl->completed_http.push_back(std::move(ev));
        }
        delete st;
        emscripten_fetch_close(fetch);
    };
    attr.onerror = [](emscripten_fetch_t* fetch) {
        auto* st = static_cast<Impl::FetchState*>(fetch->userData);
        if (st && st->alive && *st->alive && st->impl) {
            HttpEvent ev{};
            ev.id = st->id;
            ev.url = st->url;
            ev.status = -1;
            ev.http_status = static_cast<std::int32_t>(fetch->status);
            st->impl->completed_http.push_back(std::move(ev));
        }
        delete st;
        emscripten_fetch_close(fetch);
    };
    emscripten_fetch(&attr, url.c_str());
    return id;
#else
    impl_->ensure_http_worker();
    {
        std::lock_guard<std::mutex> lk(impl_->http_mutex);
        impl_->http_queue.push_back(HttpJob{
            id, std::move(url), std::move(method), std::move(headers),
            std::move(body), std::move(save_file_path), impl_->connect_timeout_ms});
    }
    impl_->http_cv.notify_one();
    return id;
#endif
}

std::int32_t NetManager::create_socket(int type, int bind_port) {
    init();
    const std::int32_t id = impl_->next_sock_id++;

#if defined(__EMSCRIPTEN__)
    Impl::WsSocket s{};
    s.id = id;
    s.type = type;
    impl_->sockets.emplace(id, std::move(s));
    return id;
#else
    const int sock_type = (type == kNetSocketUdp) ? SOCK_DGRAM : SOCK_STREAM;
    const int proto = (type == kNetSocketUdp) ? IPPROTO_UDP : IPPROTO_TCP;
    NativeSocket fd = ::socket(AF_INET, sock_type, proto);
    if (fd == kInvalidSocket) return -1;
    set_nonblocking(fd, true);

    if (bind_port >= 0) {
        int yes = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(static_cast<std::uint16_t>(bind_port));
        if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
            close_native_socket(fd);
            return -1;
        }
    }

    Impl::SocketEntry e{};
    e.id = id;
    e.fd = fd;
    e.type = type;
    impl_->sockets.emplace(id, std::move(e));
    return id;
#endif
}

std::int32_t NetManager::create_server(int type, int port, int max_clients, bool raw) {
    init();
#if defined(__EMSCRIPTEN__)
    (void)type; (void)port; (void)max_clients; (void)raw;
    return -1; // Browsers cannot open listening TCP/UDP servers
#else
    const std::int32_t id = create_socket(type, port);
    if (id < 0) return -1;
    auto& e = impl_->sockets.at(id);
    e.is_server = true;
    e.is_raw = raw;
    if (type != kNetSocketUdp) {
        if (::listen(e.fd, std::max(1, max_clients)) != 0) {
            destroy_socket(id);
            return -1;
        }
    }
    return id;
#endif
}

std::int32_t NetManager::connect(std::int32_t sock_id, std::string_view url, int port, bool raw, bool async) {
    init();
    auto it = impl_->sockets.find(sock_id);
    if (it == impl_->sockets.end()) return -1;

#if defined(__EMSCRIPTEN__)
    auto& s = it->second;
    s.raw = raw;
    s.stream = {};
    if (!raw) s.stream.handshake = Handshake::Greeting;
    s.ip = std::string(url);
    s.port = port;
    if ((s.type == kNetSocketWs || s.type == kNetSocketWss) && emscripten_websocket_is_supported()) {
        std::string full_url(url);
        if (!full_url.starts_with("ws://") && !full_url.starts_with("wss://")) {
            full_url = ((s.type == kNetSocketWss) ? "wss://" : "ws://") + full_url + ":" + std::to_string(port);
        }
        EmscriptenWebSocketCreateAttributes attr{};
        emscripten_websocket_init_create_attributes(&attr);
        attr.url = full_url.c_str();
        s.ws = emscripten_websocket_new(&attr);
        if (s.ws > 0) {
            struct WsCtx { std::shared_ptr<bool> alive; Impl* impl; std::int32_t id; };
            auto* ctx = new WsCtx{impl_->alive_token, impl_.get(), sock_id};
            emscripten_websocket_set_onopen_callback(s.ws, ctx, [](int, const EmscriptenWebSocketOpenEvent*, void* ud) -> EM_BOOL {
                auto* c = static_cast<WsCtx*>(ud);
                if (c->alive && *c->alive && c->impl) {
                    if (auto sit = c->impl->sockets.find(c->id); sit != c->impl->sockets.end()) {
                        if (!sit->second.raw) return EM_TRUE;
                        sit->second.open = true;
                        NetworkEvent ev{};
                        ev.id = c->id;
                        ev.type = kNetEventNonBlockingConnect;
                        ev.ip = sit->second.ip;
                        ev.port = sit->second.port;
                        ev.socket = c->id;
                        ev.succeeded = true;
                        c->impl->completed_net.push_back(std::move(ev));
                    }
                }
                return EM_TRUE;
            });
            emscripten_websocket_set_onmessage_callback(s.ws, ctx, [](int, const EmscriptenWebSocketMessageEvent* e, void* ud) -> EM_BOOL {
                auto* c = static_cast<WsCtx*>(ud);
                if (c->alive && *c->alive && c->impl && e && e->data && e->numBytes > 0u) {
                    auto it = c->impl->sockets.find(c->id);
                    if (it == c->impl->sockets.end()) return EM_TRUE;
                    auto& socket = it->second;
                    auto emit = [&](int type, const std::uint8_t* data, std::size_t n) {
                        NetworkEvent ev{};
                        ev.type = type;
                        ev.id = ev.socket = c->id;
                        ev.ip = socket.ip;
                        ev.port = socket.port;
                        ev.succeeded = true;
                        if (n) ev.data.assign(data, data + n);
                        c->impl->completed_net.push_back(std::move(ev));
                    };
                    auto deliver = [&](const std::uint8_t* data, std::size_t n) { emit(kNetEventData, data, n); };
                    if (socket.raw) deliver(e->data, e->numBytes);
                    else if (!socket.stream.consume({e->data, e->numBytes},
                        [&](const void* ptr, std::size_t n) {
                            return emscripten_websocket_send_binary(socket.ws, const_cast<void*>(ptr), static_cast<uint32_t>(n)) == EMSCRIPTEN_RESULT_SUCCESS;
                        }, [&] { socket.open = true; emit(kNetEventNonBlockingConnect, nullptr, 0); }, deliver)) {
                        emscripten_websocket_close(socket.ws, 1002, "Invalid handshake or packet");
                    }
                }
                return EM_TRUE;
            });
            emscripten_websocket_set_onclose_callback(s.ws, ctx, [](int, const EmscriptenWebSocketCloseEvent*, void* ud) -> EM_BOOL {
                auto* c = static_cast<WsCtx*>(ud);
                if (c->alive && *c->alive && c->impl) {
                    NetworkEvent ev{};
                    ev.id = c->id;
                    auto socket = c->impl->sockets.find(c->id);
                    if (socket == c->impl->sockets.end()) { delete c; return EM_TRUE; }
                    ev.type = socket->second.open ? kNetEventDisconnect : kNetEventNonBlockingConnect;
                    socket->second.open = false;
                    ev.socket = c->id;
                    c->impl->completed_net.push_back(std::move(ev));
                }
                delete c;
                return EM_TRUE;
            });
            return 0;
        }
    }
    if (async) {
        NetworkEvent ev{};
        ev.id = sock_id;
        ev.type = kNetEventNonBlockingConnect;
        ev.ip = std::string(url);
        ev.port = port;
        ev.socket = sock_id;
        ev.succeeded = false;
        impl_->completed_net.push_back(std::move(ev));
    }
    return -1;
#else
    auto& e = it->second;
    e.is_raw = raw;
    e.notify_connect = async || impl_->default_non_blocking;
    e.stream = {};
    if (!raw && e.type != kNetSocketUdp) e.stream.handshake = Handshake::Greeting;
    e.handshake_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(impl_->connect_timeout_ms);
    e.remote_ip = std::string(url);
    e.remote_port = port;

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = (e.type == kNetSocketUdp) ? SOCK_DGRAM : SOCK_STREAM;
    addrinfo* res = nullptr;
    const std::string host_str(url);
    const std::string port_str = std::to_string(port);
    if (::getaddrinfo(host_str.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        if (async) {
            NetworkEvent ev{};
            ev.id = sock_id;
            ev.type = kNetEventNonBlockingConnect;
            ev.ip = host_str;
            ev.port = port;
            ev.socket = sock_id;
            ev.succeeded = false;
            impl_->pending_net.push_back(std::move(ev));
        }
        return -1;
    }

    const bool non_block = async || impl_->default_non_blocking;
    set_nonblocking(e.fd, true);
    const int rc = ::connect(e.fd, res->ai_addr, static_cast<int>(res->ai_addrlen));
    ::freeaddrinfo(res);

    if (rc == 0 || last_err_would_block()) {
        e.connected = rc == 0;
        e.connecting = !e.connected;
        if (non_block) {
            if (e.connected && e.stream.handshake == Handshake::Ready)
                impl_->pending_net.push_back(e.event(kNetEventNonBlockingConnect));
            return 0;
        }
        // Synchronous callers may send their first packet immediately on return.
        while (std::chrono::steady_clock::now() < e.handshake_deadline) {
            if (e.connected && e.stream.handshake == Handshake::Ready) return 0;
            fd_set rd, wr, err;
            FD_ZERO(&rd); FD_ZERO(&wr); FD_ZERO(&err);
            FD_SET(e.fd, &err);
            if (e.connecting || !e.outgoing.empty()) FD_SET(e.fd, &wr);
            if (e.connected) FD_SET(e.fd, &rd);
            timeval tv{0, 10000};
            if (::select(static_cast<int>(e.fd) + 1, &rd, &wr, &err, &tv) < 0 || FD_ISSET(e.fd, &err)) break;
            if (FD_ISSET(e.fd, &wr)) {
                int error = 0;
                socklen_t len = sizeof(error);
                if (::getsockopt(e.fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &len) || error) break;
                e.connected = true;
                e.connecting = false;
                if (!e.flush_output()) break;
            }
            if (FD_ISSET(e.fd, &rd)) {
                std::uint8_t buf[8192];
                const auto got = ::recv(e.fd, reinterpret_cast<char*>(buf), sizeof(buf), 0);
                if (got <= 0 || !e.receive(buf, static_cast<std::size_t>(got), impl_->pending_net)) break;
            }
        }
        e.connected = e.connecting = false;
    }
    if (async) {
        NetworkEvent ev{};
        ev.id = sock_id;
        ev.type = kNetEventNonBlockingConnect;
        ev.ip = host_str;
        ev.port = port;
        ev.socket = sock_id;
        ev.succeeded = false;
        impl_->pending_net.push_back(std::move(ev));
    }
    return -1;
#endif
}

std::int32_t NetManager::send_packet(std::int32_t sock_id, const std::uint8_t* data, std::size_t size, bool raw) {
    auto it = impl_->sockets.find(sock_id);
    if (it == impl_->sockets.end() || (!data && size > 0u)) return -1;

    std::vector<std::uint8_t> framed;
    const std::uint8_t* ptr = data;
    std::size_t len = size;
    if (!raw) {
        framed = wrap_gm_packet(data, size);
        ptr = framed.data();
        len = framed.size();
    }

#if defined(__EMSCRIPTEN__)
    if (it->second.ws > 0 && it->second.open) {
        const EMSCRIPTEN_RESULT r = emscripten_websocket_send_binary(
            it->second.ws, const_cast<std::uint8_t*>(ptr), static_cast<uint32_t>(len));
        return (r == EMSCRIPTEN_RESULT_SUCCESS) ? static_cast<std::int32_t>(size) : -1;
    }
    return -1;
#else
    if (it->second.fd == kInvalidSocket) return -1;
    auto& socket = it->second;
    if (!socket.connected || socket.stream.handshake != Handshake::Ready) return -1;
    return socket.send_bytes(ptr, len) ? static_cast<std::int32_t>(len) : -1;
#endif
}

std::int32_t NetManager::send_udp(
    std::int32_t sock_id, std::string_view url, int port,
    const std::uint8_t* data, std::size_t size, bool raw, bool broadcast) {
    auto it = impl_->sockets.find(sock_id);
    if (it == impl_->sockets.end() || (!data && size > 0u)) return -1;
#if defined(__EMSCRIPTEN__)
    (void)url; (void)port; (void)raw; (void)broadcast;
    return -1;
#else
    if (it->second.fd == kInvalidSocket) return -1;
    if (broadcast) {
        int yes = 1;
        ::setsockopt(it->second.fd, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&yes), sizeof(yes));
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    const std::string host_str(url);
    const std::string port_str = std::to_string(port);
    if (::getaddrinfo(host_str.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) return -1;

    std::vector<std::uint8_t> framed;
    const std::uint8_t* ptr = data;
    std::size_t len = size;
    if (!raw) {
        framed = wrap_gm_packet(data, size);
        ptr = framed.data();
        len = framed.size();
    }
    const auto sent = ::sendto(
        it->second.fd, reinterpret_cast<const char*>(ptr), static_cast<int>(len), 0,
        res->ai_addr, static_cast<int>(res->ai_addrlen));
    ::freeaddrinfo(res);
    return (sent >= 0) ? static_cast<std::int32_t>(sent) : -1;
#endif
}

void NetManager::destroy_socket(std::int32_t sock_id) {
    auto it = impl_->sockets.find(sock_id);
    if (it == impl_->sockets.end()) return;
#if defined(__EMSCRIPTEN__)
    if (it->second.ws > 0) {
        emscripten_websocket_close(it->second.ws, 1000, "closed");
        emscripten_websocket_delete(it->second.ws);
    }
#else
    close_native_socket(it->second.fd);
#endif
    impl_->sockets.erase(it);
}

std::string NetManager::resolve(std::string_view url) {
#if defined(__EMSCRIPTEN__)
    return std::string(url);
#else
    init();
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* res = nullptr;
    const std::string host(url);
    if (::getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return {};
    char ip_buf[INET_ADDRSTRLEN]{};
    const auto* sin = reinterpret_cast<const sockaddr_in*>(res->ai_addr);
    ::inet_ntop(AF_INET, &sin->sin_addr, ip_buf, sizeof(ip_buf));
    ::freeaddrinfo(res);
    return std::string(ip_buf);
#endif
}

void NetManager::set_config(int option, std::int32_t value) {
    if (option == 0) impl_->connect_timeout_ms = std::max(100, static_cast<int>(value));
    else if (option == 1) impl_->default_non_blocking = (value != 0);
}

void NetManager::set_timeout(std::int32_t, std::int32_t, std::int32_t) {}

void NetManager::poll(std::vector<HttpEvent>& out_http, std::vector<NetworkEvent>& out_net) {
    if (!impl_ || !impl_->initialized) return;

#if defined(__EMSCRIPTEN__)
    if (!impl_->completed_http.empty()) {
        out_http.insert(out_http.end(),
                        std::make_move_iterator(impl_->completed_http.begin()),
                        std::make_move_iterator(impl_->completed_http.end()));
        impl_->completed_http.clear();
    }
    if (!impl_->completed_net.empty()) {
        out_net.insert(out_net.end(),
                       std::make_move_iterator(impl_->completed_net.begin()),
                       std::make_move_iterator(impl_->completed_net.end()));
        impl_->completed_net.clear();
    }
#else
    {
        std::lock_guard<std::mutex> lk(impl_->http_mutex);
        if (!impl_->completed_http.empty()) {
            out_http.insert(out_http.end(),
                            std::make_move_iterator(impl_->completed_http.begin()),
                            std::make_move_iterator(impl_->completed_http.end()));
            impl_->completed_http.clear();
        }
    }
    if (!impl_->pending_net.empty()) {
        out_net.insert(out_net.end(),
                       std::make_move_iterator(impl_->pending_net.begin()),
                       std::make_move_iterator(impl_->pending_net.end()));
        impl_->pending_net.clear();
    }

    if (impl_->sockets.empty()) return;

    std::vector<std::int32_t> ids;
    ids.reserve(impl_->sockets.size());
    for (const auto& [id, _] : impl_->sockets) ids.push_back(id);

    std::vector<std::int32_t> to_close;
    for (std::int32_t sid : ids) {
        auto it = impl_->sockets.find(sid);
        if (it == impl_->sockets.end() || it->second.fd == kInvalidSocket) continue;
        auto& s = it->second;

        if (s.connecting) {
            fd_set wfds, efds;
            FD_ZERO(&wfds); FD_ZERO(&efds);
            FD_SET(s.fd, &wfds); FD_SET(s.fd, &efds);
            timeval tv{0, 0};
            const int r = ::select(static_cast<int>(s.fd) + 1, nullptr, &wfds, &efds, &tv);
            if (r > 0) {
                int err = 0;
                socklen_t len = sizeof(err);
                ::getsockopt(s.fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
                const bool ok = (err == 0) && FD_ISSET(s.fd, &wfds) && !FD_ISSET(s.fd, &efds);
                s.connecting = false;
                s.connected = ok;
                NetworkEvent ev{};
                ev.id = s.id;
                ev.type = kNetEventNonBlockingConnect;
                ev.ip = s.remote_ip;
                ev.port = s.remote_port;
                ev.socket = s.id;
                ev.succeeded = ok;
                if (!ok || s.stream.handshake == Handshake::Ready) out_net.push_back(std::move(ev));
            }
            continue;
        }

        if (s.is_server && s.type != kNetSocketUdp) {
            for (;;) {
                sockaddr_in cli{};
                socklen_t clen = sizeof(cli);
                NativeSocket cfd = ::accept(s.fd, reinterpret_cast<sockaddr*>(&cli), &clen);
                if (cfd == kInvalidSocket) break;
                set_nonblocking(cfd, true);
                char ip_buf[INET_ADDRSTRLEN]{};
                ::inet_ntop(AF_INET, &cli.sin_addr, ip_buf, sizeof(ip_buf));
                const std::int32_t cid = impl_->next_sock_id++;
                Impl::SocketEntry ce{};
                ce.id = cid;
                ce.fd = cfd;
                ce.type = s.type;
                ce.is_raw = s.is_raw;
                ce.connected = true;
                ce.remote_ip = ip_buf;
                ce.remote_port = ntohs(cli.sin_port);
                ce.parent_server_id = s.id;
                if (!ce.is_raw) {
                    ce.stream.handshake = Handshake::ClientResponse;
                    ce.handshake_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(impl_->connect_timeout_ms);
                    if (!ce.send_bytes(kGreeting, sizeof(kGreeting))) {
                        close_native_socket(cfd);
                        continue;
                    }
                } else {
                    out_net.push_back(ce.event(kNetEventConnect));
                }
                impl_->sockets.emplace(cid, std::move(ce));
            }
            continue;
        }

        if (s.type == kNetSocketUdp) {
            std::uint8_t buf[65536];
            for (;;) {
                sockaddr_in from{};
                socklen_t flen = sizeof(from);
                const auto got = ::recvfrom(s.fd, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                            reinterpret_cast<sockaddr*>(&from), &flen);
                if (got <= 0) break;
                char ip_buf[INET_ADDRSTRLEN]{};
                ::inet_ntop(AF_INET, &from.sin_addr, ip_buf, sizeof(ip_buf));
                NetworkEvent ev{};
                ev.id = s.id;
                ev.type = kNetEventData;
                ev.ip = ip_buf;
                ev.port = ntohs(from.sin_port);
                ev.socket = s.id;
                std::size_t offset = 0;
                if (!s.is_raw && got >= 12) {
                    std::uint32_t header[3];
                    std::memcpy(header, buf, sizeof(header));
                    if (header[0] == kGmPacketMagic && header[1] == sizeof(header) &&
                        header[2] == static_cast<std::size_t>(got) - sizeof(header)) offset = sizeof(header);
                }
                ev.data.assign(buf + offset, buf + got);
                out_net.push_back(std::move(ev));
            }
        } else if (s.connected) {
            bool alive = s.flush_output() && (s.stream.handshake == Handshake::Ready ||
                std::chrono::steady_clock::now() < s.handshake_deadline);
            std::uint8_t buf[8192];
            while (alive) {
                const auto got = ::recv(s.fd, reinterpret_cast<char*>(buf), sizeof(buf), 0);
                if (got <= 0) {
                    alive = got < 0 && last_err_would_block();
                    break;
                }
                alive = s.receive(buf, static_cast<std::size_t>(got), out_net);
            }
            if (!alive) {
                if (s.stream.handshake == Handshake::Ready) out_net.push_back(s.event(kNetEventDisconnect));
                else if (s.notify_connect) out_net.push_back(s.event(kNetEventNonBlockingConnect, false));
                s.connected = false;
                to_close.push_back(s.id);
            }
        }
    }
    for (std::int32_t cid : to_close) {
        if (auto it = impl_->sockets.find(cid); it != impl_->sockets.end() && it->second.parent_server_id >= 0) {
            destroy_socket(cid);
        }
    }
#endif
}

void NetManager::open_url(std::string_view url, bool headless) {
    if (headless || url.empty()) return;
#if defined(__EMSCRIPTEN__)
    const std::string u(url);
    EM_ASM({ window.open(UTF8ToString($0), '_blank'); }, u.c_str());
#elif defined(_WIN32)
    const std::wstring wurl = utf8_to_wide(url);
    ::ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
    log_info("net", log_format("url_open: %.*s", static_cast<int>(url.size()), url.data()));
#endif
}

} // namespace gms
