#include "astra.hpp"
#include "bridge_axes.hpp"
#include "frame.hpp"
#include <microduck/ipc/paths.hpp>
#include <microduck/ipc/unix_address.hpp>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <thread>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <vector>

extern volatile std::sig_atomic_t running;

namespace astra {
namespace {
constexpr unsigned all=(1u<<14)-1;
using namespace std::chrono;
namespace fs=std::filesystem;
long long ms(Time t) { return duration_cast<milliseconds>(t.time_since_epoch()).count(); }
enum Mode { Idle, Observe, Sampling, Saving, Prepare, Balance, Walk, Shadow, Fault };
constexpr const char* modes[]={"idle","observe","sampling","saving","prepare","balance","walk","shadow","fault"};

struct Profile {
    Pose sign{}, rotor{};
    bool verified=false, live=false;
    double min_v=0,max_v=0,case_c=0,winding_c=0,load=0;
    explicit Profile(const char* path=CONTROL_PROFILE) {
        sign.fill(1);
        rotor.fill(1);
        std::ifstream file(path);
        std::string version, approval, extra;
        Pose a,b;
        if (!(file>>version) || version!="63astra-r4-gh-up-left-v1") return;
        for (unsigned i=0;i<14;++i) {
            std::string name;
            if (!(file>>name>>a[i]>>b[i]) || name!=axes[i].name ||
                std::abs(a[i])!=1 || std::abs(b[i])!=1) return;
        }
        sign=a;
        rotor=b;
        if (!(file>>approval) || approval!="axes-imu-verified") return;
        verified=true;
        if (!(file>>approval>>min_v>>max_v>>case_c>>winding_c>>load) || approval!="bench-approved" ||
            (file>>extra)) return;
        live=min_v>0 && max_v>min_v && case_c>0 && winding_c>0 && load>0;
    }
};
struct Frame {
    Mode mode=Idle;
    Time at{};
    Attitude imu{};
    std::array<S288State,14> feedback{};
    Pose q{}, target{}, sent{}, rotor{}, speed{}, torque{};
    Policy policy{};
    unsigned ack=0, relaxed=0, clipped=0, key=0, count=0;
    double cycle=0, infer=0;
    int axis=-1;
    const char* reason="";
    bool active() const { return mode>=Prepare && mode<=Shadow; }
    bool powered() const { return active() && mode!=Shadow; }
};
struct Robot {
    Profile profile;
    Frame f;
    Guard guard;
    Homing home;
    std::unique_ptr<Network> network;
    Calibration calibration;
    int bedAxis=0;
    Time heartbeat{}, start{}, last_tick{};
    unsigned long long sequence=0;
    std::string session;
    bool mapped=false, calibrated=false;
    long long calibrated_at=0;
    unsigned late=0;
    std::array<unsigned,14> vbad{};
    Pose anchor{}, initial{};
    std::array<Frame,600> ring{};
    unsigned long written=0;
    bool dump=false;
    int post=0;

