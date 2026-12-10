// Спільний контракт протоколу (погоджують усі учасники).
#pragma once

#include <string>
#include <vector>

namespace proto {

constexpr size_t kMaxRequest = 512;    // байтів разом з LF
constexpr size_t kMaxReply = 4096;     // відповідь або подія разом з LF
constexpr size_t kMaxTextChars = 80;   // символів у повідомленні
constexpr size_t kMaxTextBytes = 160;  // щоб історія з 20 записів уміщалась у 4096 байтів
constexpr size_t kHistoryLimit = 20;   // HISTORY повертає останні 20
constexpr int kTimeoutMs = 10000;      // строк очікування відповіді

// Ділить рядок за ';'. Порожні поля зберігаються.
inline std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        size_t pos = line.find(';', start);
        if (pos == std::string::npos) {
            out.push_back(line.substr(start));
            return out;
        }
        out.push_back(line.substr(start, pos - start));
        start = pos + 1;
    }
}

inline std::string join(const std::vector<std::string>& fields) {
    std::string out;
    for (size_t i = 0; i < fields.size(); ++i) {
        if (i) out += ';';
        out += fields[i];
    }
    return out;
}

// Ідентифікатор або token: латинські літери, цифри, '_' та '-'.
inline bool valid_token(const std::string& s, size_t max_len) {
    if (s.empty() || s.size() > max_len) return false;
    for (unsigned char c : s) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

// Дозволені клієнтські мітки: A, B, C, L1..L10.
inline bool valid_client_id(const std::string& s) {
    if (s == "A" || s == "B" || s == "C") return true;
    for (int i = 1; i <= 10; ++i)
        if (s == "L" + std::to_string(i)) return true;
    return false;
}

inline bool valid_text(const std::string& s) {
    if (s.empty() || s.size() > kMaxTextBytes) return false;
    size_t chars = 0;
    for (unsigned char c : s) {
        if (c < 0x20 || c == ';') return false;
        if ((c & 0xC0) != 0x80) ++chars;  // рахуємо символи UTF-8, а не байти
    }
    return chars <= kMaxTextChars;
}

}  // namespace proto
