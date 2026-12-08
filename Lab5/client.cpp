#include "protocol.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace lab5;

struct ClientConfig {
    std::string host = "127.0.0.1";
    uint16_t port = 20074;
    uint32_t client_id = 1;
    DWORD timeout_ms = 5000;
    uint32_t array_size = 1000;
    uint32_t requests = 10;
    uint32_t seed = 8178;
    int32_t value_min = -1000;
    int32_t value_max = 1000;
    std::string csv_path = "";
    std::string config_name = "";
    int run_id = 1;
    std::string log_path = "";
    bool verbose = false;
    bool test_errors = false;
};

static std::ofstream g_log_file;
static bool g_verbose = false;

static void log_event(uint32_t client_id, const std::string& line) {
    std::string full = "[" + current_timestamp() + "] CLIENT id=" + std::to_string(client_id) + " " + line;
    if (g_verbose) {
        std::cout << full << "\n";
    }
    if (g_log_file.is_open()) {
        g_log_file << full << "\n";
    }
}

static uint32_t count_duplicates_sorted(const std::vector<int32_t>& sorted_arr) {
    if (sorted_arr.size() < 2) return 0;
    uint32_t dups = 0;
    for (size_t i = 1; i < sorted_arr.size(); ++i) {
        if (sorted_arr[i] == sorted_arr[i - 1]) ++dups;
    }
    return dups;
}

static SOCKET connect_to_server(const ClientConfig& cfg, double& connect_ms, int& out_err) {
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);

    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        out_err = WSAGetLastError();
        std::cerr << "[ERROR] socket() failed: code=" << out_err << " (" << wsa_error_text(out_err) << ")\n";
        return INVALID_SOCKET;
    }

    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&cfg.timeout_ms), sizeof(cfg.timeout_ms));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&cfg.timeout_ms), sizeof(cfg.timeout_ms));
    BOOL nodelay = TRUE;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(cfg.port);
    if (inet_pton(AF_INET, cfg.host.c_str(), &addr.sin_addr) != 1) {
        out_err = WSAEINVAL;
        closesocket(sock);
        return INVALID_SOCKET;
    }

    QueryPerformanceCounter(&t0);
    int res = connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    QueryPerformanceCounter(&t1);
    connect_ms = qpc_diff_ms(t0, t1, freq);

    if (res == SOCKET_ERROR) {
        out_err = WSAGetLastError();
        log_event(cfg.client_id, "CONNECT_FAILED host=" + cfg.host + ":" + std::to_string(cfg.port) +
                  " func=connect wsaErr=" + std::to_string(out_err) + " desc=\"" + wsa_error_text(out_err) + "\"");
        closesocket(sock);
        return INVALID_SOCKET;
    }

    out_err = 0;
    log_event(cfg.client_id, "CONNECTED host=" + cfg.host + ":" + std::to_string(cfg.port) +
              " connectMs=" + std::to_string(connect_ms));
    return sock;
}

