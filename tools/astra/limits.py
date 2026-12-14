"""Instrument simulate.py in a fresh copy of 63astra_RL after export.py."""
from pathlib import Path

path = Path("simulate.py")
source = path.read_text()
start = source.index("        if cmd==8:")
stop = source.index("        phase=", start)
source = source.replace(source[start:stop], """        # Real V1 holds the four upper joints at stand.
        if t == 0:
            applied=np.zeros(10)
            streak=np.zeros(10)
            clips=np.zeros(10)
            peak_step=np.zeros(10)
            vmax=np.zeros(10)
            tracking=np.zeros(10)
            protect=set()
            tilt_count=0
        limit=np.array([12,17,17,17,10]*2)
        requested=np.clip(np.degrees(goal[:10]),[-23,-23,-23,-16.75,-20,-23,-23,-23,-22,-16],
                                                 [23,23,23,22,16,23,23,23,17,20])
        delta=requested-applied
        peak_step=np.maximum(peak_step,abs(delta))
        clips+=abs(delta)>limit
        streak=(streak+1)*(abs(delta)>limit)
        if max(streak)>=3 or max(abs(delta))>20:protect.add("step")
        prev[:10]=np.radians(applied)
        applied+=np.clip(delta,-limit,limit)
        raw=goal.copy()
        goal[:10]=np.radians(applied)
""")
source = source.replace("        if dump:trace", """        pos=np.degrees(d.qpos[7::2]+d.qpos[8::2])[[4,3,2,1,0,9,8,7,6,5,10,11,12,13]]
        vmax=np.maximum(vmax,abs(np.degrees(d.qvel[va[:10]])))
        tracking=np.maximum(tracking,abs(applied-pos[:10]))
        if (pos<[-28,-30,-30,-20,-23,-28,-30,-30,-26,-18,-17,-17,-40,-15]).any() or (pos>[28,30,30,26,18,28,30,30,20,23,20,20,40,15]).any():
            protect.add('position')
            print('position',case,cmd,t,pos,file=sys.stderr)
        g=-R[2]
        wx,wy=d.qvel[3:5]
        rising=np.degrees((g[0]*wy-g[1]*wx)/max(.01,np.sin(np.radians(tilt))))
        if tilt>20 and tilt+.06*rising>35:protect.add('prediction')
        tilt_count=(tilt_count+1) if tilt>25 else 0
        if tilt>35 or tilt_count>=4:protect.add('tilt')
        goal=raw
        if dump:trace""").replace("return dict(hold=", """return dict(protect=sorted(protect),peak_step=peak_step.tolist(),clips=clips.tolist(),vmax=vmax.tolist(),tracking=tracking.tolist(),hold=""")
path.write_text(source)
