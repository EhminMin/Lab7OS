// ChatServer (частина студента 1).
// Потік на кожне з'єднання читає запити; окремий потік-писач надсилає з черги.
#include "../common/net.h"

#include <condition_variable>
#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../common/logger.h"
#include "../common/protocol.h"
#include "history_link.h"

namespace {

constexpr size_t kMaxQueue = 64;  // межа черги повільного клієнта

// Одне з'єднання. У сокет пише лише writer_loop, тому повідомлення не перемішуються.
struct Session {
    SOCKET sock = INVALID_SOCKET;
    std::string id;                 // порожній до HELLO
    unsigned long long last_request = 0;

    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::string> queue;
    bool closing = false;

    // Не блокує: лише кладе рядок у чергу.
    bool push(const std::string& line) {
        std::lock_guard<std::mutex> lock(mutex);
        if (closing) return false;
        if (queue.size() >= kMaxQueue) {
            closing = true;
            queue.clear();
            shutdown(sock, SD_BOTH);  // повільного клієнта від'єднуємо
            cv.notify_one();
            return false;
        }
        queue.push_back(line + "\n");
        cv.notify_one();
        return true;
    }

    void close_queue() {
        std::lock_guard<std::mutex> lock(mutex);
        closing = true;
        cv.notify_one();
    }

    void writer_loop() {
        while (true) {
            std::string line;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [this] { return !queue.empty() || closing; });
                if (queue.empty()) return;
                line = queue.front();
                queue.pop_front();
            }
            if (!net::send_all(sock, line)) {  // mutex не утримується під час I/O
                shutdown(sock, SD_BOTH);
                std::lock_guard<std::mutex> lock(mutex);
                closing = true;
                queue.clear();
                return;
            }
        }
    }
};

using SessionPtr = std::shared_ptr<Session>;

class ChatServer {
public:
    ChatServer(HistoryLink& history, Logger& journal) : history_(history), journal_(journal) {}

    void serve(const SessionPtr& s) {
        std::thread writer(&Session::writer_loop, s.get());
        net::LineReader reader(s->sock, proto::kMaxRequest);
        std::string line;
        const char* reason = "DISCONNECT";
        while (true) {
            net::ReadResult r = reader.read(line);
            if (r == net::ReadResult::TooLong) {
                s->push("RES;0;ERR;BAD_REQUEST");
                reason = "TOO_LONG";
                break;
            }
            if (r != net::ReadResult::Line) break;  // EOF або помилка
            if (!handle(s, line)) {
                reason = "QUIT";
                break;
            }
        }
        remove(s, reason);
        s->close_queue();
        writer.join();  // дочекатися відправлення останніх відповідей
        shutdown(s->sock, SD_BOTH);
        closesocket(s->sock);
    }

private:
    // Повертає false, коли з'єднання треба закрити.
    bool handle(const SessionPtr& s, const std::string& line) {
        std::vector<std::string> f = proto::split(line);
        if (f.size() < 4 || f[0] != "REQ" || !proto::valid_token(f[1], 9) ||
            f[1].find_first_not_of("0123456789") != std::string::npos || std::stoull(f[1]) == 0) {
            reply_err(s, "0", "?", "BAD_REQUEST");
            return true;
        }
        const std::string rid = f[1], cid = f[2], op = f[3];
        const std::vector<std::string> args(f.begin() + 4, f.end());

        unsigned long long number = std::stoull(rid);
        if (number <= s->last_request) {
            reply_err(s, rid, op, "DUPLICATE");
            return true;
        }
        s->last_request = number;

        if (op == "HELLO") {
            hello(s, rid, cid, args);
            return true;
        }
        if (s->id.empty()) {
            reply_err(s, rid, op, "BAD_STATE");  // спочатку HELLO
            return true;
        }
        if (cid != s->id) {
            reply_err(s, rid, op, "BAD_REQUEST");
            return true;
        }

        if (op == "JOIN" || op == "LEAVE") {
            membership(s, rid, op, args);
        } else if (op == "SEND") {
            send_message(s, rid, args);
        } else if (op == "HISTORY") {
            history(s, rid, args);
        } else if (op == "PROBE") {
            probe(s, rid, args);
        } else if (op == "QUIT" && args.empty()) {
            reply_ok(s, rid, op, "BYE");
            return false;
        } else {
            reply_err(s, rid, op, op == "QUIT" ? "BAD_REQUEST" : "UNKNOWN_OP");
        }
        return true;
    }

