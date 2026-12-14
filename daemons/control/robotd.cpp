#include <microduck/ipc/unix_address.hpp>
#include <microduck/s288.hpp>
#include "controller.hpp"
#include "astra.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>

volatile std::sig_atomic_t running = 1;
void stop(int) { running = 0; }
void serve(int listener) {
    while(running) {
        pollfd p{listener,POLLIN,0};if(poll(&p,1,100)<=0)continue;
        int client=accept4(listener,nullptr,nullptr,SOCK_CLOEXEC|SOCK_NONBLOCK);if(client<0)continue;
        pollfd q{client,POLLIN,0};
        if(poll(&q,1,100)>0) {
            char data[1024];ssize_t n=recv(client,data,sizeof(data),MSG_TRUNC);
            std::string reply=n>0 && n<ssize_t(sizeof(data))?request(std::string(data,size_t(n))):"ERR invalid request size";
            send(client,reply.data(),reply.size(),MSG_NOSIGNAL);
        }
        close(client);
    }
}
// 串口只由控制线程打开和关闭。重连时重新获取文件锁及TTY独占，不能绕开其他所有者。
void close_serial(int& owner, S288Bus& bus) {
    if(owner>=0)ioctl(owner,TIOCNXCL);
    bus.close();if(owner>=0)close(owner);owner=-1;
}
bool open_serial(const char* path, const char* spi, int& owner, S288Bus& bus) {
    int fd=open(path,O_RDWR|O_NOCTTY|O_NONBLOCK|O_CLOEXEC);if(fd<0)return false;
    if(flock(fd,LOCK_EX|LOCK_NB)<0 || !bus.open(path, spi) || ioctl(fd,TIOCEXCL)<0) {
        bus.close();close(fd);return false;
    }
    owner=fd;return true;
}
int main(int argc,char** argv) {
    bool astra_mode=argc>=3 && std::string(argv[1])=="--astra";
    if(astra_mode){--argc;++argv;}
    if(argc==2) {
        char actual[4096];
        if (!realpath(argv[1],actual) || std::string(actual).rfind("/dev/pts/",0)!=0) return 1;
    }
    if(argc==3 && !astra_mode){puts("SPI requires --astra");return 1;}
    if(argc!=2 && argc!=3){puts("usage: robotd RX_TTY [TX_SPI]");return 1;}
    for(unsigned id=0;id<15;++id)motors[id].joint.feedback.id=id;
    config_ok=joint::load(config_path,configs);
    if(!config_ok)std::fprintf(stderr,"invalid joints.conf: arm/move disabled\n");
    const char* runtime = std::getenv("RUNTIME_DIRECTORY");
    std::string path = runtime ? runtime : "/run/microduck/control";
    int lock=open((path+"/owner.lock").c_str(),O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
    if(lock<0 || flock(lock,LOCK_EX|LOCK_NB)<0){puts("robotd already running");return 1;}
    path+="/control.sock";int listener=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);
    sockaddr_un address{};
    if (!unix_address(address, path)) { perror("control socket"); return 1; }
    unlink(path.c_str());
    if(bind(listener,reinterpret_cast<sockaddr*>(&address),sizeof(address))<0 || listen(listener,8)<0){perror("IPC listen");return 1;}
    std::signal(SIGINT,stop);std::signal(SIGTERM,stop);
    if(astra_mode) return astra::run(argv[1],argc==3?argv[2]:nullptr,runtime,listener);
    std::thread ipc(serve,listener);
    S288Bus bus;int owner=-1;auto retry=Clock::now(),next=retry;
    puts("robotd ready: 15 IDs / 50Hz; persistent enable intent; startup disabled");fflush(stdout);
    while(running) {
        if(owner<0 && Clock::now()>=retry) {
            bool opened=open_serial(argv[1], argc == 3 ? argv[2] : nullptr, owner, bus);retry=Clock::now()+500ms;
            std::lock_guard<std::mutex> guard(mutex);bus_fault=!opened;
            if(opened) {
                for(auto& m:motors){m.joint.disconnect();m.misses=0;m.offline=false;}
                std::fprintf(stderr,"serial connected; enabled joints adopt current pose\n");
            }
        }
        auto deadline=next+20ms;bool probed=false;
        for(int pass=0;pass<2 && running && owner>=0;++pass) {
            for(unsigned slot=0;slot<15 && running;++slot) {
                unsigned id=(slot+unsigned(rounds%15))%15;
                // 一次事务最多约1ms。持锁覆盖收发，避免stop已返回后仍发出旧FOC快照。
                // 配置文件写入不持此锁，因此不会让磁盘I/O阻塞控制循环。
                std::lock_guard<std::mutex> guard(mutex);
                auto& m=motors[id];auto now=Clock::now();
                if(m.offline!=(pass==1))continue;
                if(m.offline) {
                    if(probed || now<m.probe)continue;
                    probed=true;m.probe=now+500ms;
                }
                auto budget=std::min(1000us,std::chrono::duration_cast<std::chrono::microseconds>(deadline-now-1ms));
                if(budget<=0us)continue;
                auto cmd=m.joint.command(configs[id]);
                const bool protect = !m.clear && m.joint.timeout_protection();
                m.clear=false;
                S288State f;
                const bool received=bus.exchange(id,cmd,protect,f,budget);
                const int error=errno;
                auto end=Clock::now();
                m.last_mode=cmd.mode;if(cmd.mode==1)++m.foc_sent;
                m.max_us=std::max(m.max_us,static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(end-now).count()));
                if(received) {
                    m.misses=0;m.offline=false;++m.successes;m.joint.observe(f,end,configs[id]);
                } else if(error==ETIMEDOUT || error==EPROTO) {
                    ++m.failures;
                    if(++m.misses>=3){m.offline=true;m.probe=end+500ms;m.joint.disconnect();}
                } else if(error!=EINTR && error!=EINVAL) {
                    bus_fault=true;
                    for(auto& motor:motors){motor.joint.disconnect();motor.offline=true;}
                    close_serial(owner,bus);retry=end+500ms;
                    std::fprintf(stderr,"serial unavailable; retry in 500ms; enable intent retained\n");break;
                }
            }
        }
        {std::lock_guard<std::mutex> guard(mutex);++rounds;next+=20ms;
            if(Clock::now()>next){++overruns;do{next+=20ms;}while(next<Clock::now());}}
        if(running)std::this_thread::sleep_until(next);
    }
    ipc.join();close(listener);unlink(path.c_str());
    if(owner>=0)for(unsigned id=0;id<15;++id){S288State f;bus.exchange(id, {}, true, f, 1ms);}
    close_serial(owner,bus);close(lock);return 0;
}
