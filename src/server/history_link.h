// Зв'язок сервера з HistoryService через два анонімні канали (частина студента 3).
#pragma once

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "../common/protocol.h"

class HistoryLink {
public:
    // Створює канали та запускає history.exe з перенаправленими stdin/stdout.
    bool start(const std::wstring& exe, const std::wstring& data_dir) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE child_in = nullptr, child_out = nullptr, child_err = nullptr;
        if (!CreatePipe(&child_in, &to_child_, &sa, 0)) return false;
        if (!CreatePipe(&from_child_, &child_out, &sa, 0)) {
            CloseHandle(child_in);
            return false;
        }
        // Батьківські кінці не повинні успадковуватися, інакше EOF не настане.
        SetHandleInformation(to_child_, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(from_child_, HANDLE_FLAG_INHERIT, 0);
        DuplicateHandle(GetCurrentProcess(), GetStdHandle(STD_ERROR_HANDLE), GetCurrentProcess(),
                        &child_err, 0, TRUE, DUPLICATE_SAME_ACCESS);

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = child_in;
        si.hStdOutput = child_out;
        si.hStdError = child_err;

        std::wstring cmd = L"\"" + exe + L"\" \"" + data_dir + L"\"";
        std::vector<wchar_t> buffer(cmd.begin(), cmd.end());  // змінюваний буфер
        buffer.push_back(L'\0');

        PROCESS_INFORMATION pi{};
        BOOL ok = CreateProcessW(exe.c_str(), buffer.data(), nullptr, nullptr, TRUE, 0, nullptr,
                                 nullptr, &si, &pi);
        // Копії кінців, переданих нащадку, батькові більше не потрібні.
        CloseHandle(child_in);
        CloseHandle(child_out);
        if (child_err) CloseHandle(child_err);
        if (!ok) return false;

        CloseHandle(pi.hThread);
        process_ = pi.hProcess;
        pid_ = pi.dwProcessId;
        reader_ = std::thread(&HistoryLink::read_loop, this);

        std::optional<std::string> ready = wait_line();
        return ready && ready->rfind("READY;", 0) == 0;
    }

    DWORD pid() const { return pid_; }

    // Надсилає запит і чекає відповідь з тим самим seq.
    // Одночасно виконується лише один запит, тому відповіді не перемішуються.
    std::optional<std::vector<std::string>> request(const std::string& op,
                                                    const std::vector<std::string>& args) {
        std::lock_guard<std::mutex> call(call_mutex_);
        if (broken_) return std::nullopt;

        const std::string seq = std::to_string(++seq_);
        std::string line = op + ";" + seq;
        for (const std::string& a : args) line += ";" + a;
        line += '\n';

        if (!write_all(line)) {
            broken_ = true;
            return std::nullopt;
        }
        std::optional<std::string> reply = wait_line();
        if (!reply) {
            broken_ = true;  // тайм-аут або EOF: стан служби невідомий
            return std::nullopt;
        }
        std::vector<std::string> f = proto::split(*reply);
        if (f.size() < 2 || f[1] != seq) {
            broken_ = true;
            return std::nullopt;
        }
        return f;
    }

    void stop() {
        if (to_child_) {
            CloseHandle(to_child_);  // служба отримає EOF і завершиться
            to_child_ = nullptr;
        }
        if (process_) {
            if (WaitForSingleObject(process_, 5000) != WAIT_OBJECT_0) {
                TerminateProcess(process_, 1);  // завершуємо тільки власного нащадка
                WaitForSingleObject(process_, 5000);
            }
            CloseHandle(process_);
            process_ = nullptr;
        }
        if (reader_.joinable()) reader_.join();
        if (from_child_) {
            CloseHandle(from_child_);
            from_child_ = nullptr;
        }
    }

private:
    bool write_all(const std::string& data) {
        const char* p = data.data();
        DWORD left = static_cast<DWORD>(data.size());
        while (left > 0) {
            DWORD sent = 0;
            if (!WriteFile(to_child_, p, left, &sent, nullptr) || sent == 0) return false;
            p += sent;
            left -= sent;
        }
        return true;
    }

    // Єдиний читач каналу. Синхронний ReadFile не має тайм-ауту, тому читання
    // винесене в окремий потік, а тайм-аут забезпечує condition_variable.
    void read_loop() {
        std::string buffer;
        char chunk[4096];
        DWORD got = 0;
        while (ReadFile(from_child_, chunk, sizeof(chunk), &got, nullptr) && got > 0) {
            buffer.append(chunk, got);
            size_t pos;
            while ((pos = buffer.find('\n')) != std::string::npos) {
                {
                    std::lock_guard<std::mutex> lock(queue_mutex_);
                    lines_.push_back(buffer.substr(0, pos));
                }
                buffer.erase(0, pos + 1);
                queue_cv_.notify_one();
            }
        }
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            eof_ = true;
        }
        queue_cv_.notify_all();
    }

    std::optional<std::string> wait_line() {
        std::unique_lock<std::mutex> lock(queue_mutex_);
        bool ready = queue_cv_.wait_for(lock, std::chrono::milliseconds(proto::kTimeoutMs),
                                        [this] { return !lines_.empty() || eof_; });
        if (!ready || lines_.empty()) return std::nullopt;
        std::string line = lines_.front();
        lines_.pop_front();
        return line;
    }

    HANDLE to_child_ = nullptr;
    HANDLE from_child_ = nullptr;
    HANDLE process_ = nullptr;
    DWORD pid_ = 0;
    std::thread reader_;
    std::mutex call_mutex_, queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<std::string> lines_;
    bool eof_ = false;
    bool broken_ = false;
    unsigned long long seq_ = 0;
};
