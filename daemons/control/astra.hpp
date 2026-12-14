#pragma once
#include "controller.hpp"
#include <algorithm>
#include <memory>
#include <numeric>
#include <microduck/at32_imu.hpp>

namespace astra {
using Time = Clock::time_point;
using Vec = std::array<double,3>;
using Quat = std::array<double,4>;
using Legs = std::array<float,10>;
using History = std::array<float,205>;
using Pose = std::array<double,14>;
using Configs = std::array<joint::Config,15>;
constexpr double rad = joint::rad;
constexpr char hash[] = "1f82c54aade0e2cd76d02906c7b39148ad66f5f6ecf8117bacb231935ecba8d3";
struct Axis {
    const char* name;
    double low, high, trip_low, trip_high, slew;
};
constexpr Axis axes[] = {
    {"right_ankle",-40,50,-45,55,20}, {"right_knee",-50,85,-55,90,25},
    {"right_hip_pitch",-45,63,-50,68,25}, {"right_hip_roll",-17,27,-22,32,25},
    {"right_hip_yaw",-24,18,-29,23,20}, {"left_ankle",-50,40,-55,45,20},
    {"left_knee",-85,50,-90,55,25}, {"left_hip_pitch",-63,45,-68,50,25},
    {"left_hip_roll",-27,17,-32,22,25}, {"left_hip_yaw",-18,24,-23,29,20},
    {"neck_pitch",-22,80,-30,90,10}, {"head_pitch",-29,55,-35,65,10},
    {"head_yaw",-85,85,-170,170,10}, {"head_roll",-23,23,-30,30,10}
};
constexpr Vec commands[] = {{},{.12,0,0},{-.08,0,0},{0,.065,0},{0,-.065,0},{0,0,.60},{0,0,-.60}};
template<class T> double norm(const T& v) {
    return std::sqrt(std::inner_product(v.begin(),v.end(),v.begin(),0.));
}
// Signed sensor axes: ±1 = ±X, ±2 = ±Y, ±3 = ±Z. No continuous trim.
struct Mount {
    int forward=-2, up=-1; // GH up, components facing left
    Vec x{0,-1,0}, y{0,0,1}, z{-1,0,0};
    Quat ib{.5,.5,-.5,-.5};
    bool calibrated=false;

