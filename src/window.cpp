#include "window.hpp"

#include <spdlog/spdlog.h>
#include <unistd.h>

// ─────────────────────────────────────
Window::Window() {
    if (m_Niri.IsAvailable()) {
        m_WM = NIRI;
        spdlog::info("Window manager detected: NIRI");
        return;
    }

    if (m_Hypr.IsAvailable()) {
        m_WM = HYPRLAND;
        spdlog::info("Window manager detected: HYPRLAND");
        return;
    }

    // Window manager IPC not available at startup; allow fallback behavior.
    m_WM = NIRI;
    spdlog::warn("No supported window manager IPC detected; focus tracking will fall back to idle/polling");
}

// ─────────────────────────────────────
Window::~Window() {
    StopEventStream();
}

// ─────────────────────────────────────
FocusedWindow Window::GetFocusedWindow() {
    switch (m_WM) {
    case NIRI:
        return GetNiriFocusedWindow();
    case HYPRLAND:
        return GetHyprlandFocusedWindow();
    default:
        spdlog::error("No supported window manager selected");
        break;
    }
    return {};
}

bool Window::WindowAction(const FocusedWindow &expected, bool close, std::int64_t id) {
    if (id < 0 || !expected.valid || (close && expected.window_id != id) ||
        GetFocusedWindow() != expected) return false;
    if (close) {
        // A client may set its own app ID. Verify the compositor PID as well.
        if (expected.process_id <= 1 || expected.process_id == getpid() ||
            (expected.app_id != "mpv" && expected.app_id != "imv")) return false;
        std::error_code error;
        const auto executable = std::filesystem::read_symlink(
            "/proc/" + std::to_string(expected.process_id) + "/exe", error);
        if (error || executable != std::filesystem::path("/usr/bin") / expected.app_id) return false;
    }
    if (m_WM == NIRI) return m_Niri.WindowAction(close, id);
    if (m_WM == HYPRLAND) return m_Hypr.WindowAction(close, id);
    return false;
}

bool Window::StartEventStream(const std::function<void()> &on_relevant_event,
                              const std::function<void()> &on_disconnect) {
    if (m_WM == NIRI) {
        if (!m_Niri.IsAvailable()) {
            return false;
        }

        // Subscribe only to the events we care about.
        const std::vector<std::string> only = {
            "WindowFocusChanged",
            "WindowOpenedOrChanged",
            "WindowClosed",
            "WorkspaceActivated",
        };

        return m_Niri.StartEventStream(
            [on_relevant_event](const nlohmann::json &) {
                if (on_relevant_event) {
                    on_relevant_event();
                }
            },
            only, on_disconnect);
    }

    if (m_WM == HYPRLAND) {
        if (!m_Hypr.IsAvailable()) {
            return false;
        }

        const std::vector<std::string> only = {
            "activewindow",
            "activewindowv2",
            "openwindow",
            "closewindow",
            "windowtitle",
            "windowtitlev2",
        };

        return m_Hypr.StartEventStream(
            [on_relevant_event](const std::string &) {
                if (on_relevant_event) {
                    on_relevant_event();
                }
            },
            only, on_disconnect);
    }

    return false;
}

void Window::StopEventStream() {
    if (m_WM == NIRI) {
        m_Niri.StopEventStream();
    } else if (m_WM == HYPRLAND) {
        m_Hypr.StopEventStream();
    }
}

bool Window::IsEventStreamRunning() const {
    if (m_WM == NIRI) {
        return m_Niri.IsEventStreamRunning();
    }
    if (m_WM == HYPRLAND) {
        return m_Hypr.IsEventStreamRunning();
    }
    return false;
}

bool Window::IsAvailable() const {
    if (m_WM == NIRI) {
        return m_Niri.IsAvailable();
    }
    if (m_WM == HYPRLAND) {
        return m_Hypr.IsAvailable();
    }
    return false;
}

// ─────────────────────────────────────
FocusedWindow Window::GetNiriFocusedWindow() {
    FocusedWindow focus;

    const auto root_opt = m_Niri.SendEnumRequest("FocusedWindow");
    if (!root_opt.has_value()) {
        spdlog::debug("No response from niri FocusedWindow IPC");
        return focus;
    }

    const nlohmann::json &root = *root_opt;

    // Expected: { "Ok": { "FocusedWindow": { ... } } }
    if (!root.contains("Ok") || !root["Ok"].is_object() || !root["Ok"].contains("FocusedWindow")) {
        spdlog::debug("Unexpected IPC response format");
        return focus;
    }

    const auto &fw = root["Ok"]["FocusedWindow"];

    // FocusedWindow can be null
    if (fw.is_null()) {
        focus.status = WindowStatus::NoWindow;
        return focus;
    }

    // ---- Extract fields ----
    if (fw.contains("id") && fw["id"].is_number_integer()) {
        focus.window_id = fw["id"].get<std::int64_t>();
    }

    if (fw.contains("pid") && fw["pid"].is_number_integer())
        focus.process_id = fw["pid"].get<std::int64_t>();

    if (fw.contains("title") && fw["title"].is_string()) {
        focus.title = fw["title"].get<std::string>();
    }

    if (fw.contains("app_id") && fw["app_id"].is_string()) {
        focus.app_id = fw["app_id"].get<std::string>();
    }

    const bool is_focused =
        fw.contains("is_focused") && fw["is_focused"].is_boolean() && fw["is_focused"].get<bool>();

    focus.valid = (focus.window_id != -1 && is_focused);
    if (focus.valid) focus.status = WindowStatus::Focused;
    return focus;
}

// ─────────────────────────────────────
FocusedWindow Window::GetHyprlandFocusedWindow() {
    return m_Hypr.GetFocusedWindow();
}
