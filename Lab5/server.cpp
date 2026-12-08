#include "protocol.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace lab5;

struct ServerConfig {
    std::string host = "127.0.0.1";
    uint16_t port = 20074;
    DWORD timeout_ms = 10000;
    uint32_t max_elements = MAX_ARRAY_ELEMENTS;
    std::string log_path = "";
    bool verbose = false;
};

static std::atomic<bool> g_stop{false};
static SOCKET g_listen_sock = INVALID_SOCKET;
static CRITICAL_SECTION g_log_cs;
static std::ofstream g_log_file;
static bool g_verbose = false;
static LARGE_INTEGER g_qpc_freq;

static std::atomic<uint64_t> g_total_requests{0};
static std::atomic<uint64_t> g_total_ok{0};
static std::atomic<uint64_t> g_total_errors{0};
static std::atomic<uint64_t> g_total_bytes_rx{0};
static std::atomic<uint64_t> g_total_bytes_tx{0};
static std::atomic<uint32_t> g_next_conn_id{1};

static void log_event(const std::string& line) {
    EnterCriticalSection(&g_log_cs);
    std::string full = "[" + current_timestamp() + "] SERVER " + line;
    if (g_verbose) {
        std::cout << full << "\n";
        std::cout.flush();
    }
    if (g_log_file.is_open()) {
        g_log_file << full << "\n";
        g_log_file.flush();
    }
    LeaveCriticalSection(&g_log_cs);
}

static BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT || ctrl_type == CTRL_CLOSE_EVENT) {
        g_stop.store(true);
        if (g_listen_sock != INVALID_SOCKET) {
            closesocket(g_listen_sock);
            g_listen_sock = INVALID_SOCKET;
        }
        return TRUE;
    }
    return FALSE;
}

struct ClientContext {
    SOCKET sock;
    std::string peer_addr;
    uint32_t conn_id;
    ServerConfig cfg;
};

static uint32_t count_duplicates_sorted(const std::vector<int32_t>& sorted_arr) {
    if (sorted_arr.size() < 2) return 0;
    uint32_t dups = 0;
    for (size_t i = 1; i < sorted_arr.size(); ++i) {
        if (sorted_arr[i] == sorted_arr[i - 1]) {
            ++dups;
        }
    }
    return dups;
}

static void send_error_response(SOCKET sock, const MessageHeader& req_hdr, uint32_t status,
                                const std::string& err_msg, size_t& tx_bytes, const std::string& peer) {
    MessageHeader resp;
    resp.version = PROTOCOL_VERSION;
    resp.msg_type = MSG_ERROR;
    resp.request_id = req_hdr.request_id;
    resp.sender_id = 0;
    resp.status_code = status;
    resp.element_count = 0;
    resp.duplicate_count = 0;
    resp.server_sort_us = 0;

    auto payload = build_error_payload(resp, err_msg);
    int wsa_err = 0;
    IoResult r = send_frame(sock, payload, wsa_err, tx_bytes);
    g_total_errors.fetch_add(1);
    log_event("SEND_ERROR peer=" + peer + " requestId=" + std::to_string(req_hdr.request_id) +
              " status=" + status_name(status) + " io=" + (r == IoResult::OK ? "OK" : "FAIL") +
              " msg=\"" + err_msg + "\"");
}

