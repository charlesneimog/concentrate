#pragma once

#include <string>
#include <cstdint>

enum FocusState { FOCUSED = 1, UNFOCUSED = 2, IDLE = 3, DISABLE = 4, UNCLASSIFIED = 5 };

enum MonitoringState { MONITORING_ENABLE = 1, MONITORING_DISABLE = 2 };

enum LogLevel { LOG_DEBUG, LOG_INFO, LOG_OFF };

enum class WindowStatus { IpcUnavailable, NoWindow, Focused };

struct FocusedWindow {
    std::int64_t window_id = -1;
    std::string title;
    std::string app_id;
    bool valid = false;
    std::string category;
    WindowStatus status = WindowStatus::IpcUnavailable;

    std::int64_t process_id = -1;

    bool operator==(const FocusedWindow &) const = default;
};