static int run_error_tests(const ClientConfig& cfg) {
    std::cout << "=== Protocol Error & Edge-Case Tests ===\n";
    int passed = 0;
    int total = 0;

    auto expect_server_error = [&](const std::string& name, const std::vector<uint8_t>& payload, uint32_t expected_status) {
        ++total;
        double conn_ms = 0.0;
        int wsa_err = 0;
        SOCKET sock = connect_to_server(cfg, conn_ms, wsa_err);
        if (sock == INVALID_SOCKET) {
            std::cout << "[FAIL] " << name << ": cannot connect (err=" << wsa_err << ")\n";
            return;
        }
        size_t tx = 0, rx = 0;
        IoResult sr = send_frame(sock, payload, wsa_err, tx);
        std::vector<uint8_t> resp;
        uint32_t raw_len = 0;
        IoResult rr = recv_frame(sock, resp, wsa_err, rx, raw_len);
        shutdown(sock, SD_BOTH);
        closesocket(sock);

        if (sr == IoResult::OK && rr == IoResult::OK && resp.size() >= HEADER_SIZE) {
            MessageHeader rh = deserialize_header(resp.data());
            std::string err_str(reinterpret_cast<const char*>(resp.data() + HEADER_SIZE), resp.size() - HEADER_SIZE);
            if (rh.msg_type == MSG_ERROR && rh.status_code == expected_status) {
                ++passed;
                std::cout << "[PASS] " << name << " -> status=" << status_name(rh.status_code)
                          << " msg=\"" << err_str << "\"\n";
                return;
            }
            std::cout << "[FAIL] " << name << " -> unexpected type=" << rh.msg_type
                      << " status=" << status_name(rh.status_code) << "\n";
        } else {
            std::cout << "[FAIL] " << name << " -> I/O failure\n";
        }
    };

    // 1. Unknown command type
    {
        MessageHeader h;
        h.version = PROTOCOL_VERSION;
        h.msg_type = 99;
        h.request_id = 101;
        h.sender_id = cfg.client_id;
        expect_server_error("Unknown command (type=99)", serialize_header(h), STATUS_ERR_UNKNOWN_TYPE);
    }

    // 2. Unsupported protocol version
    {
        MessageHeader h;
        h.version = 2;
        h.msg_type = MSG_SORT_REQUEST;
        h.request_id = 102;
        h.sender_id = cfg.client_id;
        h.element_count = 5;
        expect_server_error("Unsupported version (v=2)", serialize_header(h), STATUS_ERR_VERSION);
    }

    // 3. Oversized array (> 5000 elements)
    {
        MessageHeader h;
        h.version = PROTOCOL_VERSION;
        h.msg_type = MSG_SORT_REQUEST;
        h.request_id = 103;
        h.sender_id = cfg.client_id;
        h.element_count = 5001;
        expect_server_error("Array too large (N=5001)", serialize_header(h), STATUS_ERR_TOO_LARGE);
    }

    // 4. Empty array (N=0)
    {
        MessageHeader h;
        h.version = PROTOCOL_VERSION;
        h.msg_type = MSG_SORT_REQUEST;
        h.request_id = 104;
        h.sender_id = cfg.client_id;
        h.element_count = 0;
        expect_server_error("Empty array (N=0)", serialize_header(h), STATUS_ERR_EMPTY_ARRAY);
    }

    // 5. Payload length mismatch (header says 10 elements, body has 3)
    {
        MessageHeader h;
        h.version = PROTOCOL_VERSION;
        h.msg_type = MSG_SORT_REQUEST;
        h.request_id = 105;
        h.sender_id = cfg.client_id;
        h.element_count = 10;
        std::vector<int32_t> short_arr = {1, 2, 3};
        expect_server_error("Payload length mismatch", build_array_payload(h, short_arr), STATUS_ERR_INVALID_LEN);
    }

    // 6. Unreachable port (connection refused)
    {
        ++total;
        ClientConfig bad_cfg = cfg;
        bad_cfg.port = static_cast<uint16_t>(cfg.port + 111);
        double conn_ms = 0.0;
        int wsa_err = 0;
        SOCKET sock = connect_to_server(bad_cfg, conn_ms, wsa_err);
        if (sock == INVALID_SOCKET && (wsa_err == WSAECONNREFUSED || wsa_err == WSAETIMEDOUT)) {
            ++passed;
            std::cout << "[PASS] Unreachable port -> wsaErr=" << wsa_err
                      << " (" << wsa_error_text(wsa_err) << ")\n";
        } else {
            if (sock != INVALID_SOCKET) closesocket(sock);
            std::cout << "[FAIL] Unreachable port did not fail as expected\n";
        }
    }

    std::cout << "Error tests passed: " << passed << "/" << total << "\n";
    return (passed == total) ? 0 : 1;
}