    void hello(const SessionPtr& s, const std::string& rid, const std::string& cid,
               const std::vector<std::string>& args) {
        if (!args.empty() || !proto::valid_client_id(cid)) return reply_err(s, rid, "HELLO", "BAD_REQUEST");
        if (!s->id.empty()) return reply_err(s, rid, "HELLO", "BAD_STATE");
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (clients_.count(cid)) {
                return reply_err(s, rid, "HELLO", "DUPLICATE");
            }
            s->id = cid;
            clients_[cid] = s;
        }
        reply_ok(s, rid, "HELLO", cid);
    }

    void membership(const SessionPtr& s, const std::string& rid, const std::string& op,
                    const std::vector<std::string>& args) {
        if (args.size() != 1) return reply_err(s, rid, op, "BAD_REQUEST");
        const std::string& room = args[0];
        // Перевірка і зміна членства є однією дією під mutex.
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = rooms_.find(room);
        if (it == rooms_.end()) return reply_err(s, rid, op, "NOT_FOUND");
        std::set<std::string>& members = it->second;
        if (op == "JOIN") {
            if (!members.insert(s->id).second) return reply_err(s, rid, op, "CONFLICT");
        } else {
            if (!members.erase(s->id)) return reply_err(s, rid, op, "CONFLICT");
        }
        reply_ok(s, rid, op, room);
        broadcast_locked(room, s->id, "EVT;" + op + ";" + room + ";" + s->id);
    }

    // Порожній рядок означає, що можна продовжувати.
    std::string check_member(const std::string& room, const std::string& id) {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = rooms_.find(room);
        if (it == rooms_.end()) return "NOT_FOUND";
        return it->second.count(id) ? "" : "CONFLICT";
    }

    void send_message(const SessionPtr& s, const std::string& rid, const std::vector<std::string>& args) {
        if (args.size() != 3 || !proto::valid_token(args[0], 16) || !proto::valid_text(args[2]))
            return reply_err(s, rid, "SEND", "BAD_REQUEST");
        const std::string &id = args[0], &room = args[1], &text = args[2];
        std::string error = check_member(room, s->id);
        if (!error.empty()) return reply_err(s, rid, "SEND", error);

        // order_mutex_ гарантує, що порядок доставки збігається з порядком збереження.
        // Спільний стан (state_mutex_) під час очікування служби не заблокований.
        std::lock_guard<std::mutex> order(order_mutex_);
        auto answer = history_.request("APPEND", {id, room, s->id, text});
        if (!answer) return reply_err(s, rid, "SEND", "HELPER_ERROR");
        if ((*answer)[0] != "ACK") {
            bool duplicate = answer->size() > 2 && (*answer)[2] == "DUPLICATE";
            return reply_err(s, rid, "SEND", duplicate ? "DUPLICATE" : "HELPER_ERROR");
        }
        reply_ok(s, rid, "SEND", id);
        std::lock_guard<std::mutex> lock(state_mutex_);
        broadcast_locked(room, s->id, "EVT;MESSAGE;" + id + ";" + room + ";" + s->id + ";" + text);
    }

    void history(const SessionPtr& s, const std::string& rid, const std::vector<std::string>& args) {
        if (args.size() != 1) return reply_err(s, rid, "HISTORY", "BAD_REQUEST");
        std::string error = check_member(args[0], s->id);
        if (!error.empty()) return reply_err(s, rid, "HISTORY", error);
        auto answer = history_.request("GET", {args[0]});
        if (!answer || (*answer)[0] != "HIST" || answer->size() < 3)
            return reply_err(s, rid, "HISTORY", "HELPER_ERROR");
        // HIST;seq;count;... -> RES;rid;OK;count;...
        reply_ok(s, rid, "HISTORY",
                 proto::join(std::vector<std::string>(answer->begin() + 2, answer->end())));
    }

    void probe(const SessionPtr& s, const std::string& rid, const std::vector<std::string>& args) {
        if (args.size() != 1 || !proto::valid_token(args[0], 32))
            return reply_err(s, rid, "PROBE", "BAD_REQUEST");
        auto answer = history_.request("PROBE", {args[0]});
        if (!answer || answer->size() != 3 || (*answer)[0] != "ACK" || (*answer)[2] != args[0])
            return reply_err(s, rid, "PROBE", "HELPER_ERROR");
        reply_ok(s, rid, "PROBE", args[0]);
    }

    // Звільняє ресурси клієнта: ID, членство в кімнатах, сповіщає інших.
    void remove(const SessionPtr& s, const std::string& reason) {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (s->id.empty()) return;
        clients_.erase(s->id);
        for (auto& [room, members] : rooms_)
            if (members.erase(s->id))
                broadcast_locked(room, s->id, "EVT;LEAVE;" + room + ";" + s->id);
        journal_.log(s->id, "-", "CLOSE", reason);
    }

    // Викликати лише під state_mutex_. push() не виконує I/O, тому це безпечно.
    void broadcast_locked(const std::string& room, const std::string& except, const std::string& event) {
        for (const std::string& id : rooms_[room]) {
            if (id == except) continue;
            auto it = clients_.find(id);
            if (it == clients_.end()) continue;
            bool ok = it->second->push(event);
            journal_.log(id, proto::split(event)[1], "EVT " + room, ok ? "QUEUED" : "DROPPED");
        }
    }

    void reply_ok(const SessionPtr& s, const std::string& rid, const std::string& op,
                  const std::string& data) {
        s->push("RES;" + rid + ";OK;" + data);
        journal_.log(s->id, rid, op, "OK");
    }

    void reply_err(const SessionPtr& s, const std::string& rid, const std::string& op,
                   const std::string& code) {
        s->push("RES;" + rid + ";ERR;" + code);
        journal_.log(s->id, rid, op, code);
    }

    HistoryLink& history_;
    Logger& journal_;
    std::mutex state_mutex_;  // clients_ і rooms_
    std::mutex order_mutex_;  // порядок SEND
    std::map<std::string, SessionPtr> clients_;
    std::map<std::string, std::set<std::string>> rooms_{{"study", {}}, {"dev", {}}};
};

