// ChatClient (частина студента 2).
// Головний потік читає команди користувача, другий потік приймає відповіді (RES) та події (EVT).
#include "../common/net.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "../common/logger.h"
#include "../common/protocol.h"

namespace {

std::mutex g_print_mutex;
bool g_pretty = false;  // зрозумілий вивід замість сирих рядків протоколу
bool g_color = false;

// Коди кольорів консолі (ANSI).
const char* const kGreen = "32";
const char* const kRed = "31";
const char* const kCyan = "96";
const char* const kGray = "90";

// Друкують обидва потоки, тому вивід захищений mutex.
void print(const std::string& line, const char* color = nullptr) {
    std::lock_guard<std::mutex> lock(g_print_mutex);
    if (g_color && color) std::cout << "\x1b[" << color << "m" << line << "\x1b[0m" << std::endl;
    else std::cout << line << std::endl;
}

// Пояснення помилки з урахуванням команди, яка її викликала.
std::string friendly_error(const std::string& op, const std::string& code);

std::string describe_error(const std::string& code) {
    if (code == "BAD_REQUEST") return "некоректний запит або аргумент";
    if (code == "UNKNOWN_OP") return "невідома команда";
    if (code == "NOT_FOUND") return "такої кімнати немає (є study і dev)";
    if (code == "CONFLICT") return "дія суперечить членству в кімнаті";
    if (code == "BAD_STATE") return "дія недоступна в поточному стані";
    if (code == "DUPLICATE") return "такий ID уже використано";
    if (code == "HELPER_ERROR") return "служба історії недоступна, результат не підтверджено";
    if (code == "BUSY") return "сервер зайнятий";
    return code;
}

std::string friendly_error(const std::string& op, const std::string& code) {
    if (code == "CONFLICT" && op == "JOIN") return "ви вже в цій кімнаті";
    if (code == "CONFLICT") return "ви не учасник цієї кімнати";
    if (code == "DUPLICATE" && op == "HELLO") return "клієнт з таким ID уже під'єднаний";
    if (code == "DUPLICATE" && op == "SEND") return "повідомлення з таким номером уже є";
    return describe_error(code);
}

class ChatClient {
public:
    ChatClient(SOCKET s, std::string id, Logger& journal)
        : sock_(s), id_(std::move(id)), journal_(journal) {
        receiver_ = std::thread(&ChatClient::receive_loop, this);
    }

    bool connected() const { return connected_; }

    // Надсилає REQ і чекає RES з тим самим номером.
    // Незавершений запит завжди лише один: головний потік чекає тут.
    std::optional<std::vector<std::string>> request(const std::string& op,
                                                    const std::vector<std::string>& args) {
        const std::string rid = std::to_string(++last_id_);
        std::vector<std::string> fields{"REQ", rid, id_, op};
        fields.insert(fields.end(), args.begin(), args.end());
        const std::string line = proto::join(fields) + "\n";
        if (line.size() > proto::kMaxRequest) {
            print("Запит довший за 512 байтів, не надіслано");
            return std::nullopt;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            waiting_for_ = rid;
            waiting_op_ = op;
            reply_.reset();
        }
        journal_.log(id_, rid, op, "SENT");
        if (!connected_ || !net::send_all(sock_, line)) {
            print("Не вдалося надіслати: з'єднання втрачено");
            return std::nullopt;
        }

        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(proto::kTimeoutMs),
                     [this] { return reply_.has_value() || !connected_; });
        waiting_for_.clear();
        if (!reply_) {
            // Стан на сервері невідомий, тому запит не повторюємо автоматично.
            print("Відповіді немає: результат операції " + op + " невідомий");
            journal_.log(id_, rid, op, "UNKNOWN_RESULT");
            return std::nullopt;
        }
        return reply_;
    }

