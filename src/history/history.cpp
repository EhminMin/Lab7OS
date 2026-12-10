#include <windows.h>

#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../common/logger.h"
#include "../common/protocol.h"

namespace {

struct Message {
    std::string id, sender, text;
};

// WriteFile також може записати лише частину даних.
bool write_line(HANDLE h, std::string line) {
    line += '\n';
    const char* p = line.data();
    DWORD left = static_cast<DWORD>(line.size());
    while (left > 0) {
        DWORD sent = 0;
        if (!WriteFile(h, p, left, &sent, nullptr) || sent == 0) return false;
        p += sent;
        left -= sent;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "out";
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);

    Logger journal;
    journal.open(dir, "journal_history.csv", "history");

    std::ofstream csv(dir + "/history.csv", std::ios::trunc | std::ios::binary);
    if (!csv) return 2;
    csv << "message_id,room,sender,text\n" << std::flush;

    std::map<std::string, std::vector<Message>> rooms;
    std::set<std::string> ids;

    write_line(out, "READY;" + std::to_string(GetCurrentProcessId()));
    journal.log("", "", "START", "OK");

    std::string buffer;
    while (true) {
        size_t pos = buffer.find('\n');
        if (pos == std::string::npos) {
            char chunk[1024];
            DWORD got = 0;
            if (!ReadFile(in, chunk, sizeof(chunk), &got, nullptr) || got == 0) break;
            buffer.append(chunk, got);
            continue;
        }
        const std::string line = buffer.substr(0, pos);
        buffer.erase(0, pos + 1);

        const std::vector<std::string> f = proto::split(line);
        if (f[0] == "END") break;
        if (f.size() < 3) continue;
        const std::string& seq = f[1];
        std::string reply;

        if (f[0] == "APPEND" && f.size() == 6) {
            const std::string &id = f[2], &room = f[3], &sender = f[4], &text = f[5];
            if (ids.count(id)) {
                reply = "ERR;" + seq + ";DUPLICATE";
            } else {
                csv << Logger::field(id) << ',' << Logger::field(room) << ','
                    << Logger::field(sender) << ',' << Logger::field(text) << '\n'
                    << std::flush;
                if (!csv) {
                    reply = "ERR;" + seq + ";IO";
                } else {
                    ids.insert(id);
                    rooms[room].push_back({id, sender, text});
                    reply = "ACK;" + seq;  // підтверджуємо тільки після запису у файл
                }
            }
            journal.log(sender, id, "APPEND", reply.substr(0, 3));
        } else if (f[0] == "GET") {
            const std::vector<Message>& list = rooms[f[2]];
            size_t first = list.size() > proto::kHistoryLimit ? list.size() - proto::kHistoryLimit : 0;
            reply = "HIST;" + seq + ";" + std::to_string(list.size() - first);
            for (size_t i = first; i < list.size(); ++i)
                reply += ";" + list[i].id + ";" + list[i].sender + ";" + list[i].text;
            journal.log("", seq, "GET " + f[2], "OK");
        } else if (f[0] == "PROBE") {
            reply = "ACK;" + seq + ";" + f[2];
            journal.log("", seq, "PROBE", "OK");
        } else {
            reply = "ERR;" + seq + ";BAD_REQUEST";
        }

        if (!write_line(out, reply)) break;
    }

    journal.log("", "", "STOP", "OK");
    return 0;
}
