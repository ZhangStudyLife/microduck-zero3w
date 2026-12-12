#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

// One id per document, shared by its heartbeat, SSE and media requests.
class ViewPresence {
public:
    using Time = std::chrono::steady_clock::time_point;
    static constexpr auto timeout = std::chrono::seconds(3);

    static bool valid_id(std::string_view id) {
        return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos;
    }

    bool update(const std::string& id, int64_t seq, bool visible, bool camera, Time now) {
        if (!valid_id(id) || seq <= 0) return false;
        if (pages_.size() >= 64 && !pages_.count(id)) return false;
        auto& page = pages_[id];
        if (seq <= page.seq) return false;
        // Keep the sequence on hide so a late heartbeat cannot reopen the camera.
        page = {seq, visible, visible && camera, now + timeout};
        return true;
    }

    bool active(std::string_view id, bool camera = false) const {
        const auto it = pages_.find(id);
        return it != pages_.end() && (camera ? it->second.camera : it->second.visible);
    }

    bool needed(bool camera = false) const {
        for (const auto& entry : pages_)
            if (camera ? entry.second.camera : entry.second.visible) return true;
        return false;
    }

    template<class Release>
    Time expire(Time now, Release release) {
        auto next = Time::max();
        for (auto it = pages_.begin(); it != pages_.end();) {
            if (it->second.deadline <= now) {
                if (it->second.visible) release(it->first);
                it = pages_.erase(it);
            } else {
                if (it->second.deadline < next) next = it->second.deadline;
                ++it;
            }
        }
        return next;
    }

private:
    struct Page {
        int64_t seq = 0;
        bool visible = false, camera = false;
        Time deadline{};
    };
    std::map<std::string, Page, std::less<>> pages_;
};
