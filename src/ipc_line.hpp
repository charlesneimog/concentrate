#pragma once

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <poll.h>
#include <string>
#include <sys/socket.h>

inline bool ReadIpcLine(int socket, std::string &line, std::string &buffer,
                        std::chrono::milliseconds timeout, int cancel = -1) {
    const auto expires = std::chrono::steady_clock::now() + timeout;
    while (buffer.size() <= 4 * 1024 * 1024) {
        if (const auto pos = buffer.find('\n'); pos != std::string::npos) {
            line.assign(buffer, 0, pos);
            buffer.erase(0, pos + 1);
            return true;
        }
        const auto ms = std::chrono::ceil<std::chrono::milliseconds>(
            expires - std::chrono::steady_clock::now()).count();
        pollfd fds[]{{socket, POLLIN, 0}, {cancel, POLLIN, 0}};
        const int result = poll(fds, 2, timeout.count() < 0 ? -1 : std::max(0, static_cast<int>(ms)));
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0 || fds[1].revents || !(fds[0].revents & POLLIN)) return false;
        char bytes[4096];
        const auto read = recv(socket, bytes, sizeof(bytes), 0);
        if (read < 0 && errno == EINTR) continue;
        if (read <= 0) return false;
        buffer.append(bytes, static_cast<size_t>(read));
    }
    return false;
}