    bool set(int front, int top) {
        if (front < -3 || front > 3 || top < -3 || top > 3 ||
            !front || !top || std::abs(front)==std::abs(top)) return false;
        forward=front;
        up=top;
        x={};
        z={};
        x[std::abs(front)-1]=front>0?1:-1;
        z[std::abs(top)-1]=top>0?1:-1;
        // Body axes in sensor coordinates. Left = up × forward.
        y={z[1]*x[2]-z[2]*x[1], z[2]*x[0]-z[0]*x[2], z[0]*x[1]-z[1]*x[0]};
        ib={1+x[0]+y[1]+z[2], y[2]-z[1], z[0]-x[2], x[1]-y[0]};
        // At 180° the rotation axis is a nonzero column of I + R.
        if (ib[0]==0) {
            if (x[0]!=-1) ib={0,1+x[0],x[1],x[2]};
            else if (y[1]!=-1) ib={0,y[0],1+y[1],y[2]};
            else ib={0,0,0,1};
        }
        const double length=norm(ib);
        for (auto& v:ib) v/=length;
        calibrated=true;
        return true;
    }
};
struct Attitude {
    Mount mount;
    Time stamp{};
    unsigned seq=0, stable=0, hz_count=0;
    Time hz_start{};
    Quat raw{}, body{1,0,0,0};
    Vec gyro{}, gravity{}, sensor{};
    double tilt=0, rate=0;
    bool fresh(Time now) const { return stable>=5 && now>=stamp && now-stamp<=150ms; }
    bool bed(Time now) const { return fresh(now) && gravity[0]<-std::cos(10*rad) && norm(gyro)<=3*rad; }
    int upwardAxis() const {
        // Read directly from the sensor quaternion, independent of any prior mounting.
        const auto [w,x,y,z]=raw;
        const Vec vertical{2*(x*z-w*y),2*(y*z+w*x),w*w-x*x-y*y+z*z};
        for (int i=0;i<3;++i)
            if (std::abs(vertical[i])>norm(vertical)*std::sqrt(.5))
                return vertical[i]>0?i+1:-i-1;
        return 0;
    }
    bool update(const At32ImuState& s, Time at) {
        Quat q;
        std::copy_n(s.quaternion.begin(),4,q.begin());
        const double len=norm(q);
        Vec w{s.filtered[0],s.filtered[1],s.filtered[2]};
        if (!s.valid() || (s.mask&10)!=10 || !(len>.98 && len<1.02) || !std::isfinite(norm(w))
            || (stable && (at<=stamp || int32_t(s.seq-seq)<=0))) {
            stable=0;
            return false;
        }
        if (at-stamp>150ms) stable=0;
        if (!stable) { hz_start=at; hz_count=0; rate=0; }
        else ++hz_count;
        if (at-hz_start>=250ms) {
            rate=hz_count/std::chrono::duration<double>(at-hz_start).count();
            hz_start=at;
            hz_count=0;
        }
        ++stable;
        stamp=at;
        seq=s.seq;
        sensor=w;
        raw=q;
        auto project=[&](const Vec& axis) {
            return std::inner_product(w.begin(),w.end(),axis.begin(),0.)*rad;
        };
        gyro={project(mount.x),project(mount.y),project(mount.z)};
        for (auto& v:q) v/=len;
        const auto [a,b,c,d]=q;
        const auto [s0,s1,s2,s3]=mount.ib;
        // q_WB = q_WI * q_IB
        body={a*s0-b*s1-c*s2-d*s3, a*s1+b*s0+c*s3-d*s2,
              a*s2-b*s3+c*s0+d*s1, a*s3+b*s2-c*s1+d*s0};
        const auto [r,x,y,z]=body;
        gravity={2*(r*y-x*z),-2*(y*z+r*x),2*(x*x+y*y)-1};
        tilt=std::acos(std::clamp(-gravity[2],-1.,1.))/rad;
        return true;
    }
};
struct Calibration {
    Pose first{}, last{}, lo{}, hi{}, sum{}, squares{}, sine{}, cosine{};
    unsigned count=0;
    int add(const Pose& sample) {
        if (!count) first=sample;
        last=sample;
        for (unsigned i=0;i<14;++i) {
            double d=joint::wrap(sample[i]-first[i]);
            lo[i]=std::min(lo[i],d);
            hi[i]=std::max(hi[i],d);
            if (!std::isfinite(d) || hi[i]-lo[i]>.5) return int(i);
            sum[i]+=d;
            squares[i]+=d*d;
            sine[i]+=std::sin(sample[i]*rad);
            cosine[i]+=std::cos(sample[i]*rad);
        }
        ++count;
        return -1;
    }
    int finish(Configs& candidate, const Pose& signs) const {
        if (count!=100) return 14;
        for (unsigned i=0;i<14;++i) {
            if (squares[i]/count-std::pow(sum[i]/count,2)>.15*.15) return int(i);
            const auto& axis=axes[i];
            double zero=std::fmod(std::atan2(sine[i],cosine[i])/rad+360.,360.);
            candidate[i]={axis.name,true,zero,int(signs[i]),axis.low,axis.high,2,.1};
        }
        candidate[14]=joint::defaults()[14];
        return -1;
    }
};
class Network {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    explicit Network(const std::string& file);
    ~Network();
    bool infer(const History&, Legs&);
};
struct Policy {
    History history{};
    Legs action{}, goal{}, speed{};
    Vec ref{};
    double phase=0, error=0, integral=0, correction=0;
    int previous=-1;
    void observe(unsigned key,const Attitude& imu,const Legs& q,const Legs& velocity) {
        const bool first=previous<0;
        ref=commands[key];
        if (previous!=int(key)) error=integral=correction=0;
        previous=int(key);
        if (key>=1 && key<=4) {
            integral=std::clamp(integral+error*.02,-.18,.18);
            correction+=.18*(std::clamp(-1.3*error-.32*integral,-.17,.17)-correction);
            ref[2]=correction;
        }
        for (unsigned i=0;i<10;++i)
            speed[i]=first?0:float(speed[i]+(velocity[i]-speed[i])*(1-std::exp(-20./14)));
        std::move(history.begin()+41,history.end(),history.begin());
        auto frame=history.begin()+164;
        std::copy(ref.begin(),ref.end(),frame);
        std::copy(imu.gravity.begin(),imu.gravity.end(),frame+3);
        std::copy(imu.gyro.begin(),imu.gyro.end(),frame+6);
        std::copy(q.begin(),q.end(),frame+9);
        std::copy(speed.begin(),speed.end(),frame+19);
        std::copy(action.begin(),action.end(),frame+29);
        frame[39]=float(std::sin(phase));
        frame[40]=float(std::cos(phase));
        if (first) for (int i=0;i<164;i+=41) std::copy_n(frame,41,history.begin()+i);
        phase=key?std::fmod(phase+2*M_PI*1.8*.02,2*M_PI):0;
    }
    void heading(const Attitude& imu,double dt) {
        if (previous<1 || previous>4) return;
        const auto& g=imu.gravity;
        error-=dt*(g[1]*imu.gyro[1]+g[2]*imu.gyro[2])/std::max(.5,1-g[0]*g[0]);
    }
    bool filter(const Legs& raw) {
        constexpr double low[]={-40,-50,-45,-17,-24,-50,-85,-63,-27,-18};
        constexpr double high[]={50,85,63,27,18,40,50,45,17,24};
        if (!std::isfinite(norm(raw))) return false;
        action=raw;
        for (unsigned i=0;i<10;++i) {
            const double x=std::clamp(.35*std::clamp(raw[i],-1.f,1.f),low[i]*rad,high[i]*rad);
            goal[i]+=float(.5*(x-goal[i]));
        }
        return true;
    }
};
// Smoothly ramp every joint from its current pose back to 0° stand, then hand over once upright.
struct Homing {
    unsigned step=0, settled=0;

    bool advance(const Pose& initial,Pose& target,const Attitude& imu) {
        if (step<100) {
            ++step;
            for (unsigned i=0;i<14;++i) target[i]=initial[i]*(1-step/100.);
            return false;
        }
        for (unsigned i=0;i<14;++i) target[i]=0;
        if (imu.tilt<=35) ++settled;
        else settled=0;
        return settled>=5;
    }
};
struct Guard {
    Time tilted{};
    bool fall(const Attitude& imu, Time now) {
        if (imu.tilt<=60) tilted={};
        else if (tilted==Time{}) tilted=now;
        return tilted!=Time{} && now-tilted>=200ms;
    }
};
int run(const char* tty,const char* spi,const char* runtime,int listener);
}