static DWORD WINAPI client_worker(LPVOID param) {
    ClientContext* ctx = static_cast<ClientContext*>(param);
    SOCKET sock = ctx->sock;
    std::string peer = ctx->peer_addr;
    uint32_t conn_id = ctx->conn_id;
    ServerConfig cfg = ctx->cfg;
    delete ctx;

    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&cfg.timeout_ms), sizeof(cfg.timeout_ms));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&cfg.timeout_ms), sizeof(cfg.timeout_ms));
    BOOL nodelay = TRUE;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    log_event("CLIENT_CONNECTED connId=" + std::to_string(conn_id) + " peer=" + peer);

    size_t rx_bytes = 0;
    size_t tx_bytes = 0;

    while (!g_stop.load()) {
        std::vector<uint8_t> payload;
        int wsa_err = 0;
        uint32_t raw_len = 0;
        IoResult r = recv_frame(sock, payload, wsa_err, rx_bytes, raw_len);

        if (r == IoResult::CLOSED) {
            log_event("CLIENT_DISCONNECTED connId=" + std::to_string(conn_id) + " peer=" + peer + " reason=EOF");
            break;
        }
        if (r == IoResult::TIMEOUT) {
            log_event("RECV_TIMEOUT connId=" + std::to_string(conn_id) + " peer=" + peer +
                      " wsaErr=" + std::to_string(wsa_err));
            break;
        }
        if (r == IoResult::TOO_LARGE) {
            MessageHeader dummy;
            log_event("PROTO_ERROR connId=" + std::to_string(conn_id) + " peer=" + peer +
                      " reason=INVALID_FRAME_LEN len=" + std::to_string(raw_len));
            send_error_response(sock, dummy, STATUS_ERR_INVALID_LEN,
                                "Frame length out of bounds (1..65536): " + std::to_string(raw_len), tx_bytes, peer);
            break;
        }
        if (r != IoResult::OK) {
            log_event("RECV_ERROR connId=" + std::to_string(conn_id) + " peer=" + peer +
                      " func=recv wsaErr=" + std::to_string(wsa_err) + " desc=\"" + wsa_error_text(wsa_err) + "\"");
            break;
        }

        g_total_requests.fetch_add(1);

        if (payload.size() < HEADER_SIZE) {
            MessageHeader dummy;
            send_error_response(sock, dummy, STATUS_ERR_INVALID_LEN,
                                "Payload shorter than protocol header (28 bytes)", tx_bytes, peer);
            continue;
        }

        MessageHeader hdr = deserialize_header(payload.data());
        log_event("RECV connId=" + std::to_string(conn_id) + " peer=" + peer +
                  " senderId=" + std::to_string(hdr.sender_id) +
                  " requestId=" + std::to_string(hdr.request_id) +
                  " type=" + std::to_string(hdr.msg_type) +
                  " count=" + std::to_string(hdr.element_count) +
                  " frameBytes=" + std::to_string(payload.size()));

        if (hdr.version != PROTOCOL_VERSION) {
            send_error_response(sock, hdr, STATUS_ERR_VERSION,
                                "Unsupported protocol version: " + std::to_string(hdr.version), tx_bytes, peer);
            continue;
        }

        if (hdr.msg_type == MSG_PING) {
            MessageHeader pong = hdr;
            pong.msg_type = MSG_PONG;
            pong.sender_id = 0;
            pong.status_code = STATUS_OK;
            auto resp_payload = serialize_header(pong);
            IoResult sr = send_frame(sock, resp_payload, wsa_err, tx_bytes);
            if (sr != IoResult::OK) {
                log_event("SEND_ERROR peer=" + peer + " func=send wsaErr=" + std::to_string(wsa_err));
                break;
            }
            g_total_ok.fetch_add(1);
            continue;
        }

        if (hdr.msg_type != MSG_SORT_REQUEST) {
            send_error_response(sock, hdr, STATUS_ERR_UNKNOWN_TYPE,
                                "Unknown message type: " + std::to_string(hdr.msg_type), tx_bytes, peer);
            continue;
        }

        if (hdr.element_count == 0) {
            send_error_response(sock, hdr, STATUS_ERR_EMPTY_ARRAY,
                                "Array element count must be >= 1", tx_bytes, peer);
            continue;
        }

        if (hdr.element_count > cfg.max_elements) {
            send_error_response(sock, hdr, STATUS_ERR_TOO_LARGE,
                                "Array exceeds max limit (" + std::to_string(cfg.max_elements) + "): " +
                                std::to_string(hdr.element_count), tx_bytes, peer);
            continue;
        }

        size_t expected_size = HEADER_SIZE + static_cast<size_t>(hdr.element_count) * sizeof(int32_t);
        if (payload.size() != expected_size) {
            send_error_response(sock, hdr, STATUS_ERR_INVALID_LEN,
                                "Payload size mismatch: got " + std::to_string(payload.size()) +
                                ", expected " + std::to_string(expected_size), tx_bytes, peer);
            continue;
        }

        std::vector<int32_t> arr(hdr.element_count);
        for (uint32_t i = 0; i < hdr.element_count; ++i) {
            arr[i] = static_cast<int32_t>(read_u32(payload.data(), HEADER_SIZE + i * sizeof(uint32_t)));
        }

        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        std::sort(arr.begin(), arr.end());
        uint32_t duplicates = count_duplicates_sorted(arr);
        QueryPerformanceCounter(&t1);

        double sort_us = qpc_diff_us(t0, t1, g_qpc_freq);

        MessageHeader resp;
        resp.version = PROTOCOL_VERSION;
        resp.msg_type = MSG_SORT_RESPONSE;
        resp.request_id = hdr.request_id;
        resp.sender_id = 0;
        resp.status_code = STATUS_OK;
        resp.element_count = hdr.element_count;
        resp.duplicate_count = duplicates;
        resp.server_sort_us = static_cast<uint32_t>(sort_us + 0.5);

        auto resp_payload = build_array_payload(resp, arr);
        IoResult sr = send_frame(sock, resp_payload, wsa_err, tx_bytes);
        if (sr != IoResult::OK) {
            log_event("SEND_ERROR connId=" + std::to_string(conn_id) + " peer=" + peer +
                      " requestId=" + std::to_string(hdr.request_id) +
                      " func=send wsaErr=" + std::to_string(wsa_err) +
                      " desc=\"" + wsa_error_text(wsa_err) + "\"");
            g_total_errors.fetch_add(1);
            break;
        }

        g_total_ok.fetch_add(1);
        log_event("SEND connId=" + std::to_string(conn_id) + " peer=" + peer +
                  " requestId=" + std::to_string(hdr.request_id) +
                  " status=OK count=" + std::to_string(resp.element_count) +
                  " duplicates=" + std::to_string(resp.duplicate_count) +
                  " sortUs=" + std::to_string(resp.server_sort_us));
    }

    g_total_bytes_rx.fetch_add(rx_bytes);
    g_total_bytes_tx.fetch_add(tx_bytes);
    shutdown(sock, SD_BOTH);
    closesocket(sock);
    return 0;
}