    void load(bool hardware) {
        int forward,up;
        std::ifstream axesFile(CONTROL_IMU_AXES);
        if (axesFile>>forward>>up) f.imu.mount.set(forward,up);
        if (!hardware) profile=Profile("63astra.conf");
        mapped=config_ok;
        calibrated=config_ok;
        for(unsigned i=0;i<14;++i) {
            const auto& c=configs[i];
            mapped &= c.name==axes[i].name;
            calibrated &= c.calibrated;
        }
        calibrated &= mapped;
        struct stat info{};
        if (calibrated && stat(config_path.c_str(),&info)==0) calibrated_at=info.st_mtime;
        try {
            network=std::make_unique<Network>(hardware?CONTROL_MODEL:"63astra_walk.onnx");
            Legs warm{};
            if (!network->infer({},warm)) network.reset();
        } catch (const std::exception& e) { std::fprintf(stderr,"63astra: %s\n",e.what()); }
    }
    void stop(const char* reason="",int axis=-1) {
        if (f.mode==Fault) return;
        if (f.active()) {
            Frame& trigger=ring[written++%ring.size()];
            trigger=f;
            trigger.at=Clock::now();
            trigger.reason=reason;
            trigger.axis=axis;
            post=15;
        }
        f.mode=*reason?Fault:Observe;
        f.reason=reason;
        f.axis=axis;
        f.key=0;
        f.relaxed=0;
        f.clipped=0;
        f.target={};
        f.sent={};
        f.policy={};
        guard={};
        vbad={};
        late=0;
        for (auto& motor:motors) motor.joint.stop();
    }
    void check(Time now) {
        if (f.mode==Idle) return;
        if (now-heartbeat>2000ms) {
            session.clear();
            if (f.active() || f.mode==Sampling) return stop("控制心跳超时");
        }
        if (now-heartbeat>300ms) f.key=0;
        if (!f.active()) return;
        if (!f.imu.fresh(now)) return stop("IMU 数据失效");
        if ((f.mode==Balance || f.mode==Walk) && guard.fall(f.imu,now)) return stop("倾倒保护");
        if (bus_fault) return stop("总线断开");
        if (f.cycle>200 || late>=10) return stop("控制周期超时");
        for (unsigned i=0;i<14;++i) {
            const auto& m=motors[i];
            const auto& s=f.feedback[i];
            if (m.misses>=8 || now-m.joint.good>200ms) return stop("舵机反馈超时",i);
            if (s.error) return stop("舵机硬件故障",i);
            if (f.powered()) {
                if (s.case_temp>=profile.case_c || s.winding_temp>=profile.winding_c)
                    return stop("舵机过温保护",i);
                if (vbad[i]>=10) return stop("供电电压异常",i);
            }
        }
    }
    void tick(Time now) {
        f.cycle=last_tick==Time{}?0:duration<double,std::milli>(now-last_tick).count();
        last_tick=now;
        late=f.cycle>40?late+1:0;
        check(now);
        if (!f.active()) return;
        if (f.mode==Prepare) {
            if (!home.advance(initial,f.target,f.imu)) return;
            f.mode=Balance;
        }
        if (f.mode!=Shadow) f.mode=f.key?Walk:Balance;
        Legs q{},dq{},raw{};
        for (unsigned i=0;i<10;++i) {
            q[i]=float(f.rotor[i]*rad);
            dq[i]=float(f.speed[i]);
        }
        auto& policy=f.policy;
        policy.observe(f.key,f.imu,q,dq);
        const auto begin=Clock::now();
        if (!network->infer(policy.history,raw) || !policy.filter(raw)) return stop("ONNX 推理失败");
        f.infer=duration<double,std::milli>(Clock::now()-begin).count();
        f.clipped=0;
        for (unsigned i=0;i<10;++i) {
            const double desired=policy.goal[i]/rad;
            if (!std::isfinite(desired)) return stop("策略输出异常",i);
            f.target[i]=desired;
        }
        for (unsigned i=10;i<14;++i) f.target[i]=0;
        if (Clock::now()-now>=100ms) stop("推理超期");
    }
    S288Command command(unsigned i,Time now) {
        S288Command cmd{1};
        if (!f.powered()) return cmd;
        if (now-heartbeat>2000ms || !f.imu.fresh(now) || now-last_tick>=100ms) {
            stop("发送前数据过期");
            return cmd;
        }
        double scale=f.mode==Prepare?std::clamp(duration<double>(now-start).count()/1.0,0.,1.):1.;
        double target=f.target[i];
        cmd.position=anchor[i]+profile.rotor[i]*(target-initial[i])*rad*joint::ratio;
        cmd.kp=scale*2/(joint::ratio*joint::ratio);
        cmd.kd=scale*.1/(joint::ratio*joint::ratio);
        if (!std::isfinite(target) || !S288Bus::valid_command(i,cmd)) {
            stop("驱动目标非法",i);
            return S288Command{1};
        }
        f.sent[i]=cmd.position;
        return cmd;
    }
    void feedback(unsigned i,const S288State& s,Time now,bool relaxed) {
        auto& m=motors[i];
        m.joint.observe(s,now,configs[i]);
        m.offline=false;
        m.misses=0;
        ++m.successes;
        f.feedback[i]=s;
        f.ack|=1u<<i;
        if (relaxed && s.mode==1 && !s.error && !s.timeout) f.relaxed|=1u<<i;
        f.q[i]=profile.sign[i]*joint::wrap(s.output_degrees-configs[i].zero);
        f.rotor[i]=initial[i]+profile.rotor[i]*(s.rotor_position-anchor[i])/joint::ratio/rad;
        f.speed[i]=profile.rotor[i]*s.rotor_speed/joint::ratio;
        f.torque[i]=profile.rotor[i]*s.rotor_torque*joint::ratio;
        if (f.powered() && (s.voltage<profile.min_v || s.voltage>profile.max_v)) ++vbad[i];
        else vbad[i]=0;
        if (f.active()) check(now);
    }
    void complete() {
        f.at=Clock::now();
        if (f.mode==Sampling) {
            if (f.ack!=f.relaxed) return stop("标定中断，舵机状态异常",__builtin_ctz(f.ack^f.relaxed));
            if (!f.imu.bed(f.at)) return stop("标定中断，姿态或 IMU 异常");
            if (f.at-start>5s) return stop("标定超时，5 秒内未采满 100 组");
            if (f.ack!=all) return; // 缺帧整组跳过，不能用上一次的角度补齐。
            Pose sample;
            for (unsigned i=0;i<14;++i) sample[i]=f.feedback[i].output_degrees;
            int bad=calibration.add(sample);
            if (bad>=0) return stop("标定位置不稳定",bad);
            f.count=calibration.count;
            if (f.count==100) f.mode=Saving;
        }
        if (f.active() || post) {
            ring[written++%ring.size()]=f;
            if (post && !--post) dump=true;
        }
    }
};
Robot robot;

Frame snapshot;
void save_calibration() {
    std::unique_lock<std::mutex> lock(mutex);
    if (robot.f.mode!=Saving) return;
    Configs next;
    int bad=robot.calibration.finish(next,robot.profile.sign);
    if (bad>=0) return robot.stop("标定标准差过大",bad);
    lock.unlock();
    const auto backup="joints.conf."+std::to_string(system_clock::now().time_since_epoch().count())+".bak";
    std::error_code ec;
    const bool exists=fs::exists(config_path,ec);
    if (exists) fs::copy_file(config_path,backup,ec);
    Configs readback;
    const std::string tmp="joints.conf.r4";
    bool ok=!ec && joint::save(tmp,next) && joint::load(tmp,readback);
    lock.lock();
    if (robot.f.mode!=Saving) return;
    if (!ok || rename(tmp.c_str(),config_path.c_str())!=0) return robot.stop("保存标定失败");
    configs=readback;
    config_ok=robot.mapped=robot.calibrated=true;
    robot.calibrated_at=std::time(nullptr);
    robot.f.mode=Observe;
}
template<class T> void array(std::ostream& out,const T& values) {
    out<<'[';
    bool first=true;
    for (auto value:values) {
        if (!first) out<<',';
        first=false;
        out<<value;
    }
    out<<']';
}
std::string serialize(const Frame& f,bool log=false) {
    std::ostringstream out;
    out<<std::setprecision(log?10:6);
    out<<"{\"ok\":true,\"online\":true,\"mode\":\""<<modes[f.mode]<<"\",\"ms\":"<<ms(f.at)
       <<",\"reason\":\""<<f.reason<<"\",\"axis\":"<<f.axis<<",\"ack\":"<<f.ack
       <<",\"relaxed\":"<<f.relaxed<<",\"key\":"<<f.key<<",\"count\":"<<f.count
       <<",\"cycle\":"<<f.cycle<<",\"inference\":"<<f.infer<<",\"clipped\":"<<f.clipped
       <<",\"imu\":"<<f.imu.fresh(f.at)<<",\"bed\":"<<f.imu.bed(f.at)
       <<",\"imuCalibrated\":"<<f.imu.mount.calibrated
       <<",\"imuAxes\":["<<f.imu.mount.forward<<','<<f.imu.mount.up<<']'
       <<",\"imuHz\":"<<f.imu.rate<<",\"age\":"<<ms(f.at)-ms(f.imu.stamp)
       <<",\"tilt\":"<<f.imu.tilt<<",\"raw\":";
    array(out,f.imu.raw);
    out<<",\"body\":"; array(out,f.imu.body);
    out<<",\"gravity\":"; array(out,f.imu.gravity);
    out<<",\"gyro\":"; array(out,f.imu.gyro);
    out<<",\"dps\":"; array(out,f.imu.sensor);
    out<<",\"command\":"; array(out,f.policy.ref);
    out<<",\"joints\":[";
    for (unsigned i=0;i<14;++i) {
        if (i) out<<',';
        const auto& s=f.feedback[i];
        const auto& a=axes[i];
        out<<'['<<f.q[i]<<','<<f.target[i]<<','<<s.output_degrees<<','<<s.rotor_position<<','
           <<s.rotor_speed<<','<<f.speed[i]<<','<<f.torque[i]<<','<<s.voltage<<','<<s.case_temp<<','
           <<s.winding_temp<<','<<s.error<<','<<s.warning<<','<<a.low<<','<<a.high<<','
           <<a.trip_low<<','<<a.trip_high<<','<<s.timeout<<','<<s.mode<<']';
    }
    out<<']';
    if (log) {
        out<<",\"history\":"; array(out,f.policy.history);
        out<<",\"action\":"; array(out,f.policy.action);
        out<<",\"goal\":"; array(out,f.policy.goal);
        out<<",\"sent\":"; array(out,f.sent);
    } else {
        out<<",\"mapped\":"<<robot.mapped<<",\"calibrated\":"<<robot.calibrated
           <<",\"date\":"<<robot.calibrated_at
           <<",\"verified\":"<<robot.profile.verified<<",\"approved\":"<<robot.profile.live
           <<",\"model\":"<<bool(robot.network)<<",\"sha\":\""<<hash<<"\"";
    }
    out<<'}';
    return out.str();
}
void dump_log() {
    std::unique_lock<std::mutex> lock(mutex);
    if (!robot.dump) return;
    // No writer until post-roll is saved. Commands refuse a new run while dump is pending.
    auto end=robot.written;
    lock.unlock();
    std::ofstream log("motion-"+std::to_string(std::time(nullptr))+".jsonl");
    for (auto i=end>robot.ring.size()?end-robot.ring.size():0;i<end;++i)
        log<<serialize(robot.ring[i%robot.ring.size()],true)<<'\n';
    log.close();
    lock.lock();
    if (!log) std::fprintf(stderr,"motion log write failed\n");
    robot.dump=false;
}
std::string operate(const std::string& data) {
    std::istringstream in(data);
    std::string op,token,extra;
    unsigned long long seq;
    long long issued;
    unsigned key;
    if (!(in>>op>>token>>seq>>issued>>key) || (in>>extra) || token.size()!=32 ||
        token.find_first_not_of("0123456789abcdef")!=std::string::npos || key>6) return "参数错误";
    std::lock_guard<std::mutex> lock(mutex);
    auto& r=robot;
    auto& f=r.f;
    auto now=Clock::now();
    if (op=="stop") {
        if (token!=r.session || seq<=r.sequence) return "停止请求不属于当前控制会话";
        if (f.mode!=Idle) r.stop();
        r.session.clear();
        return {};
    }
    if (issued<ms(now)-(op=="connect"?2400:500) || issued>ms(now)+50) return "指令过期";
    if (!r.session.empty() && now-r.heartbeat>2000ms) {
        r.session.clear();
        if (f.active() || f.mode==Sampling) r.stop("控制心跳超时");
    }
    if (r.session.empty() && op=="connect") {
        r.session=token;
        r.sequence=0;
        r.bedAxis=0;
    }
    if (token!=r.session) return "控制权不可用，请重新连接";
    if (seq<=r.sequence) return "旧指令";
    r.sequence=seq;
    r.heartbeat=now;
    if (op=="connect") {
        if (f.mode==Idle) f.mode=Observe;
        return {};
    }
    if (op=="command") {
        f.key=f.active() && f.mode!=Prepare?key:0;
        return {};
    }
    if (op=="reset" && f.mode==Fault) {
        // Fault releases the motor lease. Reset starts a new zero-torque scan.
        f.ack=f.relaxed=0;
        snapshot.ack=snapshot.relaxed=0;
        bus_fault=true;
        f.mode=Observe;
        f.reason="";
        f.axis=-1;
        return {};
    }
    if (f.mode!=Observe || r.post || r.dump) return "请先停止或复位保护";
    if (!f.imu.fresh(now)) return "IMU 数据失效";
    if (op=="imu-bed" || op=="imu-stand") {
        if (norm(f.imu.gyro)>12*rad) return "请扶稳后再采集";
        const int axis=f.imu.upwardAxis();
        if (!axis) return "方向不明确，请稍微摆正";
        if (op=="imu-bed") {
            r.bedAxis=axis;
            return {};
        }
        if (!r.bedAxis) return "请先采集仰卧姿态";
        Mount mount;
        if (!mount.set(r.bedAxis,axis)) return "两次采到同一轴，请扶鸭子站正";
        const std::string tmp=std::string(CONTROL_IMU_AXES)+".tmp";
        std::ofstream file(tmp);
        file<<mount.forward<<' '<<mount.up<<'\n';
        file.close();
        if (!file || rename(tmp.c_str(),CONTROL_IMU_AXES)!=0) return "IMU 方向保存失败";
        f.imu.mount=mount;
        f.imu.stable=0;
        r.bedAxis=0;
        return {};
    }
    if (bus_fault || now-snapshot.at>200ms || snapshot.relaxed!=all) return "14 轴反馈或撤力未确认";
    if (op=="calibrate") {
        if (!f.imu.bed(now)) return "请检查 R4 仰卧方向和静止状态";
        r.calibration={};
        r.start=now;
        f.count=0;
        f.mode=Sampling;
        return {};
    }
    if (op!="start" && op!="shadow") return "未知命令";
    if (!r.calibrated) return "请完成 R4 标定";
    if (!r.profile.verified) return "关节极性尚未实测确认";
    if (!r.network) return "模型校验失败";
    if (op=="start" && !r.profile.live) return "电气参数和台架验收未确认";
    if (op=="start") for (unsigned i=0;i<14;++i) {
        const auto& s=f.feedback[i];
        if (s.error) return "舵机硬件故障";
        if (s.case_temp>=r.profile.case_c || s.winding_temp>=r.profile.winding_c) return "舵机温度过高";
        if (s.voltage<r.profile.min_v || s.voltage>r.profile.max_v) return "供电电压异常";
    }
    r.home={};
    r.guard={};
    r.vbad={};
    r.late=0;
    for (unsigned i=0;i<14;++i) {
        r.initial[i]=f.q[i];
        r.anchor[i]=f.feedback[i].rotor_position;
        f.rotor[i]=r.initial[i];
    }
    f.policy={};
    f.key=0;
    f.target=r.initial;
    r.start=now;
    r.written=0;
    f.mode=op=="shadow"?Shadow:Prepare;
    return {};
}
int endpoint(const std::string& name,int type) {
    sockaddr_un addr{};
    if (!unix_address(addr,name)) return -1;
    unlink(name.c_str());
    int fd=socket(AF_UNIX,type|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
    if (fd<0 || bind(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)) ||
        (type==SOCK_SEQPACKET && listen(fd,8))) {
        if (fd>=0) close(fd);
        return -1;
    }
    return fd;
}
void ipc(int activation,int commands_fd,int state,int cli) {
    std::vector<int> clients;
    Time next{};
    while (running) {
        pollfd ports[]={{activation,POLLIN,0},{commands_fd,POLLIN,0},{state,POLLIN,0},{cli,POLLIN,0}};
        poll(ports,4,5);
        for (int i:{1,0}) if (ports[i].revents&POLLIN) {
            sockaddr_un addr{};
            socklen_t len=sizeof(addr);
            char wire[256];
            auto n=recvfrom(ports[i].fd,wire,sizeof(wire),MSG_TRUNC,reinterpret_cast<sockaddr*>(&addr),&len);
            if (n<=0 || n>ssize_t(sizeof(wire))) continue;
            std::string data(wire,size_t(n)),reply;
            if (data=="status") {
                Frame current;
                { std::lock_guard<std::mutex> lock(mutex); current=snapshot; }
                reply=serialize(current);
            }
            else {
                auto error=operate(data);
                reply=!error.empty()?std::string("{\"ok\":false,\"error\":\"")+error+"\"}":"{\"ok\":true}";
            }
            sendto(ports[i].fd,reply.data(),reply.size(),MSG_NOSIGNAL,reinterpret_cast<sockaddr*>(&addr),len);
        }
        if (ports[2].revents&POLLIN) {
            int fd=accept4(state,nullptr,nullptr,SOCK_CLOEXEC|SOCK_NONBLOCK);
            if (fd>=0) {
                if (clients.size()<8) clients.push_back(fd);
                else close(fd);
            }
        }
        if (ports[3].revents&POLLIN) {
            int fd=accept4(cli,nullptr,nullptr,SOCK_CLOEXEC|SOCK_NONBLOCK);
            if (fd>=0) {
                pollfd p{fd,POLLIN,0};
                char buf[128];
                auto n=poll(&p,1,8)>0?recv(fd,buf,sizeof(buf),0):-1;
                std::string cmd=n>0?std::string(buf,size_t(n)):"";
                std::string reply="ERR 63astra: use motion console";
                if (cmd=="status") reply=request(cmd);
                if (cmd=="stop" || cmd=="lock-all") {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (robot.f.mode!=Idle) robot.stop();
                    robot.session.clear();
                    reply="OK zero torque requested";
                }
                send(fd,reply.data(),reply.size(),MSG_NOSIGNAL);
                close(fd);
            }
        }
        save_calibration();
        dump_log();
        if (!clients.empty() && Clock::now()>=next) {
            next=Clock::now()+33ms;
            Frame current;
            { std::lock_guard<std::mutex> lock(mutex); current=snapshot; }
            const auto text=serialize(current);
            clients.erase(std::remove_if(clients.begin(),clients.end(),[&](int fd) {
                if (send(fd,text.data(),text.size(),MSG_NOSIGNAL)>=0 || errno==EAGAIN) return false;
                close(fd);
                return true;
            }),clients.end());
        }
    }
    for (int fd:clients) close(fd);
}

void imu_input(int& fd,Time now,const char* path) {
    static Time retry{};
    if (fd<0 && now>=retry) {
        retry=now+250ms;
        sockaddr_un addr{};
        if (!unix_address(addr,path)) return;
        fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
        if (fd>=0 && connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))) {
            close(fd);
            fd=-1;
        }
    }
    auto& imu=robot.f.imu;
    for (int k=0;k<32 && fd>=0;++k) {
        uint8_t bytes[273];
        auto size=recv(fd,bytes,sizeof(bytes),MSG_TRUNC);
        if (size<0 && (errno==EAGAIN || errno==EINTR)) break;
        if (size<=0) {
            close(fd);
            fd=-1;
            imu.stable=0;
            break;
        }
        At32ImuState sample;
        if (size<18 || size>ssize_t(sizeof(bytes)) || !imu_frame::decode_imu_frame(bytes+8,size-8,sample)) {
            imu.stable=0;
            continue;
        }
        int64_t ns;
        std::memcpy(&ns,bytes,8);
        Time stamp{nanoseconds(ns)};
        const double dt=duration<double>(stamp-imu.stamp).count();
        if (stamp>Clock::now() || stamp<now-150ms) { imu.stable=0; continue; }
        if (imu.update(sample,stamp) && robot.f.active() && dt>0 && dt<=.15)
            robot.f.policy.heading(imu,dt);
    }
}
} // namespace

