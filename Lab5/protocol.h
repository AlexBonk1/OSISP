#pragma once

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <sstream>
#include <iomanip>

namespace lab5 {

constexpr uint16_t PROTOCOL_VERSION = 1;
constexpr uint32_t MAX_FRAME_SIZE = 65536;
constexpr uint32_t MAX_ARRAY_ELEMENTS = 5000;
constexpr uint32_t HEADER_SIZE = 28; // 7 * 4 bytes

enum MsgType : uint16_t {
    MSG_SORT_REQUEST  = 1,
    MSG_SORT_RESPONSE = 2,
    MSG_ERROR         = 3,
    MSG_PING          = 4,
    MSG_PONG          = 5
};

enum StatusCode : uint32_t {
    STATUS_OK                = 0,
    STATUS_ERR_VERSION       = 1,
    STATUS_ERR_UNKNOWN_TYPE  = 2,
    STATUS_ERR_TOO_LARGE     = 3,
    STATUS_ERR_INVALID_LEN   = 4,
    STATUS_ERR_EMPTY_ARRAY   = 5,
    STATUS_ERR_INTERNAL      = 6
};

struct MessageHeader {
    uint16_t version = PROTOCOL_VERSION;
    uint16_t msg_type = 0;
    uint32_t request_id = 0;
    uint32_t sender_id = 0;
    uint32_t status_code = STATUS_OK;
    uint32_t element_count = 0;
    uint32_t duplicate_count = 0;
    uint32_t server_sort_us = 0;
};

inline std::string current_timestamp() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u.%03u",
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return std::string(buf);
}

inline std::string wsa_error_text(int err) {
    char* msg_buf = nullptr;
    DWORD len = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        static_cast<DWORD>(err),
        MAKELANGID(LANG_ENGLISH, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&msg_buf),
        0,
        nullptr);
    std::string result;
    if (len > 0 && msg_buf != nullptr) {
        result.assign(msg_buf, len);
        while (!result.empty() && (result.back() == '\r' || result.back() == '\n')) {
            result.pop_back();
        }
        LocalFree(msg_buf);
    } else {
        result = "Unknown Winsock error";
    }
    return result;
}

inline const char* status_name(uint32_t code) {
    switch (code) {
        case STATUS_OK:               return "OK";
        case STATUS_ERR_VERSION:      return "ERR_INVALID_VERSION";
        case STATUS_ERR_UNKNOWN_TYPE: return "ERR_UNKNOWN_TYPE";
        case STATUS_ERR_TOO_LARGE:    return "ERR_ARRAY_TOO_LARGE";
        case STATUS_ERR_INVALID_LEN:  return "ERR_INVALID_LENGTH";
        case STATUS_ERR_EMPTY_ARRAY:  return "ERR_EMPTY_ARRAY";
        case STATUS_ERR_INTERNAL:     return "ERR_INTERNAL";
        default:                      return "ERR_UNKNOWN";
    }
}

inline void write_u16(std::vector<uint8_t>& buf, size_t offset, uint16_t val) {
    uint16_t net = htons(val);
    std::memcpy(buf.data() + offset, &net, sizeof(net));
}

inline void write_u32(std::vector<uint8_t>& buf, size_t offset, uint32_t val) {
    uint32_t net = htonl(val);
    std::memcpy(buf.data() + offset, &net, sizeof(net));
}

inline uint16_t read_u16(const uint8_t* data, size_t offset) {
    uint16_t net = 0;
    std::memcpy(&net, data + offset, sizeof(net));
    return ntohs(net);
}

inline uint32_t read_u32(const uint8_t* data, size_t offset) {
    uint32_t net = 0;
    std::memcpy(&net, data + offset, sizeof(net));
    return ntohl(net);
}

inline std::vector<uint8_t> serialize_header(const MessageHeader& h) {
    std::vector<uint8_t> out(HEADER_SIZE);
    write_u16(out, 0, h.version);
    write_u16(out, 2, h.msg_type);
    write_u32(out, 4, h.request_id);
    write_u32(out, 8, h.sender_id);
    write_u32(out, 12, h.status_code);
    write_u32(out, 16, h.element_count);
    write_u32(out, 20, h.duplicate_count);
    write_u32(out, 24, h.server_sort_us);
    return out;
}

inline MessageHeader deserialize_header(const uint8_t* data) {
    MessageHeader h;
    h.version         = read_u16(data, 0);
    h.msg_type        = read_u16(data, 2);
    h.request_id      = read_u32(data, 4);
    h.sender_id       = read_u32(data, 8);
    h.status_code     = read_u32(data, 12);
    h.element_count   = read_u32(data, 16);
    h.duplicate_count = read_u32(data, 20);
    h.server_sort_us  = read_u32(data, 24);
    return h;
}

