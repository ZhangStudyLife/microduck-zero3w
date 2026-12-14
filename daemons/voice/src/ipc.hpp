#pragma once

#include <functional>
#include <string>
#include <vector>

std::string json_escape(const std::string& s);

class IpcServer {
public:
    IpcServer() = default;
    ~IpcServer() { close(); }
    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;
    bool open(const std::string& path);
    void close();
    void poll(const std::function<void(int, const std::string&)>& on_cmd);
    void send_line(int fd, const std::string& line);
    void broadcast(const std::string& line);
    bool has_clients() const { return !clients_.empty(); }

private:
    struct Client { int fd; std::string pending; };
    static void send(Client& client, const std::string& wire);
    std::string path_;
    int fd_ = -1;
    std::vector<Client> clients_;
};