HANDLE g_stop = nullptr;

BOOL WINAPI on_ctrl(DWORD) {
    SetEvent(g_stop);
    Sleep(8000);  // даємо main час звільнити ресурси перед закриттям консолі
    return TRUE;
}

std::wstring exe_dir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p = path;
    return p.substr(0, p.find_last_of(L'\\') + 1);
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    int port = 50707;
    std::string data = "out";
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string key = argv[i];
        if (key == "--port") port = std::atoi(argv[i + 1]);
        else if (key == "--data") data = argv[i + 1];
    }
    if (port < 1 || port > 65535) {
        std::cerr << "Некоректний порт\n";
        return 1;
    }

    Logger journal;
    if (!journal.open(data, "journal_server.csv", "server")) {
        std::cerr << "Не вдалося створити журнал\n";
        return 1;
    }

    // Службу запускаємо ДО створення сокетів, щоб вона їх не успадкувала.
    HistoryLink history;
    if (!history.start(exe_dir() + L"history.exe", std::wstring(data.begin(), data.end()))) {
        std::cerr << "Не вдалося запустити history.exe, код " << GetLastError() << "\n";
        history.stop();
        return 1;
    }

    net::Winsock winsock;
    SOCKET listener = winsock.ok ? socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) : INVALID_SOCKET;
    sockaddr_in addr = net::loopback(static_cast<uint16_t>(port));
    BOOL exclusive = TRUE;
    if (listener != INVALID_SOCKET)
        setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<char*>(&exclusive),
                   sizeof(exclusive));
    if (listener == INVALID_SOCKET ||
        bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        listen(listener, 16) == SOCKET_ERROR) {
        std::cerr << "Помилка сокета, код " << WSAGetLastError() << "\n";
        if (listener != INVALID_SOCKET) closesocket(listener);
        history.stop();
        return 1;
    }

    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(on_ctrl, TRUE);

    std::cout << "SERVER PID=" << GetCurrentProcessId() << " HISTORY PID=" << history.pid()
              << " PORT=" << port << std::endl;
    std::cout << "Для зупинки введіть stop або натисніть Ctrl+C" << std::endl;
    journal.log("", "-", "START", "history_pid=" + std::to_string(history.pid()));

    ChatServer server(history, journal);
    std::mutex sessions_mutex;
    std::vector<std::pair<std::thread, SessionPtr>> sessions;

    std::thread acceptor([&] {
        while (true) {
            SOCKET client = accept(listener, nullptr, nullptr);
            if (client == INVALID_SOCKET) break;  // listener закрито при зупинці
            DWORD send_timeout = 5000;
            setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<char*>(&send_timeout),
                       sizeof(send_timeout));
            auto session = std::make_shared<Session>();
            session->sock = client;
            std::lock_guard<std::mutex> lock(sessions_mutex);
            sessions.emplace_back(std::thread([&server, session] { server.serve(session); }), session);
        }
    });

    std::thread console([] {
        std::string command;
        while (std::getline(std::cin, command))
            if (command == "stop") {
                SetEvent(g_stop);
                break;
            }
    });
    console.detach();  // може залишатися заблокованим на вводі

    WaitForSingleObject(g_stop, INFINITE);

    closesocket(listener);
    acceptor.join();
    for (auto& [thread, session] : sessions) {
        shutdown(session->sock, SD_BOTH);  // для вже закритих сокетів виклик просто поверне помилку
        thread.join();
    }
    history.stop();
    journal.log("", "-", "STOP", "OK");
    std::cout << "Сервер зупинено" << std::endl;
    return 0;
}