static void print_usage() {
    std::cout << "Usage: server.exe [options]\n"
              << "  --host <ip>           Bind IPv4 address (default: 127.0.0.1)\n"
              << "  --port <port>         TCP port (default: 20074)\n"
              << "  --timeout <ms>        Socket recv/send timeout in ms (default: 10000)\n"
              << "  --max-elements <n>    Max allowed array size (default: 5000)\n"
              << "  --log <file>          Log file path\n"
              << "  --verbose             Print logs to stdout\n";
}

int main(int argc, char* argv[]) {
    ServerConfig cfg;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) cfg.host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) cfg.port = static_cast<uint16_t>(std::stoi(argv[++i]));
        else if (arg == "--timeout" && i + 1 < argc) cfg.timeout_ms = static_cast<DWORD>(std::stoul(argv[++i]));
        else if (arg == "--max-elements" && i + 1 < argc) cfg.max_elements = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--log" && i + 1 < argc) cfg.log_path = argv[++i];
        else if (arg == "--verbose") cfg.verbose = true;
        else if (arg == "--help" || arg == "-h") { print_usage(); return 0; }
    }

    g_verbose = cfg.verbose;
    if (!cfg.log_path.empty()) {
        g_log_file.open(cfg.log_path, std::ios::out | std::ios::trunc);
    }

    InitializeCriticalSection(&g_log_cs);
    QueryPerformanceFrequency(&g_qpc_freq);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    WSADATA wsa_data;
    int wsa_res = WSAStartup(MAKEWORD(2, 2), &wsa_data);
    if (wsa_res != 0) {
        std::cerr << "[ERROR] WSAStartup() failed: code=" << wsa_res
                  << " (" << wsa_error_text(wsa_res) << ")\n";
        return 1;
    }

    g_listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_listen_sock == INVALID_SOCKET) {
        int err = WSAGetLastError();
        std::cerr << "[ERROR] socket() failed: code=" << err
                  << " (" << wsa_error_text(err) << ")\n";
        WSACleanup();
        return 1;
    }

    BOOL reuse = TRUE;
    setsockopt(g_listen_sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(cfg.port);
    if (inet_pton(AF_INET, cfg.host.c_str(), &addr.sin_addr) != 1) {
        std::cerr << "[ERROR] Invalid IPv4 address: " << cfg.host << "\n";
        closesocket(g_listen_sock);
        WSACleanup();
        return 1;
    }

    if (bind(g_listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        int err = WSAGetLastError();
        std::cerr << "[ERROR] bind(" << cfg.host << ":" << cfg.port << ") failed: code=" << err
                  << " (" << wsa_error_text(err) << ")\n";
        closesocket(g_listen_sock);
        WSACleanup();
        return 1;
    }

    if (listen(g_listen_sock, SOMAXCONN) == SOCKET_ERROR) {
        int err = WSAGetLastError();
        std::cerr << "[ERROR] listen() failed: code=" << err
                  << " (" << wsa_error_text(err) << ")\n";
        closesocket(g_listen_sock);
        WSACleanup();
        return 1;
    }

    std::cout << "Lab5 TCP Sort Server listening on " << cfg.host << ":" << cfg.port
              << " (max_elements=" << cfg.max_elements << ", timeout=" << cfg.timeout_ms << "ms)\n";
    std::cout.flush();
    log_event("START host=" + cfg.host + " port=" + std::to_string(cfg.port) +
              " maxElements=" + std::to_string(cfg.max_elements));

    std::vector<HANDLE> worker_threads;

    while (!g_stop.load()) {
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(g_listen_sock, &readfds);
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 200000; // 200 ms poll for clean shutdown

        int sel = select(0, &readfds, nullptr, nullptr, &tv);
        if (sel == SOCKET_ERROR) {
            if (g_stop.load()) break;
            int err = WSAGetLastError();
            log_event("SELECT_ERROR func=select wsaErr=" + std::to_string(err) + " desc=\"" + wsa_error_text(err) + "\"");
            break;
        }
        if (sel == 0) {
            // Reap finished threads periodically
            for (auto it = worker_threads.begin(); it != worker_threads.end();) {
                if (WaitForSingleObject(*it, 0) == WAIT_OBJECT_0) {
                    CloseHandle(*it);
                    it = worker_threads.erase(it);
                } else {
                    ++it;
                }
            }
            continue;
        }

        sockaddr_in peer_in{};
        int peer_len = sizeof(peer_in);
        SOCKET client_sock = accept(g_listen_sock, reinterpret_cast<sockaddr*>(&peer_in), &peer_len);
        if (client_sock == INVALID_SOCKET) {
            if (g_stop.load()) break;
            int err = WSAGetLastError();
            log_event("ACCEPT_ERROR func=accept wsaErr=" + std::to_string(err) + " desc=\"" + wsa_error_text(err) + "\"");
            continue;
        }

        char ip_buf[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &peer_in.sin_addr, ip_buf, sizeof(ip_buf));
        std::string peer_str = std::string(ip_buf) + ":" + std::to_string(ntohs(peer_in.sin_port));

        ClientContext* ctx = new ClientContext{client_sock, peer_str, g_next_conn_id.fetch_add(1), cfg};
        HANDLE hThread = CreateThread(nullptr, 0, client_worker, ctx, 0, nullptr);
        if (hThread == nullptr) {
            log_event("THREAD_ERROR peer=" + peer_str + " err=" + std::to_string(GetLastError()));
            closesocket(client_sock);
            delete ctx;
        } else {
            worker_threads.push_back(hThread);
        }
    }

    if (g_listen_sock != INVALID_SOCKET) {
        closesocket(g_listen_sock);
        g_listen_sock = INVALID_SOCKET;
    }

    for (HANDLE h : worker_threads) {
        WaitForSingleObject(h, 3000);
        CloseHandle(h);
    }

    log_event("STOP requests=" + std::to_string(g_total_requests.load()) +
              " ok=" + std::to_string(g_total_ok.load()) +
              " errors=" + std::to_string(g_total_errors.load()) +
              " bytesRx=" + std::to_string(g_total_bytes_rx.load()) +
              " bytesTx=" + std::to_string(g_total_bytes_tx.load()));

    if (g_log_file.is_open()) g_log_file.close();
    DeleteCriticalSection(&g_log_cs);
    WSACleanup();
    return 0;
}
