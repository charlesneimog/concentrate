#include "live_updates.hpp"

#include <chrono>

void LiveUpdates::Publish(const nlohmann::json &snapshot) {
    auto body = std::make_shared<const std::string>(
        snapshot.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    {
        std::lock_guard lock(m_Mutex);
        if (m_Snapshot && *m_Snapshot == *body) return;
        m_Frame = std::make_shared<const std::string>("data: " + *body + "\n\n");
        m_Snapshot = std::move(body);
    }
    m_Changed.notify_all();
}

void LiveUpdates::Connect(httplib::Response &response) {
    {
        std::lock_guard lock(m_Mutex);
        if (m_Stopped || m_Subscribers >= kMaxStreams) {
            response.status = 503;
            response.set_header("Retry-After", "10");
            return;
        }
        ++m_Subscribers;
    }
    response.set_header("Cache-Control", "no-cache, no-transform");
    response.set_header("X-Accel-Buffering", "no");
    response.set_chunked_content_provider("text/event-stream",
        [this, last = std::shared_ptr<const std::string>()](size_t, httplib::DataSink &sink) mutable {
            std::shared_ptr<const std::string> frame;
            {
                std::unique_lock lock(m_Mutex);
                m_Changed.wait_for(lock, std::chrono::seconds(15),
                                  [&] { return m_Stopped || m_Frame != last; });
                if (m_Stopped) {
                    lock.unlock();
                    sink.done();
                    return true;
                }
                if (m_Frame != last) frame = last = m_Frame;
            }
            if (frame) return sink.write(frame->data(), frame->size());
            static constexpr std::string_view heartbeat = ": keep-alive\n\n";
            return sink.write(heartbeat.data(), heartbeat.size());
        },
        [this](bool) {
            std::lock_guard lock(m_Mutex);
            --m_Subscribers;
        });
}

void LiveUpdates::Snapshot(httplib::Response &response) {
    std::shared_ptr<const std::string> body;
    {
        std::lock_guard lock(m_Mutex);
        body = m_Snapshot;
    }
    response.set_header("Cache-Control", "no-store");
    response.set_content(body ? *body : "{}", "application/json");
}

void LiveUpdates::Stop() {
    {
        std::lock_guard lock(m_Mutex);
        m_Stopped = true;
    }
    m_Changed.notify_all();
}