    // Коректне завершення: закрити напрям запису, дочекатися потоку, звільнити сокет.
    void close() {
        shutdown(sock_, SD_SEND);
        if (receiver_.joinable()) receiver_.join();
        closesocket(sock_);
    }

private:
    void receive_loop() {
        net::LineReader reader(sock_, proto::kMaxReply);
        std::string line;
        while (reader.read(line) == net::ReadResult::Line) {
            const std::vector<std::string> f = proto::split(line);
            if (f[0] == "EVT") {
                show_event(line, f);  // подія не є відповіддю на запит
            } else if (f[0] == "RES" && f.size() >= 3) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (f[1] == waiting_for_) {
                    show_reply(line, f);
                    journal_.log(id_, f[1], "RES", f[2] == "OK" ? "OK" : f.back());
                    reply_ = f;
                    cv_.notify_one();
                } else {
                    print(line + "    # відповідь на запит, який уже не очікується");
                }
            } else {
                print("Некоректний рядок від сервера: " + line);
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            connected_ = false;
        }
        cv_.notify_all();
        if (!quitting_) print("З'єднання з сервером втрачено. Натисніть Enter для виходу.");
    }

    // Викликається під mutex_, тому waiting_op_ читати безпечно.
    void show_reply(const std::string& line, const std::vector<std::string>& f) {
        const std::string code = f.size() > 3 ? f[3] : "";
        if (!g_pretty) {
            print(f[2] == "ERR" ? line + "    # помилка: " + describe_error(code) : line);
            return;
        }
        if (f[2] == "ERR") print("  Помилка: " + friendly_error(waiting_op_, code), kRed);
        else if (waiting_op_ == "JOIN") print("  Ви в кімнаті " + code, kGreen);
        else if (waiting_op_ == "LEAVE") print("  Ви вийшли з кімнати " + code, kGreen);
        else if (waiting_op_ == "SEND") print("  Надіслано", kGreen);
        else if (waiting_op_ == "PROBE") print("  Перевірка пройшла: " + code, kGreen);
        else if (waiting_op_ == "QUIT") print("  До побачення", kGray);
        else if (waiting_op_ != "HELLO" && waiting_op_ != "HISTORY") print("  " + line, kGray);
    }

    void show_event(const std::string& line, const std::vector<std::string>& f) {
        std::string text;
        const char* color = kGray;
        if (f.size() == 6 && f[1] == "MESSAGE") {
            text = "[" + f[3] + "] " + f[4] + ": " + f[5];
            color = kCyan;
        } else if (f.size() == 4 && f[1] == "JOIN") text = "[" + f[2] + "] " + f[3] + " приєднався";
        else if (f.size() == 4 && f[1] == "LEAVE") text = "[" + f[2] + "] " + f[3] + " вийшов";
        if (text.empty()) print(line);
        else if (g_pretty) print(text, color);
        else print(line + "    # " + text);
        journal_.log(id_, f.size() > 1 ? f[1] : "?", "EVT", "RECEIVED");
    }

public:
    std::atomic<bool> quitting_{false};

private:
    SOCKET sock_;
    std::string id_;
    Logger& journal_;
    std::thread receiver_;
    std::atomic<bool> connected_{true};
    std::mutex mutex_;  // waiting_for_ та reply_
    std::condition_variable cv_;
    std::string waiting_for_;
    std::string waiting_op_;
    std::optional<std::vector<std::string>> reply_;
    unsigned long long last_id_ = 0;
};

// Читання рядка в UTF-8. З консолі читаємо Unicode (щоб працювала кирилиця).
bool read_input(std::string& line) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (!GetConsoleMode(in, &mode)) {  // вхід перенаправлено з тесту
        if (!std::getline(std::cin, line)) return false;
    } else {
        wchar_t wide[1024];
        DWORD got = 0;
        if (!ReadConsoleW(in, wide, 1024, &got, nullptr) || got == 0) return false;
        int size = WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(got), nullptr, 0, nullptr, nullptr);
        line.assign(static_cast<size_t>(size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(got), line.data(), size, nullptr, nullptr);
    }
    if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    return true;
}

// Відокремлює перше слово; у rest залишається решта рядка.
std::string next_word(std::string& rest) {
    size_t start = rest.find_first_not_of(' ');
    if (start == std::string::npos) {
        rest.clear();
        return "";
    }
    size_t end = rest.find(' ', start);
    std::string word = rest.substr(start, end == std::string::npos ? end : end - start);
    rest = end == std::string::npos ? "" : rest.substr(end + 1);
    return word;
}

