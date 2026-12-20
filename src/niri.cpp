#include "niri.hpp"
#include "ipc_line.hpp"
#include <sys/eventfd.h>

#include <spdlog/spdlog.h>

#include <cerrno>
#include <cstring>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

// ─────────────────────────────────────
NiriIPC::NiriIPC() : m_SocketPath(GetEnvSocketPath()) {}


// ─────────────────────────────────────
NiriIPC::~NiriIPC() {
    StopEventStream();
    DisconnectQuery();
}

// ─────────────────────────────────────
std::string NiriIPC::GetEnvSocketPath() {
    const char *env = std::getenv("NIRI_SOCKET");
    if (env == nullptr) {
        return {};
    }
    return std::string(env);
}

// ─────────────────────────────────────
bool NiriIPC::IsAvailable() const {
    return !m_SocketPath.empty();
}

// ─────────────────────────────────────
bool NiriIPC::ConnectFd(int &fd) {
    if (!IsAvailable()) {
        return false;
    }

    if (fd >= 0) {
        return true;
    }

    const int new_fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (new_fd < 0) {
        spdlog::error("Failed to create Niri socket: {}", std::strerror(errno));
        return false;
    }

    sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;

    if (m_SocketPath.size() >= sizeof(addr.sun_path)) {
        spdlog::error("NIRI_SOCKET path too long");
        ::close(new_fd);
        return false;
    }

    std::strncpy(addr.sun_path, m_SocketPath.c_str(), sizeof(addr.sun_path) - 1);

    if (::connect(new_fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0) {
        const int err = errno;
        if (err != ENOENT && err != ECONNREFUSED) {
            spdlog::warn("Failed to connect to niri socket: {}", std::strerror(err));
        }
        ::close(new_fd);
        return false;
    }

    fd = new_fd;
    return true;
}

// ─────────────────────────────────────
void NiriIPC::CloseFd(int &fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

// ─────────────────────────────────────
bool NiriIPC::ConnectQuery() {
    return ConnectFd(m_QueryFd);
}

// ─────────────────────────────────────
void NiriIPC::DisconnectQuery() {
    CloseFd(m_QueryFd);
}

// ─────────────────────────────────────
bool NiriIPC::IsQueryConnected() const {
    return m_QueryFd >= 0;
}

// ─────────────────────────────────────
bool NiriIPC::SendAll(int fd, const void *data, std::size_t size) {
    const char *ptr = static_cast<const char *>(data);
    std::size_t remaining = size;

    while (remaining > 0) {
        const ssize_t sent = ::send(fd, ptr, remaining, 0);
        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (sent == 0) {
            return false;
        }
        ptr += static_cast<std::size_t>(sent);
        remaining -= static_cast<std::size_t>(sent);
    }

    return true;
}

// ─────────────────────────────────────

// ─────────────────────────────────────
std::optional<nlohmann::json> NiriIPC::SendEnumRequest(const std::string &enum_name,
                                                     std::chrono::milliseconds timeout) {
    return Query(enum_name, timeout);
}

bool NiriIPC::WindowAction(bool close, std::int64_t id) {
    auto response = Query({{"Action", {{close ? "CloseWindow" : "FocusWindow", {{"id", id}}}}}},
                          std::chrono::milliseconds(250));
    return response && response->contains("Ok");
}

std::optional<nlohmann::json> NiriIPC::Query(const nlohmann::json &message,
                                             std::chrono::milliseconds timeout) {
    if (!ConnectQuery()) {
        return std::nullopt;
    }

    const std::string request = message.dump() + "\n";
    if (!SendAll(m_QueryFd, request.data(), request.size())) {
        spdlog::warn("Failed to send niri IPC request");
        DisconnectQuery();
        return std::nullopt;
    }

    std::string buffer;
    std::string line;
    if (!ReadIpcLine(m_QueryFd, line, buffer, timeout)) {
        // Either timeout or the connection got closed; keep behavior conservative.
        spdlog::debug("No response from niri IPC (timeout/disconnect)");
        DisconnectQuery();
        return std::nullopt;
    }

    DisconnectQuery();
    try {
        return nlohmann::json::parse(line);
    } catch (const std::exception &e) {
        spdlog::warn("Failed to parse niri IPC response JSON: {}", e.what());
        return std::nullopt;
    }
}

// ─────────────────────────────────────
bool NiriIPC::HasAnyOfKeys(const nlohmann::json &j, const std::vector<std::string> &keys) {
    if (!j.is_object()) {
        return false;
    }
    for (const auto &k : keys) {
        if (j.contains(k)) {
            return true;
        }
    }
    return false;
}

// ─────────────────────────────────────
bool NiriIPC::StartEventStream(std::function<void(const nlohmann::json &event)> callback,
                              std::vector<std::string> only_events,
                              std::function<void()> on_disconnect) {
    if (m_StreamRunning.load()) {
        return true;
    }

    if (!IsAvailable()) {
        return false;
    }

    m_StreamCancel = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (m_StreamCancel < 0) return false;
    m_StopStream.store(false);
    m_StreamRunning.store(true);

    m_StreamThread = std::thread([this, callback, only_events = std::move(only_events),
                                  on_disconnect = std::move(on_disconnect)]() {
        while (!m_StopStream.load()) {
            // Establish a dedicated stream connection.
            CloseFd(m_StreamFd);

            if (!ConnectFd(m_StreamFd)) {
                pollfd cancel{m_StreamCancel, POLLIN, 0};
                    poll(&cancel, 1, 1000);
                continue;
            }

            const std::string subscribe = "\"EventStream\"\n";
            if (!SendAll(m_StreamFd, subscribe.data(), subscribe.size())) {
                spdlog::debug("Failed to subscribe to Niri EventStream");
                CloseFd(m_StreamFd);
                pollfd cancel{m_StreamCancel, POLLIN, 0};
                    poll(&cancel, 1, 1000);
                continue;
            }

            std::string buffer;
            std::string line;

            while (!m_StopStream.load()) {
                if (!ReadIpcLine(m_StreamFd, line, buffer, std::chrono::milliseconds(-1), m_StreamCancel)) {
                    // Reconnect.
                    break;
                }

                if (line.empty()) {
                    continue;
                }

                nlohmann::json ev;
                try {
                    ev = nlohmann::json::parse(line);
                } catch (const std::exception &e) {
                    spdlog::debug("Ignoring non-JSON niri stream line: {}", e.what());
                    continue;
                }

                if (!only_events.empty() && !HasAnyOfKeys(ev, only_events)) {
                    continue;
                }

                try {
                    callback(ev);
                } catch (...) {
                    // Never let callbacks kill the stream thread.
                }
            }

            CloseFd(m_StreamFd);
            if (!m_StopStream.load()) {
                    if (on_disconnect) on_disconnect();
                pollfd cancel{m_StreamCancel, POLLIN, 0};
                    poll(&cancel, 1, 1000);
            }
        }

        CloseFd(m_StreamFd);
        m_StreamRunning.store(false);
    });

    return true;
}

// ─────────────────────────────────────
void NiriIPC::StopEventStream() {
    m_StopStream.store(true);
    if (m_StreamCancel >= 0) {
        const std::uint64_t wake = 1;
        (void)write(m_StreamCancel, &wake, sizeof(wake));
    }

    if (m_StreamThread.joinable()) {
        m_StreamThread.join();
    }

    CloseFd(m_StreamFd);
    CloseFd(m_StreamCancel);
    m_StreamRunning.store(false);
}

// ─────────────────────────────────────
bool NiriIPC::IsEventStreamRunning() const {
    return m_StreamRunning.load();
}
