// Тестовий клієнт T7 (частина студента 4): N з'єднань, по 50 PROBE, RTT, CPU та RAM сервера.
#include "../common/net.h"
#include <psapi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "../common/protocol.h"

#pragma comment(lib, "Psapi.lib")

using Clock = std::chrono::steady_clock;  // монотонний годинник

namespace {

struct Stats {
    int ok = 0, errors = 0;
    double rtt_sum_ms = 0;
};

// Час CPU процесу (user + kernel) у мілісекундах.
double cpu_ms(HANDLE process) {
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
    auto value = [](FILETIME f) {
        return (static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime;
    };
    return static_cast<double>(value(kernel) + value(user)) / 10000.0;  // одиниці по 100 нс
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    int port = 50707, clients = 1, requests = 50;
    DWORD server_pid = 0;
    std::string data = "out";
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string key = argv[i];
        if (key == "--port") port = std::atoi(argv[i + 1]);
        else if (key == "--clients") clients = std::atoi(argv[i + 1]);
        else if (key == "--requests") requests = std::atoi(argv[i + 1]);
        else if (key == "--server-pid") server_pid = static_cast<DWORD>(std::atoi(argv[i + 1]));
        else if (key == "--data") data = argv[i + 1];
    }
    if (clients < 1 || clients > 10 || requests < 1 || server_pid == 0) {
        std::cerr << "Використання: loadtest --port 50707 --clients 1..10 --server-pid PID\n";
        return 1;
    }
    HANDLE server = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, server_pid);
    net::Winsock winsock;
    if (!server || !winsock.ok) {
        std::cerr << "Не вдалося відкрити процес сервера або Winsock\n";
        return 1;
    }

    std::vector<Stats> stats(clients);
    std::vector<std::thread> threads;
    std::atomic<int> ready{0}, finished{0};
    std::atomic<bool> go{false}, release{false};

    for (int c = 0; c < clients; ++c) {
        threads.emplace_back([&, c] {
            const std::string id = "L" + std::to_string(c + 1);
            Stats& st = stats[c];
            SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            DWORD timeout = proto::kTimeoutMs;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&timeout), sizeof(timeout));
            sockaddr_in addr = net::loopback(static_cast<uint16_t>(port));
            net::LineReader reader(s, proto::kMaxReply);
            std::string line;
            bool alive = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
                         net::send_all(s, "REQ;1;" + id + ";HELLO\n") &&
                         reader.read(line) == net::ReadResult::Line && line.rfind("RES;1;OK", 0) == 0;
            ++ready;
            while (!go) std::this_thread::yield();

            for (int i = 0; i < requests; ++i) {
                const std::string rid = std::to_string(i + 2);
                const std::string token = id + "-" + std::to_string(i);
                const auto start = Clock::now();
                alive = alive && net::send_all(s, "REQ;" + rid + ";" + id + ";PROBE;" + token + "\n") &&
                        reader.read(line) == net::ReadResult::Line;
                if (alive && line == "RES;" + rid + ";OK;" + token) {
                    st.rtt_sum_ms += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
                    ++st.ok;
                } else {
                    ++st.errors;
                }
            }
            ++finished;
            while (!release) Sleep(1);  // не відключатися, доки не виміряно пам'ять
            if (alive && net::send_all(s, "REQ;" + std::to_string(requests + 2) + ";" + id + ";QUIT\n"))
                reader.read(line);
            closesocket(s);
        });
    }

    while (ready < clients) Sleep(1);  // усі під'єдналися, HELLO не враховуємо
    const double cpu_start = cpu_ms(server);
    const auto start = Clock::now();
    go = true;
    while (finished < clients) Sleep(1);
    const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
    const double cpu = cpu_ms(server) - cpu_start;
    PROCESS_MEMORY_COUNTERS memory{};
    GetProcessMemoryInfo(server, &memory, sizeof(memory));
    release = true;
    for (auto& t : threads) t.join();
    CloseHandle(server);

    Stats total;
    for (const Stats& st : stats) {
        total.ok += st.ok;
        total.errors += st.errors;
        total.rtt_sum_ms += st.rtt_sum_ms;
    }
    const double rtt = total.ok ? total.rtt_sum_ms / total.ok : 0;
    const double rate = seconds > 0 ? total.ok / seconds : 0;
    const double percent = seconds > 0 ? 100.0 * cpu / (seconds * 1000.0) : 0;
    const size_t ram_kb = memory.WorkingSetSize / 1024;

    char row[256];
    std::snprintf(row, sizeof(row), "%d,%d,%d,%.4f,%.4f,%.0f,%.3f,%zu,%.1f", clients, total.ok,
                  total.errors, seconds, rtt, rate, cpu, ram_kb, percent);
    const std::string file = data + "/t7_results.csv";
    std::filesystem::create_directories(data);
    const bool fresh = !std::filesystem::exists(file);
    std::ofstream out(file, std::ios::app);
    const char* header = "N,S,E,T_s,RTT_ms,req_per_s,CPU_ms,RAM_KB,CPU_percent";
    if (fresh) out << header << '\n';
    out << row << '\n';
    std::cout << header << '\n' << row << std::endl;
    return total.errors ? 1 : 0;
}
