#pragma once

#include <microduck/ipc/cam_ipc.hpp>
#include <event2/event.h>
#include <event2/http.h>
#include <list>
#include <string>
#include <string_view>
#include <vector>

int local_socket(int type, const char* path);
void respond(evhttp_request* req, int code, std::string_view data);

struct evbuffer;

class CamWebRtc;

// Iterate Annex-B NALs, excluding start codes and trailing zero bytes.
struct AnnexB {
    const uint8_t* cursor;
    const uint8_t* end;
    bool next(const uint8_t*& nal, size_t& length);
};

class CamStream {
public:
    explicit CamStream(event_base* base);
    ~CamStream();
    void set_webrtc(CamWebRtc* rtc) { webrtc_ = rtc; }
    void on_webrtc_change();
    void request_keyframe();
    size_t total_viewers() const;
    void attach(evhttp_request* req, bool mjpeg, std::string_view page);
    void release(std::string_view page);

private:
    struct Viewer {
        evhttp_connection* conn;
        evhttp_request* req;
        std::string page;
        bool mjpeg, need_keyframe = true, sent_init = false, started = false;
        uint32_t seq = 0;
        uint64_t base_pts_ns = 0, last_ticks = 0, next_dts = 0;
    };
    bool has_viewer() const;
    void detach(evhttp_connection* conn);
    void open_source();
    void close_source();
    void read_source();
    bool map_ring();
    bool read_frames();
    void frame(const CamFrameDesc& desc);

    CamWebRtc* webrtc_ = nullptr;
    unsigned codec_ = 0;
    event_base* base_;
    event *read_ = nullptr, *retry_;
    evbuffer* chunk_;
    int fd_ = -1;
    uint8_t* ring_ = nullptr;
    uint32_t generation_ = 0;
    uint64_t last_seq_ = 0;
    bool wait_keyframe_ = true;
    std::list<Viewer> viewers_;
    std::vector<uint8_t> payload_, init_segment_, vps_, sps_, pps_, sample_, header_;
};
