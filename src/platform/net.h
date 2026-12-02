#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gms {

// GM network_socket_* constants
inline constexpr int kNetSocketTcp       = 0;
inline constexpr int kNetSocketUdp       = 1;
inline constexpr int kNetSocketBluetooth = 2;
inline constexpr int kNetSocketWs        = 3;
inline constexpr int kNetSocketWss       = 4;

// GM network_type_* async event constants
inline constexpr int kNetEventConnect            = 1;
inline constexpr int kNetEventDisconnect         = 2;
inline constexpr int kNetEventData               = 3;
inline constexpr int kNetEventNonBlockingConnect = 4;

struct HttpEvent {
    std::int32_t id = -1;
    std::int32_t status = -1;      // 0 = OK, -1 = error, 1 = downloading
    std::int32_t http_status = 0;  // 200, 404, etc.
    std::string url;
    std::string result;
    std::string save_file_path;
    std::vector<std::pair<std::string, std::string>> response_headers;
    std::size_t content_length = 0;
    std::size_t size_downloaded = 0;
};

struct NetworkEvent {
    std::int32_t id = -1;
    std::int32_t type = 0; // kNetEvent*
    std::string ip;
    std::int32_t port = 0;
    std::int32_t socket = -1;
    std::vector<std::uint8_t> data;
    bool succeeded = false;
};

// Cross-platform non-blocking Async HTTP & Networking manager.
// - Windows: WinHTTP (background worker thread) + non-blocking WinSock2
// - Linux/macOS: libcurl HTTP(S) worker + non-blocking BSD sockets
// - WebAssembly (Emscripten): emscripten_fetch + emscripten_websocket
class NetManager {
public:
    NetManager();
    ~NetManager();

    NetManager(const NetManager&) = delete;
    NetManager& operator=(const NetManager&) = delete;

    void init();
    void shutdown();

    // Non-blocking HTTP requests (delivers Async - HTTP subtype 62 events via poll())
    std::int32_t http_request(
        std::string url,
        std::string method,
        std::vector<std::pair<std::string, std::string>> headers,
        std::vector<std::uint8_t> body,
        std::string save_file_path = {});

    // Non-blocking Networking sockets (delivers Async - Networking subtype 68 events via poll())
    std::int32_t create_socket(int type, int bind_port = -1);
    std::int32_t create_server(int type, int port, int max_clients, bool raw);
    std::int32_t connect(std::int32_t sock_id, std::string_view url, int port, bool raw, bool async);
    std::int32_t send_packet(std::int32_t sock_id, const std::uint8_t* data, std::size_t size, bool raw);
    std::int32_t send_udp(
        std::int32_t sock_id, std::string_view url, int port,
        const std::uint8_t* data, std::size_t size, bool raw, bool broadcast);
    void destroy_socket(std::int32_t sock_id);
    std::string resolve(std::string_view url);

    void set_config(int option, std::int32_t value);
    void set_timeout(std::int32_t sock_id, std::int32_t read_ms, std::int32_t write_ms);

    // Non-blocking per-frame drain of completed HTTP & network events.
    void poll(std::vector<HttpEvent>& out_http, std::vector<NetworkEvent>& out_net);

    // Opens a URL in the host browser / OS shell (safe no-op in headless mode).
    static void open_url(std::string_view url, bool headless = false);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace gms
