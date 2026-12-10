// Журнал операцій (частина студента 4). Кожен процес пише власний CSV-файл.
#pragma once

#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

class Logger {
public:
    bool open(const std::string& dir, const std::string& file, const std::string& role) {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        out_.open(dir + "/" + file, std::ios::trunc | std::ios::binary);
        role_ = role;
        if (out_) out_ << "time,pid,role,client_id,request_or_event,operation,result\n" << std::flush;
        return static_cast<bool>(out_);
    }

    // Викликається з різних потоків, тому запис захищений mutex.
    void log(const std::string& client, const std::string& request,
             const std::string& operation, const std::string& result) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        char when[32];
        std::snprintf(when, sizeof(when), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
                      t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        std::lock_guard<std::mutex> lock(mutex_);
        if (!out_) return;
        out_ << when << ',' << GetCurrentProcessId() << ',' << role_ << ',' << field(client) << ','
             << field(request) << ',' << field(operation) << ',' << field(result) << '\n'
             << std::flush;
    }

    // Екранування поля CSV: лапки подвоюються.
    static std::string field(const std::string& s) {
        if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
        std::string out = "\"";
        for (char c : s) {
            if (c == '"') out += '"';
            out += c;
        }
        return out + "\"";
    }

private:
    std::ofstream out_;
    std::string role_;
    std::mutex mutex_;
};
