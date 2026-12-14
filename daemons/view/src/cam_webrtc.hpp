#pragma once
#include "cam_stream.hpp"
#include <openssl/ssl.h>
#include <string>

class CamWebRtc {
public:
    CamWebRtc(event_base* base, CamStream& stream);
    ~CamWebRtc();
    size_t size() const;
    bool has_connected_peer() const;
    std::string offer(std::string_view sdp, std::string_view ip, std::string_view codec, int& code,
                      std::string_view page);
    void release(std::string_view page);
    void close_session(std::string_view session);
    void on_frame(const CamFrameDesc& d, const uint8_t* payload);
    void on_source_closed();
private:
    struct Peer;
    void drop(Peer& peer);
    event_base* base_;
    CamStream& stream_;
    SSL_CTX* ctx_;
    event* timer_;
    std::string fingerprint_;
    std::list<Peer> peers_;
};
