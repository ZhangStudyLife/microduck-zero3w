#include "controller.hpp"
#include <cerrno>
#include <cstdlib>
#include <sstream>

std::array<Motor,15> motors;
std::mutex mutex;
unsigned long rounds=0, overruns=0;
bool bus_fault=false, config_ok=false;
std::array<joint::Config,15> configs=joint::defaults();
const std::string config_path="joints.conf";

bool number(const std::string& text, double& value) {
    char* end=nullptr;errno=0;value=std::strtod(text.c_str(),&end);
    return !text.empty() && end==text.c_str()+text.size() && errno!=ERANGE && std::isfinite(value);
}
// 只有一个IPC线程修改配置。文件写入期间释放锁，让50Hz控制继续使用旧配置；
// 原子保存成功后再更新内存。保存失败不改变正在使用的参数。
bool persist(const std::array<joint::Config,15>& candidate, std::unique_lock<std::mutex>& guard) {
    guard.unlock();bool ok=joint::save(config_path,candidate);guard.lock();
    if(ok) configs=candidate;
    return ok;
}
std::string joint_request(std::istringstream& in, std::unique_lock<std::mutex>& guard) {
    std::string op,name,step,extra;in>>op>>name;
    unsigned id=15;
    for(unsigned i=0;i<15;++i) if(name==configs[i].name || name==std::to_string(i)) id=i;
    if(id==15) return "ERR unknown joint";
    auto& m=motors[id];auto& j=m.joint;auto& c=configs[id];auto now=Clock::now();
    if(op=="stop") {
        if(in>>extra) return "ERR unexpected arguments";
        j.stop();m.clear=false;return "OK disabled; mode0 lock, not torque-off";
    }
    if(!config_ok) return "ERR invalid joints.conf";
    if(op=="arm") {if(in>>extra)return "ERR unexpected arguments";return j.arm(c,now);}
    if(op=="home" || op=="move") {
        double value=0;
        if((op=="move" && (!(in>>extra) || !number(extra,value))) || (in>>extra))
            return "IGNORED invalid angle; target unchanged";
        return j.move(c,value);
    }
    if(op=="params") {
        if(!(in>>step)) {
            std::ostringstream out;out<<"OK kp="<<c.kp<<" kd="<<c.kd<<" kp_unit=Nm/rad kd_unit=Nm/(rad/s)";return out.str();
        }
        auto candidate=configs;
        if(!number(step,candidate[id].kp) || !(in>>step) || !number(step,candidate[id].kd) || (in>>extra))
            return "ERR expected finite KP KD";
        if(!joint::valid(candidate[id])) return "ERR KP/KD must be nonnegative and fit S288 protocol range";
        if(!persist(candidate,guard)) return "ERR saving parameters failed; previous values retained";
        // 标定期间也允许调参，避免稍后保存标定把新增益覆盖回旧值。
        if(j.stage) {j.draft.kp=c.kp;j.draft.kd=c.kd;}
        return "OK parameters saved and applied";
    }
    if(op!="calibrate" || !(in>>step) || (in>>extra)) return "ERR unknown joint operation or invalid arguments";
    if(step=="cancel") {j.stop();return "OK calibration cancelled";}
    if(step=="begin") {
        j.stop();j.draft=c;j.draft.low=-1;j.draft.high=1;j.stage=1;
        return "OK calibration started; manual poses only; mode0 is lock, not torque-off";
    }
    if(!j.fresh(now)) return "ERR no fresh valid feedback; retry this sample";
    if(step=="zero" && j.stage==1) {j.draft.zero=j.feedback.output_degrees;j.stage=2;}
    else if((step=="upper" && j.stage==2) || (step=="lower" && j.stage==3)) {
        double delta=joint::wrap(j.feedback.output_degrees-j.draft.zero);
        if(delta==0) return "ERR endpoint must differ from zero; retry this sample";
        auto candidate=j.draft;
        if(step=="upper") {candidate.direction=delta>0?1:-1;candidate.high=std::abs(delta);}
        else candidate.low=candidate.direction*delta;
        if((step=="upper" && candidate.high>=180) || (step=="lower" && !joint::valid(candidate)))
            return "ERR endpoints must surround zero and span less than 180 degrees";
        j.draft=candidate;++j.stage;
    } else if(step=="center" && j.stage==4) {
        double delta=j.q(j.draft);
        if(std::abs(delta)>5) {
            std::ostringstream out;out<<"ERR center deviation="<<delta<<" degrees; return within +/-5 and retry";return out.str();
        }
        auto candidate=configs;candidate[id]=j.draft;candidate[id].calibrated=true;
        if(!persist(candidate,guard)) return "ERR saving calibration failed; previous values retained; retry center";
        j.stop();
        std::ostringstream out;out<<"OK calibration saved zero_sensor_deg="<<c.zero<<" direction="<<c.direction
            <<" min_deg="<<c.low<<" max_deg="<<c.high;return out.str();
    } else return "ERR order: zero -> upper -> lower -> center (auto-save)";
    std::ostringstream out;out<<"OK stage="<<j.stage<<" zero_sensor_deg="<<j.draft.zero
        <<" direction="<<j.draft.direction<<" min_deg="<<j.draft.low<<" max_deg="<<j.draft.high;return out.str();
}
// IPC只更新内存目标，不打开串口。enabled是用户意图，rx_mode/error是电机报告，两者分开显示。
std::string request(const std::string& text) {
    std::istringstream in(text);std::string op,extra;in>>op;
    std::unique_lock<std::mutex> guard(mutex);
    if(op=="position" || op=="mit") return "ERR raw motion disabled; use joint move";
    if(op=="joint") return joint_request(in,guard);
    if(op=="status") {
        if(in>>extra) return "ERR unexpected arguments";
        auto now=Clock::now();std::ostringstream out;
        out<<"rounds="<<rounds<<" overruns="<<overruns<<" config_ok="<<config_ok<<" bus_fault="<<bus_fault<<'\n';
        for(unsigned id=0;id<15;++id) {
            const auto& m=motors[id];const auto& j=m.joint;const auto& f=j.feedback;const auto& c=configs[id];
            auto age=j.good==Clock::time_point{}?-1:std::chrono::duration_cast<std::chrono::milliseconds>(now-j.good).count();
            out<<"id="<<id<<" name="<<c.name<<" online="<<(!bus_fault && !m.offline && j.fresh(now))
                <<" enabled="<<j.enabled<<" reference="<<j.reference<<" calibrating="<<j.stage
                <<" calibrated="<<c.calibrated<<" age_ms="<<age<<" joint_deg="<<(c.calibrated?j.q(c):0)
                <<" target_deg="<<j.target<<" min_deg="<<c.low<<" max_deg="<<c.high
                <<" zero_sensor_deg="<<c.zero<<" direction="<<c.direction<<" kp="<<c.kp<<" kd="<<c.kd
                <<" rx_mode="<<f.mode<<" tx_mode="<<m.last_mode<<" timeout_flag="<<f.timeout
                <<" error="<<f.error<<" warning="<<f.warning<<" case_temp="<<f.case_temp<<" winding_temp="<<f.winding_temp
                <<" position="<<f.rotor_position<<" position_deg="<<f.rotor_position/joint::ratio/joint::rad
                <<" output_degrees="<<f.output_degrees<<" speed="<<f.rotor_speed<<" torque="<<f.rotor_torque
                <<" voltage="<<f.voltage<<" ok="<<m.successes<<" failures="<<m.failures
                <<" max_us="<<m.max_us<<" foc_sent="<<m.foc_sent<<'\n';
        }
        return out.str();
    }
    if(op=="lock-all") {
        if(in>>extra) return "ERR unexpected arguments";
        for(auto& m:motors){m.joint.stop();m.clear=false;}
        return "OK all disabled; mode0 lock";
    }
    unsigned id;
    if(!(in>>id) || id>=15 || (in>>extra)) return "ERR expected ID 0..14";
    if(op=="lock") {motors[id].joint.stop();motors[id].clear=false;return "OK disabled; mode0 lock";}
    if(op=="clear-timeout") {motors[id].clear=true;return "OK clear requested; enable intent unchanged";}
    return "ERR unknown command";
}