inline std::vector<uint8_t> build_array_payload(const MessageHeader& h, const std::vector<int32_t>& arr) {
    std::vector<uint8_t> payload(HEADER_SIZE + arr.size() * sizeof(int32_t));
    auto hdr = serialize_header(h);
    std::memcpy(payload.data(), hdr.data(), HEADER_SIZE);
    for (size_t i = 0; i < arr.size(); ++i) {
        uint32_t u = static_cast<uint32_t>(arr[i]);
        write_u32(payload, HEADER_SIZE + i * sizeof(uint32_t), u);
    }
    return payload;
}

inline std::vector<uint8_t> build_error_payload(const MessageHeader& h, const std::string& msg) {
    std::vector<uint8_t> payload(HEADER_SIZE + msg.size());
    auto hdr = serialize_header(h);
    std::memcpy(payload.data(), hdr.data(), HEADER_SIZE);
    if (!msg.empty()) {
        std::memcpy(payload.data() + HEADER_SIZE, msg.data(), msg.size());
    }
    return payload;
}

enum class IoResult {
    OK,
    CLOSED,
    TIMEOUT,
    ERR,
    TOO_LARGE
};

inline IoResult send_all(SOCKET sock, const uint8_t* data, size_t len, int& wsa_err, size_t& bytes_sent) {
    size_t total = 0;
    wsa_err = 0;
    while (total < len) {
        int chunk = static_cast<int>(len - total);
        int n = send(sock, reinterpret_cast<const char*>(data + total), chunk, 0);
        if (n == SOCKET_ERROR) {
            wsa_err = WSAGetLastError();
            bytes_sent += total;
            return (wsa_err == WSAETIMEDOUT) ? IoResult::TIMEOUT : IoResult::ERR;
        }
        if (n == 0) {
            bytes_sent += total;
            return IoResult::CLOSED;
        }
        total += static_cast<size_t>(n);
    }
    bytes_sent += total;
    return IoResult::OK;
}

inline IoResult recv_all(SOCKET sock, uint8_t* data, size_t len, int& wsa_err, size_t& bytes_recv) {
    size_t total = 0;
    wsa_err = 0;
    while (total < len) {
        int chunk = static_cast<int>(len - total);
        int n = recv(sock, reinterpret_cast<char*>(data + total), chunk, 0);
        if (n == SOCKET_ERROR) {
            wsa_err = WSAGetLastError();
            bytes_recv += total;
            return (wsa_err == WSAETIMEDOUT) ? IoResult::TIMEOUT : IoResult::ERR;
        }
        if (n == 0) {
            bytes_recv += total;
            return IoResult::CLOSED;
        }
        total += static_cast<size_t>(n);
    }
    bytes_recv += total;
    return IoResult::OK;
}

inline IoResult send_frame(SOCKET sock, const std::vector<uint8_t>& payload, int& wsa_err, size_t& bytes_sent) {
    if (payload.size() > MAX_FRAME_SIZE) {
        wsa_err = 0;
        return IoResult::TOO_LARGE;
    }
    uint32_t net_len = htonl(static_cast<uint32_t>(payload.size()));
    IoResult r = send_all(sock, reinterpret_cast<const uint8_t*>(&net_len), sizeof(net_len), wsa_err, bytes_sent);
    if (r != IoResult::OK) return r;
    if (!payload.empty()) {
        r = send_all(sock, payload.data(), payload.size(), wsa_err, bytes_sent);
    }
    return r;
}

inline IoResult recv_frame(SOCKET sock, std::vector<uint8_t>& payload, int& wsa_err, size_t& bytes_recv, uint32_t& raw_len) {
    uint32_t net_len = 0;
    raw_len = 0;
    IoResult r = recv_all(sock, reinterpret_cast<uint8_t*>(&net_len), sizeof(net_len), wsa_err, bytes_recv);
    if (r != IoResult::OK) return r;

    raw_len = ntohl(net_len);
    if (raw_len == 0 || raw_len > MAX_FRAME_SIZE) {
        return IoResult::TOO_LARGE;
    }
    payload.resize(raw_len);
    return recv_all(sock, payload.data(), raw_len, wsa_err, bytes_recv);
}

inline double qpc_diff_ms(const LARGE_INTEGER& start, const LARGE_INTEGER& end, const LARGE_INTEGER& freq) {
    return static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

inline double qpc_diff_us(const LARGE_INTEGER& start, const LARGE_INTEGER& end, const LARGE_INTEGER& freq) {
    return static_cast<double>(end.QuadPart - start.QuadPart) * 1000000.0 / static_cast<double>(freq.QuadPart);
}

} // namespace lab5
