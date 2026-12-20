#include "hyprland.hpp"
#include "ipc_line.hpp"
#include <sys/eventfd.h>

#include <spdlog/spdlog.h>

#include <cerrno>
#include <charconv>
#include <cstring>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static std::filesystem::path ResolveHyprBaseDir() {
    const char *xdgRuntimeDirEnv = std::getenv("XDG_RUNTIME_DIR");
    std::filesystem::path xdgRuntimeDir;
    if (xdgRuntimeDirEnv != nullptr && *xdgRuntimeDirEnv) {
        xdgRuntimeDir = std::filesystem::path(xdgRuntimeDirEnv);
    }

    if (!xdgRuntimeDir.empty() && std::filesystem::exists(xdgRuntimeDir / "hypr")) {
        return xdgRuntimeDir / "hypr";
    }

    // Match waybar behavior.
    spdlog::debug("$XDG_RUNTIME_DIR/hypr does not exist, falling back to /tmp/hypr");
    return std::filesystem::path("/tmp") / "hypr";
}

// ─────────────────────────────────────
static bool Contains(const std::vector<std::string> &v, const std::string &needle) {
    for (const auto &s : v) {
        if (s == needle) {
            return true;
        }
    }
    return false;
}

// ─────────────────────────────────────
HyprlandIPC::HyprlandIPC() : m_InstanceSig(GetEnvInstanceSignature()) {
    if (!m_InstanceSig.empty()) {
        m_SocketFolder = GetSocketFolderForInstance(m_InstanceSig);
    }
}

// ─────────────────────────────────────
HyprlandIPC::~HyprlandIPC() {
    StopEventStream();
    CloseFd(m_StreamFd);
}

// ─────────────────────────────────────
std::string HyprlandIPC::GetEnvInstanceSignature() {
    const char *env = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (env == nullptr) {
        return {};
    }
    return std::string(env);
}

// ─────────────────────────────────────
std::filesystem::path HyprlandIPC::GetSocketFolderForInstance(const std::string &instanceSig) {
    return ResolveHyprBaseDir() / instanceSig;
}

// ─────────────────────────────────────
bool HyprlandIPC::IsAvailable() const {
    if (m_InstanceSig.empty() || m_SocketFolder.empty()) {
        return false;
    }

    // Hyprland exposes both sockets; require at least socket1 for querying.
    std::error_code ec;
    return std::filesystem::exists(m_SocketFolder / ".socket.sock", ec);
}

// ─────────────────────────────────────
void HyprlandIPC::CloseFd(int &fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

// ─────────────────────────────────────
bool HyprlandIPC::ConnectStreamFd(int &fd) {
    if (m_InstanceSig.empty()) {
        return false;
    }

    if (fd >= 0) {
        return true;
    }

    const int new_fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (new_fd < 0) {
        spdlog::error("Failed to create Hyprland IPC socket: {}", std::strerror(errno));
        return false;
    }

    sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;

    const auto socketPath = (m_SocketFolder / ".socket2.sock").string();
    if (socketPath.size() >= sizeof(addr.sun_path)) {
        spdlog::error("Hyprland socket path too long");
        ::close(new_fd);
        return false;
    }

    std::strncpy(addr.sun_path, socketPath.c_str(), sizeof(addr.sun_path) - 1);

    if (::connect(new_fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0) {
        const int err = errno;
        spdlog::debug("Failed to connect to Hyprland event socket: {}", std::strerror(err));
        ::close(new_fd);
        return false;
    }

    fd = new_fd;
    return true;
}

// ─────────────────────────────────────
bool HyprlandIPC::SendAll(int fd, const void *data, std::size_t size) {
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
std::string HyprlandIPC::EventNameFromLine(const std::string &line) {
    // Hyprland events look like: "activewindow>>Class,Title" or "workspace>>id".
    // Waybar splits on the first '>' character.
    const auto pos = line.find_first_of('>');
    if (pos == std::string::npos) {
        return {};
    }
    return line.substr(0, pos);
}

// ─────────────────────────────────────
std::optional<nlohmann::json>
HyprlandIPC::SendJsonRequest(const std::string &rq, std::chrono::milliseconds timeout) const {
    if (!IsAvailable()) {
        return std::nullopt;
    }

    const auto socketPath = m_SocketFolder / ".socket.sock";

    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        spdlog::warn("Hyprland IPC: socket() failed: {}", std::strerror(errno));
        return std::nullopt;
    }

    sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;

    const std::string socketPathStr = socketPath.string();
    if (socketPathStr.size() >= sizeof(addr.sun_path)) {
        close(fd);
        spdlog::warn("Hyprland IPC: socket path too long");
        return std::nullopt;
    }
    std::strncpy(addr.sun_path, socketPathStr.c_str(), sizeof(addr.sun_path) - 1);

    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0) {
        spdlog::debug("Hyprland IPC: connect() failed: {}", std::strerror(errno));
        close(fd);
        return std::nullopt;
    }

    // Request format matches waybar: prefix with "j/" for JSON.
    const std::string request = "j/" + rq;
    if (!SendAll(fd, request.data(), request.size())) {
        close(fd);
        return std::nullopt;
    }

    // Read full response until EOF, with a conservative timeout.
    std::string response;
    std::string buffer;
    buffer.resize(8192);

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (true) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            break;
        }
        pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const int prc = ::poll(&pfd, 1, static_cast<int>(remaining.count()));
        if (prc <= 0) {
            break;
        }

        // Note: Hyprland typically closes socket1 after sending the reply.
        // poll() often reports POLLIN|POLLHUP together; still read any available data.
        if ((pfd.revents & (POLLERR | POLLNVAL)) != 0) {
            break;
        }
        if ((pfd.revents & POLLIN) == 0) {
            if ((pfd.revents & POLLHUP) != 0) {
                break;
            }
            continue;
        }

        const ssize_t n = ::recv(fd, buffer.data(), buffer.size(), 0);
        if (n <= 0) {
            break;
        }
        response.append(buffer.data(), static_cast<std::size_t>(n));
    }

    close(fd);

    if (response.empty()) {
        return std::nullopt;
    }

    if (rq.starts_with("dispatch ")) return response == "ok" || response == "ok\n";
    try {
        return nlohmann::json::parse(response);
    } catch (const std::exception &e) {
        spdlog::debug("Hyprland IPC: failed to parse JSON reply for '{}': {}", rq, e.what());
        return std::nullopt;
    }
}

