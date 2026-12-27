#include <qwen_fast.h>
#include <nlohmann/json.hpp>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <unistd.h>

// The private socket is connected to stdin. Frames contain raw token bytes,
// which may split a UTF-8 character. Zero terminates a successful request.
static bool writeAll(const void *data, size_t n) {
    auto p = static_cast<const char *>(data);
    while (n) {
        ssize_t sent = send(STDIN_FILENO, p, n, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR)
            continue;
        if (sent <= 0)
            return false;
        p += sent;
        n -= sent;
    }
    return true;
}
static bool frame(int32_t size) { return writeAll(&size, sizeof size); }
static ssize_t output(void *, const char *bytes, size_t n) {
    if (n && (!frame(static_cast<int32_t>(n)) || !writeAll(bytes, n)))
        _exit(1);
    return n;
}

int main(int argc, char **argv) {
    if (argc != 2 || prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() == 1)
        return 1;
    auto *engine = qwen_fast_init(argv[1]);
    if (!engine)
        return 1;
    cookie_io_functions_t io{};
    io.write = output;
    FILE *out = fopencookie(nullptr, "w", io);
    if (!out || !frame(0))
        return 1;
    std::string line;
    while (std::getline(std::cin, line)) {
        int32_t status = -1;
        try {
            auto request = nlohmann::json::parse(line);
            std::vector<qwen_message> messages;
            for (const auto &m : request.at("messages")) {
                const auto &s = m.at("content").get_ref<const std::string &>();
                if (s.contains('\0'))
                    throw std::invalid_argument("Embedded NUL");
                const auto &role = m.at("role");
                qwen_role r = role == "system"      ? QF_SYSTEM
                              : role == "user"      ? QF_USER
                              : role == "assistant" ? QF_ASSISTANT
                                                    : QF_TOOL;
                messages.push_back({r, s.c_str()});
            }
            status = qwen_fast_generate(engine, messages.data(), messages.size(),
                                        request.at("limit").get<int>(), out);
        } catch (const std::exception &) {
        }
        if (!frame(status < 0 ? -1 : status ? -2 : 0))
            break;
    }
    fclose(out);
    qwen_fast_finish(engine);
}
