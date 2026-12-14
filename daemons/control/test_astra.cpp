#include "astra.hpp"
#include <iostream>
#include <stdexcept>
using namespace astra;
static void expect(bool ok) { if (!ok) throw std::runtime_error("63astra regression"); }
int main(int argc,char** argv) {
try {
    // Slumped/arbitrary pose measured on 63astra. Homing ramps cleanly from any pose without range rejection.
    const Pose folded{26.02,9.38,-61.85,41.04,2.81,-4.86,-5.53,61.72,27.34,1.72,-45.60,-44.01,-5.92,5.54};
    Homing home;
    Pose target=folded;
    Attitude supported;
    supported.tilt=45;
    for (int tick=0;tick<100;++tick) {
        expect(!home.advance(folded,target,supported));
        for (unsigned i=0;i<14;++i) {
            expect(std::abs(target[i])<=std::abs(folded[i])+1e-9);
        }
    }
    expect(target==Pose{});
    // Still tilted > 35°: holds stand pose instead of timing out or entering balance prematurely.
    for (int tick=0;tick<20;++tick) expect(!home.advance(folded,target,supported));
    supported.tilt=25;
    for (int tick=0;tick<4;++tick) expect(!home.advance(folded,target,supported));
    expect(home.advance(folded,target,supported));
    Calibration cal;
    Pose q{},signs{};
    signs.fill(1);
    for (int i=0;i<100;++i) {
        q[0]=i%2?359.9:.1;
        expect(cal.add(q)==-1);
    }
    auto cfg=joint::defaults();
    cfg[0].calibrated=true;
    cfg[0].zero=30;
    expect(cal.finish(cfg,signs)==-1 && std::abs(joint::wrap(cfg[0].zero))<1e-6);
    q[3]=.6;
    expect(cal.add(q)==3);
    Attitude imu;
    At32ImuState s;
    s.mask=10;
    s.flags=1;
    s.quaternion={.5,-.5,.5,.5};
    auto now=Clock::now();
    s.filtered={-3,-1,2};
    for (int i=0;i<5;++i) {
        s.seq++;
        now+=5ms;
        expect(imu.update(s,now));
    }
    expect(imu.tilt==0 && imu.gyro==Vec{rad,2*rad,3*rad} && imu.fresh(now+100ms) && !imu.fresh(now+151ms));
    expect(imu.upwardAxis()==-1);
    s.filtered={};
    s.quaternion={.70710678f,-.70710678f,0,0};
    ++s.seq;
    expect(imu.update(s,now+5ms) && imu.bed(now+5ms));
    expect(imu.upwardAxis()==-2);
    // Check all 24 right-handed axis permutations, including the 180° cases.
    for (int front=-3;front<=3;++front) for (int top=-3;top<=3;++top) {
        Attitude test;
        bool ok=test.mount.set(front,top);
        expect(ok==(front && top && std::abs(front)!=std::abs(top)));
        if (!ok) continue;
        const auto [a,b,c,d]=test.mount.ib;
        s.quaternion={float(a),float(-b),float(-c),float(-d)};
        s.filtered={1,2,3};
        expect(test.update(s,now) && test.tilt<1e-5 && test.upwardAxis()==top);
        expect(test.gyro[0]==front*rad && test.gyro[2]==top*rad);
        s.quaternion={float((a-c)/std::sqrt(2.)),float((d-b)/std::sqrt(2.)),
                      float((-a-c)/std::sqrt(2.)),float((-d-b)/std::sqrt(2.))};
        ++s.seq;
        expect(test.update(s,now+5ms) && test.upwardAxis()==front && test.gravity[0]<-.99999);
    }
    Guard guard;
    imu.tilt=55;
    expect(!guard.fall(imu,now) && !guard.fall(imu,now+300ms));
    imu.tilt=65;
    expect(!guard.fall(imu,now) && !guard.fall(imu,now+150ms) && guard.fall(imu,now+200ms));
    Policy p;
    Legs pos{}, vel{}, raw{};
    pos[4]=.5f;
    p.observe(2,imu,pos,vel);
    expect(p.history[0]==-.08f && std::abs(p.history[3]+1)<1e-6 && p.history[13]==.5f && p.history[40]==1);
    for (int i=41;i<205;++i) expect(p.history[i]==p.history[i%41]);
    raw.fill(1);
    expect(p.filter(raw) && std::abs(p.goal[0]-.175)<1e-6);
    p.observe(0,imu,pos,vel);
    expect(p.history[164]==0 && p.history[193]==1 && p.history[203]>0 && p.phase==0);
    raw[2]=NAN;
    expect(!p.filter(raw));
    if (argc==4) {
        Policy replay;
        std::ofstream trace(std::string(argv[3])+".policy",std::ios::binary);
        Network net(argv[1]);
        std::ifstream input(argv[2],std::ios::binary);
        std::ofstream output(argv[3],std::ios::binary);
        History h;
        int count=0;
        while (input.read(reinterpret_cast<char*>(h.data()),sizeof(h))) {
            expect(net.infer(h,raw));
            output.write(reinterpret_cast<char*>(raw.data()),sizeof(raw));
            std::copy_n(h.begin(),3,imu.gravity.begin());
            std::copy_n(h.begin()+3,3,imu.gyro.begin());
            std::copy_n(h.begin()+6,10,pos.begin());
            std::copy_n(h.begin()+16,10,vel.begin());
            replay.observe((count/11)%7,imu,pos,vel);
            trace.write(reinterpret_cast<char*>(replay.history.data()),sizeof(replay.history));
            expect(replay.filter(raw));
            trace.write(reinterpret_cast<char*>(replay.goal.data()),sizeof(replay.goal));
            replay.heading(imu,.02);
            ++count;
        }
        expect(count==512 && output.good() && trace.good());
        std::cout<<count<<" ONNX vectors\n";
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
}
