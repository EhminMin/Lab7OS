// Спільні функції для TCP: ініціалізація Winsock, повна передача, виділення рядків з потоку.
#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdint>
#include <string>

#pragma comment(lib, "Ws2_32.lib")

namespace net {

// Кожному вдалому WSAStartup відповідає WSACleanup.
struct Winsock {
    bool ok;
    Winsock() {
        WSADATA data{};
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~Winsock() {
        if (ok) WSACleanup();
    }
};

inline sockaddr_in loopback(uint16_t port) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);  // мережевий порядок байтів
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    return addr;
}

// send() може передати лише частину даних, тому повторюємо до кінця.
inline bool send_all(SOCKET s, const std::string& data) {
    const char* p = data.data();
    int left = static_cast<int>(data.size());
    while (left > 0) {
        int n = send(s, p, left, 0);
        if (n == SOCKET_ERROR || n == 0) return false;
        p += n;
        left -= n;
    }
    return true;
}

enum class ReadResult { Line, Closed, Error, TooLong };

// TCP є потоком байтів: накопичуємо дані та віддаємо по одному рядку (до LF).
class LineReader {
public:
    LineReader(SOCKET s, size_t max_len) : sock_(s), max_len_(max_len) {}

    ReadResult read(std::string& line) {
        while (true) {
            size_t pos = buf_.find('\n');
            if (pos != std::string::npos) {
                if (pos + 1 > max_len_) return ReadResult::TooLong;
                line = buf_.substr(0, pos);
                buf_.erase(0, pos + 1);  // залишок належить наступному повідомленню
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return ReadResult::Line;
            }
            if (buf_.size() >= max_len_) return ReadResult::TooLong;
            char chunk[1024];
            int n = recv(sock_, chunk, sizeof(chunk), 0);
            if (n == 0) return ReadResult::Closed;  // інша сторона закрила з'єднання
            if (n == SOCKET_ERROR) return ReadResult::Error;
            buf_.append(chunk, static_cast<size_t>(n));
        }
    }

private:
    SOCKET sock_;
    size_t max_len_;
    std::string buf_;
};

}  // namespace net