// ─────────────────────────────────────
bool HyprlandIPC::WindowAction(bool close, std::int64_t id) const {
    const auto command = fmt::format("dispatch {} address:0x{:x}",
                                     close ? "closewindow" : "focuswindow", id);
    return SendJsonRequest(command, std::chrono::milliseconds(250)) == true;
}

FocusedWindow HyprlandIPC::GetFocusedWindow() const {
    FocusedWindow window;
    const auto response = SendJsonRequest("activewindow");
    if (!response || !response->is_object()) return window;
    if (response->empty()) {
        window.status = WindowStatus::NoWindow;
        return window;
    }
    for (const auto *field : {"class", "title"}) {
        if (auto it = response->find(field); it != response->end() && it->is_string())
            (field[0] == 'c' ? window.app_id : window.title) = it->get<std::string>();
    }
    if (auto it = response->find("pid"); it != response->end() && it->is_number_integer())
        window.process_id = it->get<std::int64_t>();
    if (auto it = response->find("address"); it != response->end() && it->is_string()) {
        const auto &address = it->get_ref<const std::string &>();
        if (address.starts_with("0x"))
            std::from_chars(address.data() + 2, address.data() + address.size(), window.window_id, 16);
    }
    window.valid = !window.app_id.empty() || !window.title.empty() || window.window_id >= 0;
    if (window.valid) window.status = WindowStatus::Focused;
    return window;
}

// ─────────────────────────────────────
bool HyprlandIPC::StartEventStream(std::function<void(const std::string &event)> callback,
                                   std::vector<std::string> only_events,
                                   std::function<void()> on_disconnect) {
    if (m_StreamRunning.load()) {
        return true;
    }
    if (m_InstanceSig.empty()) {
        return false;
    }

    // Require socket2 to exist for streaming.
    std::error_code ec;
    if (!std::filesystem::exists(m_SocketFolder / ".socket2.sock", ec)) {
        return false;
    }

    m_StreamCancel = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (m_StreamCancel < 0) return false;
    m_StopStream.store(false);
    m_StreamRunning.store(true);

    m_StreamThread =
        std::thread([this, callback, only_events = std::move(only_events), on_disconnect = std::move(on_disconnect)]() {
            while (!m_StopStream.load()) {
                CloseFd(m_StreamFd);

                if (!ConnectStreamFd(m_StreamFd)) {
                    pollfd cancel{m_StreamCancel, POLLIN, 0};
                    poll(&cancel, 1, 1000);
                    continue;
                }

                std::string buffer;
                std::string line;

                while (!m_StopStream.load()) {
                    if (!ReadIpcLine(m_StreamFd, line, buffer, std::chrono::milliseconds(-1), m_StreamCancel)) {
                        break; // reconnect
                    }

                    if (line.empty()) {
                        continue;
                    }

                    const std::string evName = EventNameFromLine(line);
                    if (!only_events.empty() && !Contains(only_events, evName)) {
                        continue;
                    }

                    try {
                        if (callback) {
                            callback(line);
                        }
                    } catch (...) {
                        spdlog::error("HyprlandIPC callback failed");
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
void HyprlandIPC::StopEventStream() {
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
bool HyprlandIPC::IsEventStreamRunning() const {
    return m_StreamRunning.load();
}
