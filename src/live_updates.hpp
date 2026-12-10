#pragma once

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>

#include <httplib.h>
#include <nlohmann/json.hpp>

class LiveUpdates {
  public:
    void Publish(const nlohmann::json &snapshot);
    void Connect(httplib::Response &response);
    void Snapshot(httplib::Response &response);
    void Stop();

    static constexpr size_t kMaxStreams = 2;

  private:
    std::mutex m_Mutex;
    std::condition_variable m_Changed;
    std::shared_ptr<const std::string> m_Snapshot;
    std::shared_ptr<const std::string> m_Frame;
    size_t m_Subscribers = 0;
    bool m_Stopped = false;
};