static void print_usage() {
    std::cout << "Usage: client.exe [options]\n"
              << "  --host <ip>          Server IPv4 address (default: 127.0.0.1)\n"
              << "  --port <port>        Server TCP port (default: 20074)\n"
              << "  --id <n>             Client identifier (default: 1)\n"
              << "  --timeout <ms>       Socket timeout in ms (default: 5000)\n"
              << "  --size <n>           Array size 1..5000 (default: 1000)\n"
              << "  --requests <n>       Number of sort requests (default: 10)\n"
              << "  --seed <n>           PRNG seed (default: 8178)\n"
              << "  --csv <file>         Append run summary to CSV\n"
              << "  --config-name <str>  Label for CSV row\n"
              << "  --run <n>            Run index for CSV row\n"
              << "  --log <file>         Log file path\n"
              << "  --test-errors        Run protocol error test suite\n"
              << "  --verbose            Print logs to stdout\n";
}

int main(int argc, char* argv[]) {
    ClientConfig cfg;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) cfg.host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) cfg.port = static_cast<uint16_t>(std::stoi(argv[++i]));
        else if (arg == "--id" && i + 1 < argc) cfg.client_id = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--timeout" && i + 1 < argc) cfg.timeout_ms = static_cast<DWORD>(std::stoul(argv[++i]));
        else if (arg == "--size" && i + 1 < argc) cfg.array_size = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--requests" && i + 1 < argc) cfg.requests = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--seed" && i + 1 < argc) cfg.seed = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--csv" && i + 1 < argc) cfg.csv_path = argv[++i];
        else if (arg == "--config-name" && i + 1 < argc) cfg.config_name = argv[++i];
        else if (arg == "--run" && i + 1 < argc) cfg.run_id = std::stoi(argv[++i]);
        else if (arg == "--log" && i + 1 < argc) cfg.log_path = argv[++i];
        else if (arg == "--test-errors") cfg.test_errors = true;
        else if (arg == "--verbose") cfg.verbose = true;
        else if (arg == "--help" || arg == "-h") { print_usage(); return 0; }
    }

    if (cfg.config_name.empty()) {
        cfg.config_name = "N=" + std::to_string(cfg.array_size);
    }

    g_verbose = cfg.verbose;
    if (!cfg.log_path.empty()) {
        g_log_file.open(cfg.log_path, std::ios::out | std::ios::trunc);
    }

    WSADATA wsa_data;
    int wsa_res = WSAStartup(MAKEWORD(2, 2), &wsa_data);
    if (wsa_res != 0) {
        std::cerr << "[ERROR] WSAStartup() failed: code=" << wsa_res
                  << " (" << wsa_error_text(wsa_res) << ")\n";
        return 1;
    }

    if (cfg.test_errors) {
        int rc = run_error_tests(cfg);
        if (g_log_file.is_open()) g_log_file.close();
        WSACleanup();
        return rc;
    }

    LARGE_INTEGER freq, total_t0, total_t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&total_t0);

    double connect_ms = 0.0;
    int wsa_err = 0;
    SOCKET sock = connect_to_server(cfg, connect_ms, wsa_err);
    if (sock == INVALID_SOCKET) {
        std::cerr << "[ERROR] Could not connect to " << cfg.host << ":" << cfg.port
                  << " (wsaErr=" << wsa_err << ": " << wsa_error_text(wsa_err) << ")\n";
        if (g_log_file.is_open()) g_log_file.close();
        WSACleanup();
        return 1;
    }

    std::mt19937 rng(cfg.seed + cfg.client_id * 31u);
    std::uniform_int_distribution<int32_t> dist(cfg.value_min, cfg.value_max);

    uint32_t sent_count = 0;
    uint32_t recv_count = 0;
    uint32_t ok_count = 0;
    uint32_t err_count = 0;
    uint32_t timeout_count = 0;
    uint64_t total_duplicates = 0;
    size_t total_tx_bytes = 0;
    size_t total_rx_bytes = 0;
    double sum_rtt_ms = 0.0;
    double sum_server_sort_ms = 0.0;
    double sum_local_sort_ms = 0.0;

    for (uint32_t req = 1; req <= cfg.requests; ++req) {
        std::vector<int32_t> data(cfg.array_size);
        for (uint32_t i = 0; i < cfg.array_size; ++i) {
            data[i] = dist(rng);
        }

        // Local reference sort
        std::vector<int32_t> local_sorted = data;
        LARGE_INTEGER ls0, ls1;
        QueryPerformanceCounter(&ls0);
        std::sort(local_sorted.begin(), local_sorted.end());
        uint32_t local_dups = count_duplicates_sorted(local_sorted);
        QueryPerformanceCounter(&ls1);
        sum_local_sort_ms += qpc_diff_ms(ls0, ls1, freq);

        MessageHeader hdr;
        hdr.version = PROTOCOL_VERSION;
        hdr.msg_type = MSG_SORT_REQUEST;
        hdr.request_id = req;
        hdr.sender_id = cfg.client_id;
        hdr.status_code = STATUS_OK;
        hdr.element_count = cfg.array_size;

        auto payload = build_array_payload(hdr, data);

        LARGE_INTEGER r0, r1;
        QueryPerformanceCounter(&r0);
        IoResult sr = send_frame(sock, payload, wsa_err, total_tx_bytes);
        if (sr != IoResult::OK) {
            ++err_count;
            if (sr == IoResult::TIMEOUT) ++timeout_count;
            log_event(cfg.client_id, "SEND_FAIL requestId=" + std::to_string(req) +
                      " wsaErr=" + std::to_string(wsa_err));
            break;
        }
        ++sent_count;

        std::vector<uint8_t> resp_payload;
        uint32_t raw_len = 0;
        IoResult rr = recv_frame(sock, resp_payload, wsa_err, total_rx_bytes, raw_len);
        QueryPerformanceCounter(&r1);

        if (rr != IoResult::OK) {
            ++err_count;
            if (rr == IoResult::TIMEOUT) ++timeout_count;
            log_event(cfg.client_id, "RECV_FAIL requestId=" + std::to_string(req) +
                      " wsaErr=" + std::to_string(wsa_err));
            break;
        }
        ++recv_count;

        if (resp_payload.size() < HEADER_SIZE) {
            ++err_count;
            log_event(cfg.client_id, "PROTO_FAIL requestId=" + std::to_string(req) + " reason=SHORT_HEADER");
            continue;
        }

        MessageHeader rh = deserialize_header(resp_payload.data());
        if (rh.msg_type != MSG_SORT_RESPONSE || rh.status_code != STATUS_OK) {
            ++err_count;
            log_event(cfg.client_id, "SERVER_ERR requestId=" + std::to_string(req) +
                      " status=" + status_name(rh.status_code));
            continue;
        }

        if (rh.element_count != cfg.array_size ||
            resp_payload.size() != HEADER_SIZE + static_cast<size_t>(rh.element_count) * sizeof(int32_t)) {
            ++err_count;
            log_event(cfg.client_id, "VERIFY_FAIL requestId=" + std::to_string(req) + " reason=SIZE_MISMATCH");
            continue;
        }

        std::vector<int32_t> server_sorted(rh.element_count);
        for (uint32_t i = 0; i < rh.element_count; ++i) {
            server_sorted[i] = static_cast<int32_t>(read_u32(resp_payload.data(), HEADER_SIZE + i * sizeof(uint32_t)));
        }

        bool is_sorted_ok = std::is_sorted(server_sorted.begin(), server_sorted.end());
        bool matches_local = (server_sorted == local_sorted);
        bool dups_match = (rh.duplicate_count == local_dups);

        if (!is_sorted_ok || !matches_local || !dups_match) {
            ++err_count;
            log_event(cfg.client_id, "VERIFY_FAIL requestId=" + std::to_string(req) +
                      " sorted=" + std::to_string(is_sorted_ok) +
                      " match=" + std::to_string(matches_local) +
                      " dups=" + std::to_string(dups_match));
            continue;
        }

        double rtt_ms = qpc_diff_ms(r0, r1, freq);
        double srv_ms = static_cast<double>(rh.server_sort_us) / 1000.0;
        sum_rtt_ms += rtt_ms;
        sum_server_sort_ms += srv_ms;
        total_duplicates += rh.duplicate_count;
        ++ok_count;

        log_event(cfg.client_id, "OK requestId=" + std::to_string(req) +
                  " count=" + std::to_string(rh.element_count) +
                  " dups=" + std::to_string(rh.duplicate_count) +
                  " rttMs=" + std::to_string(rtt_ms) +
                  " srvSortMs=" + std::to_string(srv_ms));
    }

    shutdown(sock, SD_BOTH);
    closesocket(sock);

    QueryPerformanceCounter(&total_t1);
    double total_elapsed_ms = qpc_diff_ms(total_t0, total_t1, freq);
    double avg_rtt_ms = (ok_count > 0) ? (sum_rtt_ms / ok_count) : 0.0;
    double avg_srv_ms = (ok_count > 0) ? (sum_server_sort_ms / ok_count) : 0.0;
    double avg_net_ms = std::max(0.0, avg_rtt_ms - avg_srv_ms);
    double avg_local_ms = (cfg.requests > 0) ? (sum_local_sort_ms / cfg.requests) : 0.0;
    double avg_dups = (ok_count > 0) ? (static_cast<double>(total_duplicates) / ok_count) : 0.0;
    size_t total_bytes = total_tx_bytes + total_rx_bytes;
    double throughput_mbs = (sum_rtt_ms > 0.0)
        ? (static_cast<double>(total_bytes) / (1024.0 * 1024.0)) / (sum_rtt_ms / 1000.0)
        : 0.0;

    std::cout << std::fixed << std::setprecision(3)
              << "Config=" << cfg.config_name << " Run=" << cfg.run_id
              << " ClientId=" << cfg.client_id
              << " Size=" << cfg.array_size
              << " Sent=" << sent_count << " Recv=" << recv_count
              << " OK=" << ok_count << " Err=" << err_count << " Timeout=" << timeout_count
              << " ConnectMs=" << connect_ms
              << " TotalMs=" << total_elapsed_ms
              << " AvgRttMs=" << avg_rtt_ms
              << " AvgSrvSortMs=" << avg_srv_ms
              << " AvgNetMs=" << avg_net_ms
              << " AvgLocalSortMs=" << avg_local_ms
              << " AvgDups=" << avg_dups
              << " Bytes=" << total_bytes
              << " ThroughputMBs=" << throughput_mbs << "\n";

    if (!cfg.csv_path.empty()) {
        bool write_header = false;
        {
            std::ifstream check(cfg.csv_path);
            write_header = !check.good() || check.peek() == std::ifstream::traits_type::eof();
        }
        std::ofstream out(cfg.csv_path, std::ios::out | std::ios::app);
        if (write_header) {
            out << "config,run,client_id,size,seed,requests,sent,recv,ok,errors,timeouts,"
                << "connect_ms,total_ms,avg_rtt_ms,avg_srv_sort_ms,avg_net_ms,avg_local_sort_ms,"
                << "avg_duplicates,bytes_sent,bytes_recv,total_bytes,throughput_mbs\n";
        }
        out << std::fixed << std::setprecision(4)
            << cfg.config_name << "," << cfg.run_id << "," << cfg.client_id << ","
            << cfg.array_size << "," << cfg.seed << "," << cfg.requests << ","
            << sent_count << "," << recv_count << "," << ok_count << ","
            << err_count << "," << timeout_count << ","
            << connect_ms << "," << total_elapsed_ms << ","
            << avg_rtt_ms << "," << avg_srv_ms << "," << avg_net_ms << "," << avg_local_ms << ","
            << avg_dups << "," << total_tx_bytes << "," << total_rx_bytes << ","
            << total_bytes << "," << throughput_mbs << "\n";
    }

    if (g_log_file.is_open()) g_log_file.close();
    WSACleanup();
    return (err_count == 0 && ok_count == cfg.requests) ? 0 : 1;
}