const char* kHelp =
    "Команди:\n"
    "  join <room>              увійти в кімнату (study, dev)\n"
    "  leave <room>             вийти з кімнати\n"
    "  send <id> <room> <text>  надіслати повідомлення\n"
    "  history <room>           історія кімнати\n"
    "  probe <token>            перевірка обох IPC\n"
    "  raw <OP;arg;...>         довільний запит (для тесту валідації)\n"
    "  help, quit";

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    int port = 50707;
    std::string id, data = "out";
    bool debug = false, forced_pretty = false;
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (key == "--debug") debug = true;
        else if (key == "--pretty") forced_pretty = true;
        else if (i + 1 >= argc) break;
        else if (key == "--port") port = std::atoi(argv[++i]);
        else if (key == "--id") id = argv[++i];
        else if (key == "--data") data = argv[++i];
    }

    // У вікні консолі показуємо зрозумілий текст; коли вивід читає тест, лишаємо протокол.
    HANDLE console = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD console_mode = 0;
    const bool is_console = GetConsoleMode(console, &console_mode) != 0;
    g_pretty = forced_pretty || (is_console && !debug);
    g_color = g_pretty && is_console &&
              SetConsoleMode(console, console_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
    if (!proto::valid_client_id(id) || port < 1 || port > 65535) {
        std::cerr << "Використання: client --port 50707 --id A|B|C|L1..L10\n";
        return 1;
    }

    net::Winsock winsock;
    if (!winsock.ok) {
        std::cerr << "WSAStartup не виконано\n";
        return 1;
    }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr = net::loopback(static_cast<uint16_t>(port));
    if (s == INVALID_SOCKET || connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        std::cerr << "Не вдалося під'єднатися, код " << WSAGetLastError() << "\n";
        if (s != INVALID_SOCKET) closesocket(s);
        return 1;
    }

    Logger journal;
    journal.open(data, "journal_client_" + id + ".csv", "client");
    ChatClient client(s, id, journal);

    if (!g_pretty) print("CLIENT PID=" + std::to_string(GetCurrentProcessId()) + " ID=" + id);
    auto hello = client.request("HELLO", {});
    if (!hello || (*hello)[2] != "OK") {
        client.quitting_ = true;
        client.close();
        return 1;
    }
    if (g_pretty) {
        print("=== ChatRooms | ви: " + id + " ===", kCyan);
        print("help - список команд", kGray);
    } else {
        print(kHelp);
    }

    std::string line;
    bool quit_sent = false;
    while (client.connected() && read_input(line)) {
        std::string rest = line;
        const std::string cmd = next_word(rest);
        if (!client.connected()) break;
        if (cmd.empty()) continue;

        if (cmd == "join" || cmd == "leave") {
            const std::string room = next_word(rest);
            client.request(cmd == "join" ? "JOIN" : "LEAVE", {room});
        } else if (cmd == "send") {
            const std::string msg_id = next_word(rest);
            const std::string room = next_word(rest);
            if (msg_id.empty() || room.empty() || rest.empty()) print("Формат: send <id> <room> <text>");
            else if (rest.find(';') != std::string::npos) print("Символ ';' у тексті заборонений");
            else client.request("SEND", {msg_id, room, rest});
        } else if (cmd == "history") {
            auto r = client.request("HISTORY", {next_word(rest)});
            // RES;id;OK;count;msg_id;sender;text;...
            if (g_pretty && r && (*r)[2] == "OK" && r->size() >= 4)
                print((*r)[3] == "0" ? "  Історія порожня" : "  Історія:", kGray);
            if (r && (*r)[2] == "OK" && r->size() >= 4)
                for (size_t i = 4; i + 2 < r->size(); i += 3)
                    print("    " + (*r)[i] + "  " + (*r)[i + 1] + ": " + (*r)[i + 2]);
        } else if (cmd == "probe") {
            client.request("PROBE", {next_word(rest)});
        } else if (cmd == "raw") {
            std::vector<std::string> fields = proto::split(rest);
            const std::string op = fields.front();
            fields.erase(fields.begin());
            client.request(op, fields);
        } else if (cmd == "help") {
            print(kHelp);
        } else if (cmd == "quit") {
            client.quitting_ = true;
            client.request("QUIT", {});
            quit_sent = true;
            break;
        } else {
            print("Невідома команда, введіть help");
        }
    }

    // Кінець вводу без quit також завершує сеанс коректно.
    if (!quit_sent && client.connected()) {
        client.quitting_ = true;
        client.request("QUIT", {});
    }
    client.close();
    return 0;
}