int run(const char* runtime,int listener) {
    const std::string dir=runtime?runtime:"/run/microduck/control";
    int activation=std::getenv("LISTEN_FDS")?3:-1;
    int cmd=endpoint(dir+"/command.sock",SOCK_DGRAM);
    int state=endpoint(dir+"/state.sock",SOCK_SEQPACKET);
    if (cmd<0 || state<0) { perror("63astra IPC"); return 1; }
    robot.load(true);
    std::thread service(ipc,activation,cmd,state,listener);
    int imu=-1;
    using microduck::bridge::Client;
    using microduck::bridge::Target;
    std::unique_ptr<Client> link;
    BridgeAxes axes;
    Time started{},next_diagnostic{},policy_due{};
    std::string owner;
    bool ready=false;
    auto next=Clock::now();
    while(running){
        std::this_thread::sleep_until(next);
        std::unique_lock<std::mutex> lock(mutex);
        auto& f=robot.f;
        const auto now=Clock::now();
        // Advance from the scheduled tick. Ordinary wake-up jitter must not
        // turn two consecutive 20 ms policy updates into 10 ms and 30 ms.
        const auto skipped=(now-next)/10ms;
        if(skipped>0){overruns+=skipped;next+=10ms*skipped;}
        const auto slot=next;
        next+=10ms;
        if(f.mode!=Idle)robot.check(now);
        if(owner!=robot.session||robot.session.empty()||f.mode==Fault){
            // Closing the owning socket cancels the lease even during the 3.2 s scan.
            if(link){link.reset();ready=false;f.ack=f.relaxed=0;}
            owner=robot.session;
        }
        if(robot.session.empty()||f.mode==Fault||f.mode==Idle){
            if(imu>=0){close(imu);imu=-1;f.imu.stable=0;}
            if(f.mode!=Idle){robot.complete();snapshot=f;}
            continue;
        }
        imu_input(imu,now,IMU_FAST_SOCK);
        try{
            if(!link){
                auto pending=std::make_unique<Client>();
                bus_fault=true;
                snapshot.ack=snapshot.relaxed=f.ack=f.relaxed=0;
                // Do not hold the control mutex across discovery or UART resynchronization.
                lock.unlock();
                pending->start(0);
                lock.lock();
                if(!running||owner!=robot.session||robot.session.empty()||f.mode==Fault)continue;
                link=std::move(pending);
                started=Clock::now();
            }
            if(!ready){
                f.at=Clock::now();snapshot=f;
                if(now-started>5s)throw std::runtime_error("motor scan timeout");
                if(now-started<3s)continue;
                auto group=link->first();
                if(!group.powered||!group.count)continue;
                axes.discover(group);
                ready=true;bus_fault=false;
                policy_due=slot;next_diagnostic=now;
            }
            // The policy and its filter history are 50 Hz. Replace the motor group at 100 Hz.
            const bool policy_tick=slot>=policy_due;
            if(policy_tick){
                do{policy_due+=20ms;}while(policy_due<=slot);
                robot.tick(now);
            }
            if(f.mode==Fault){link.reset();ready=false;f.ack=f.relaxed=0;f.at=Clock::now();snapshot=f;continue;}
            f.ack=f.relaxed=0;
            std::array<Target,14> targets{};
            if(f.powered()){
                for(unsigned i=0;i<targets.size();i++){
                    const auto cmd=robot.command(i,Clock::now());
                    if(!f.powered())break;
                    targets[i]=axes.target(i,cmd);
                }
            }
            const bool relaxed=!f.powered();
            if(!running)break;
            const auto group=link->drive(targets.data(),relaxed?0:targets.size(),false);
            const auto received=Clock::now();
            // The fast feedback carries angle and speed. Read the detailed pages
            // separately for temperature, warning and torque, never for position.
            if(received>=next_diagnostic){
                axes.update_diagnostics(link->motors());
                next_diagnostic=received+100ms;
            }
            for(unsigned i=0;i<targets.size();i++){
                auto& motor=motors[i];
                S288State state{};
                motor.last_mode=1;
                if(!relaxed)++motor.foc_sent;
                if(axes.feedback(i,group,state)){
                    robot.feedback(i,state,received,relaxed);
                }else{
                    ++motor.failures;
                    if(++motor.misses>=8)motor.offline=true;
                    if(f.active()||f.mode==Sampling)robot.stop("缺少本轮关节反馈",i);
                }
            }
            // The 100 Hz publication can contain newer IMU data even
            // in the half-cycle between two policy updates.
            f.at=Clock::now();
            if(policy_tick)robot.complete();
            snapshot=f;
            ++rounds;
        }catch(const std::exception& e){
            if(!lock.owns_lock())lock.lock();
            link.reset();ready=false;bus_fault=true;
            if(owner==robot.session&&!owner.empty()){
                robot.stop("MCU 总线中断，请检查后重新连接");
                f.ack=f.relaxed=0;
                f.at=Clock::now();
                snapshot=f;
            }
            std::fprintf(stderr,"MDB1: %s\n",e.what());
        }
    }
    link.reset();
    service.join();
    if (imu>=0) close(imu);
    close(cmd);
    close(state);
    return 0;
}
} // namespace astra
