import { useCallback, useEffect, useRef, useState } from 'react'
import { formatFixed as fmt, postCommand, useModuleStream } from '@/lib/api'
import { AstraModel, color, type Packet } from './AstraModel'
import './control.css'

const states: Record<string,string> = {
  idle:'未接管', observe:'零力矩观察', sampling:'标定采集中', saving:'正在保存',
  prepare:'起站准备', balance:'原地平衡', walk:'行走', shadow:'影子推理 · 零力矩', fault:'保护锁定',
}
const names = ['右踝','右膝','右髋俯仰','右髋横滚','右髋偏航','左踝','左膝','左髋俯仰','左髋横滚','左髋偏航','颈根俯仰','头部俯仰','头部偏航','头部横滚']
const keys = ['','w','s','a','d','q','e']
const labels = ['回站','前进','后退','左移','右移','左转','右转']
const all = (1<<14)-1
const token = () => Array.from(crypto.getRandomValues(new Uint8Array(16)), b=>b.toString(16).padStart(2,'0')).join('')
const list = (v: number[]) => v.map(n=>fmt(n,3)).join('  ')
const axisName = (axis:number) => (axis<0?'−':'+')+'XYZ'[Math.abs(axis)-1]

export function ControlView({onLinkStatus}: {onLinkStatus:(text:string,online:boolean)=>void}) {
  const [p,setPacket] = useState<Packet>()
  const [owner,setOwner] = useState(false)
  const [imuStep,setImuStep] = useState<0|1|2>(0)
  const [notice,setNotice] = useState('')
  const [inspect,setInspect] = useState(false)
  const [pendingStop,setPendingStop] = useState(false)
  const session = useRef('')
  const seq = useRef(0)
  const pressed = useRef(new Map<string,number>())
  const busy = useRef(false)
  const moving = useRef(false)
  const latest = useRef<Packet | undefined>(undefined)
  useModuleStream<Packet>('control',true,packet=>{
    if (packet.online) {
      moving.current=['prepare','balance','walk','shadow'].includes(packet.mode)
      if (!moving.current) pressed.current.clear()
      if (!moving.current && packet.relaxed===all) setPendingStop(false)
    }
    latest.current=packet
    setPacket(packet)
    onLinkStatus(packet.online ? '已连接' : '未接管', packet.online)
  })
  const stop = useCallback(()=>{
    const id=session.current
    pressed.current.clear()
    session.current=''
    setImuStep(0)
    setOwner(false)
    if (!id) return
    setPendingStop(true)
    setNotice('')
    void fetch('/api/control/stop',{method:'POST',keepalive:true,headers:{'Content-Type':'application/json'},
      body:JSON.stringify({session:id,seq:++seq.current,key:0})})
      .then(r=>{if (!r.ok && !session.current) setPendingStop(true)}).catch(()=>setPendingStop(true))
  },[])
  const send = useCallback(async(action:string)=>{
    if (busy.current && action==='command') return
    const id=action==='connect'?token():session.current
    if (!id) return
    busy.current=true
    const key=pressed.current.size===1 ? [...pressed.current.values()][0] : 0
    const r=await postCommand('control',action,{session:id,seq:++seq.current,key})
    busy.current=false
    if (action!=='connect' && id!==session.current) return
    if (!r.ok) {
      if (action==='command') stop()
      setNotice(r.error)
      return
    }
    if (action==='connect') {
      session.current=id
      setOwner(true)
    }
    if (action==='imu-bed') setImuStep(2)
    if (action==='imu-stand') setImuStep(0)
    if (action!=='command') setNotice('')
  },[stop])
  useEffect(()=>{
    const pulse=window.setInterval(()=>{
      if (!session.current) return
      if (!latest.current?.online && moving.current) return stop()
      void send('command')
    },55)
    const down=(e:KeyboardEvent)=>{
      if (!session.current || e.repeat || e.ctrlKey || e.altKey || e.metaKey) return
      if (e.code==='Space' || e.key==='Escape') { e.preventDefault(); stop(); return }
      const key=keys.indexOf(e.key.toLowerCase())
      if (key>0 && ['balance','walk','shadow'].includes(latest.current?.mode||'')) {
        e.preventDefault()
        pressed.current.set(e.code,key)
        void send('command')
      }
    }
    const up=(e:KeyboardEvent)=>{ if (pressed.current.delete(e.code)) void send('command') }
    const releaseKeys=()=>{ if (pressed.current.size) { pressed.current.clear(); void send('command') } }
    const blur=()=>releaseKeys()
    const visible=()=>{ if (document.hidden) releaseKeys() }
    window.addEventListener('keydown',down)
    window.addEventListener('keyup',up)
    window.addEventListener('blur',blur)
    window.addEventListener('pagehide',stop)
    document.addEventListener('visibilitychange',visible)
    return ()=>{
      window.clearInterval(pulse)
      window.removeEventListener('keydown',down)
      window.removeEventListener('keyup',up)
      window.removeEventListener('blur',blur)
      window.removeEventListener('pagehide',stop)
      document.removeEventListener('visibilitychange',visible)
      stop()
    }
  },[send,stop])
  const online=p?.online
  const mode=online?p.mode:'idle'
  const ready=owner && mode==='observe' && p?.relaxed===all
  const canStart=ready && !imuStep && !!p?.verified && !!p.calibrated && !!p.model && !!p.imu
  const active=['balance','walk','shadow'].includes(mode)
  const powered=active && mode!=='shadow' || mode==='prepare'
  const release=(id:number)=>{if (pressed.current.delete('p'+id)) void send('command')}
  const live = !!online && !!p.ms
  const count = live ? p.joints.filter((_,i)=>p.ack & (1<<i)).length : 0
  const sampling = mode==='sampling'|| mode==='saving'
  const alert = online && p.reason ? p.reason+(p.axis>=0?' · '+names[p.axis]:'') :
    pendingStop ? '撤力未确认' : notice || (active && powered && p && p.tilt>45?'机身倾角过大':'')
  const hint = !live ? '连接前请扶稳机身' : !p.imu ? 'IMU 无有效数据' :
    mode==='prepare' ? (p.tilt>35?'站姿已回正，扶正机身进入平衡':'正在平稳回正站姿…') :
    imuStep===1 ? '让鸭子仰卧在 R4 床上，保持静止' :
    imuStep===2 ? '扶住躯干站正即可，不用完全垂直' :
    !p.mapped || !p.calibrated ? '请放入 R4 标定床' :
    !p.verified ? (p.imuCalibrated?'关节方向待核验':'关节方向与 IMU 待核验') :
    !p.approved ? '带力运行尚未开放' :
    ready ? '点击开始运行即可从当前姿态平稳回正' : ''
  const rowData = inspect && live ? p.joints : undefined
  return <section id="page-control" role="tabpanel" className="astra">
    <div className="duck-workspace">
      <div className="duck-studio">
        <header className="duck-head">
          <div className="duck-title"><DuckMark/><h2>63astra</h2></div>
          <span className={'duck-state '+(mode==='fault'?'bad':live?'on':'')}><i/>{states[mode]}</span>
          <span className="duck-count">舵机 <b>{count}</b> / 14</span>
        </header>
        <AstraModel packet={p}/>
        <Attitude packet={live?p:undefined}/>
      </div>

      <aside className="duck-console">
        <div className="duck-section">
          <header><h3>设备</h3>
            <details className="duck-help">
              <summary>标定说明 <span>?</span></summary>
              <p>拆出电池，接外部电源。装好头壳，理顺线束，确认头、腿和双脚跟贴实 R4。仰卧静止后点击标定，保持不动，最长 5 秒。</p>
            </details>
          </header>
          <div className="duck-pair">
            <button className="duck-action connect" disabled={owner} onClick={()=>void send('connect')}>
              <Icon name={owner?'check':'link'}/>{owner?'已接管':'零力矩观察'}
            </button>
            {mode==='fault' ?
              <button className="duck-action" disabled={!owner || p?.relaxed!==all} onClick={()=>void send('reset')}>复位保护</button> :
              <button className="duck-action calibration" disabled={!!imuStep||!ready||!p?.bed} onClick={()=>void send('calibrate')}>
                <Icon name="target"/>{sampling?'标定 '+p?.count+'%':'R4 一键标定'}
              </button>}
          </div>
          {sampling && <progress max={100} value={p?.count}/>}
          <div className="duck-imu-setup">
            {imuStep===0 ?
              <button className="duck-action" disabled={!owner || mode!=='observe' || !p?.imu}
                onClick={()=>{setNotice(''); setImuStep(1)}}>
                <Icon name="sensor"/>IMU 姿态标定
                {live && !!p.imuCalibrated && <small>已标定</small>}
              </button> :
              <>
                <button className="duck-action connect" disabled={!owner || mode!=='observe' || !p?.imu}
                  onClick={()=>void send(imuStep===1?'imu-bed':'imu-stand')}>
                  {imuStep===1?'1 / 2　采集仰卧':'2 / 2　采集站姿并保存'}
                </button>
                <button onClick={()=>{setImuStep(0); setNotice('')}}>取消</button>
              </>}
          </div>
          <div className="duck-message" role="status" data-level={alert?'bad':'normal'}>
            {alert || (sampling?'请保持静止':hint || (p?.relaxed===all?'零力矩已应答':''))}
          </div>
        </div>

        <div className="duck-drive">
          <header><h3>运动</h3><span>{active?'松开回站':'按住移动'}</span></header>
          <div className="duck-pad">
            {[5,1,6,3,2,4].map(i=><button key={i} disabled={!active || !owner}
              aria-label={labels[i]} title={labels[i]} aria-pressed={active && p?.key===i}
              onContextMenu={e=>e.preventDefault()}
              onPointerDown={e=>{
                e.currentTarget.setPointerCapture(e.pointerId)
                pressed.current.set('p'+e.pointerId,i)
                void send('command')
              }}
              onPointerCancel={e=>release(e.pointerId)} onPointerUp={e=>release(e.pointerId)}
              onLostPointerCapture={e=>release(e.pointerId)}>
              <Icon name={keys[i]}/><kbd>{keys[i].toUpperCase()}</kbd>
            </button>)}
          </div>
        </div>
        <div className="duck-run">
          <div className="duck-pair">
            <button className="duck-action start" disabled={!canStart || !p?.approved} onClick={()=>void send('start')}>
              <Icon name={canStart && p?.approved?'play':'lock'}/>开始运行
            </button>
            <button className="duck-action stop" disabled={!owner} onClick={()=>stop()}>
              <Icon name="stop"/>停止撤力
            </button>
          </div>
          <p>停止、关闭页面或断连会撤力；切出窗口自动停步。<kbd>Esc</kbd></p>
        </div>
      </aside>
    </div>
    <div className="duck-details">
      <details onToggle={e=>setInspect(e.currentTarget.open)}>
        <summary><Icon name="wave"/>关节数据 <small>{count} / 14</small><Icon name="expand"/></summary>
        <div className="duck-table">
          <table>
            <thead><tr>{['ID / 关节','实测 °','目标 °','误差 °','速度 rad/s','编码器 °','转子 rad','转速 rad/s','估算 N·m','电压 V','壳 / 绕组 ℃','状态'].map(s=><th key={s}>{s}</th>)}</tr></thead>
            <tbody>{names.map((name,i)=>{
              const row=rowData?.[i]
              const ok=!!(live && (p.ack & (1<<i)))
              const q=ok && p?.calibrated
              return <tr key={name} style={{color:row?color(row,ok):''}}>
                <td>{i.toString().padStart(2,'0')} {name}</td>
                {row && ok ? <>
                  <td>{q?fmt(row[0],2):'—'}</td><td>{powered||mode==='shadow'?fmt(row[1],2):'—'}</td>
                  <td>{powered?fmt(row[1]-row[0],2):'—'}</td>
                  {[5,2,3,4,6,7].map(k=><td key={k}>{fmt(row[k],2)}</td>)}
                  <td>{row[8]} / {row[9]}</td><td>{row[10]||row[11]||row[16]?'错误 '+row[10]+' / 告警 '+row[11]+' / 超时 '+row[16]:!q?'未标定':row[0]<row[14]||row[0]>row[15]?'越界':'在线'}</td>
                </>:<td colSpan={11}>反馈不可用</td>}
              </tr>
            })}</tbody>
          </table>
        </div>
      </details>
      <details>
        <summary><Icon name="sensor"/>IMU 与运行详情 <small>{live && p.imu?fmt(p.imuHz,0)+' Hz':'—'}</small><Icon name="expand"/></summary>
        {!live?<p className="duck-empty">等待连接</p>:<div className="duck-readings">
          <dl>
            <dt>IMU 四元数</dt><dd>{list(p.raw)}</dd>
            <dt>机身四元数</dt><dd>{list(p.body)}</dd>
            <dt>重力投影</dt><dd>{list(p.gravity)}</dd>
            <dt>角速度 rad/s</dt><dd>{list(p.gyro)}</dd>
            <dt>机身轴</dt><dd>X 前 · Y 左 · Z 上</dd>
            <dt>IMU 极性</dt><dd>前 {axisName(p.imuAxes[0])} · 上 {axisName(p.imuAxes[1])} · {p.imuCalibrated?'已标定':'默认'}</dd>
            <dt>正方向</dt><dd>左抬 · 前倾 · 左转</dd>
            <dt>数据年龄</dt><dd>{p.age} ms</dd>
            <dt>当前倾角</dt><dd>{fmt(p.tilt,1)}°</dd>
          </dl>
          <dl>
            <dt>上次标定</dt><dd>{p.calibrated?new Date(p.date*1000).toLocaleString():'待标定'}</dd>
            <dt>关节 / 带力</dt><dd>{p.verified?'已核验':'待实测'} / {p.approved?'已批准':'未开放'}</dd>
            <dt>控制 / 推理</dt><dd>{fmt(p.cycle,1)} / {fmt(p.inference,2)} ms</dd>
            <dt>速度指令</dt><dd>{list(p.command)}</dd>
            <dt>策略</dt><dd>63astra_walk · express/0420</dd>
            <dt>模型校验</dt><dd>{p.model?'通过':'失败'} · {p.sha}</dd>
            <dt>舵机</dt><dd>{powered?'正在带力':p.relaxed===all?'零力矩已应答':'撤力未确认'}</dd>
          </dl>
          <button className="duck-action" disabled={!canStart} onClick={()=>void send('shadow')}>零力矩影子推理</button>
        </div>}
      </details>
    </div>
  </section>
}

const icons: Record<string,string> = {
  w:'M12 20V4m-7 7 7-7 7 7', s:'M12 4v16m-7-7 7 7 7-7',
  a:'M20 12H4m7-7-7 7 7 7', d:'M4 12h16m-7-7 7 7-7 7',
  q:'M20 19v-5a6 6 0 0 0-6-6H4m5-5L4 8l5 5', e:'M4 19v-5a6 6 0 0 1 6-6h10m-5-5 5 5-5 5',
  check:'M4 12l5 5L20 6',link:'M9 15l6-6m-5-2 2-2a5 5 0 0 1 7 7l-2 2m-3 3-2 2a5 5 0 0 1-7-7l2-2',
  target:'M12 2v5m0 10v5M2 12h5m10 0h5M4 12a8 8 0 1 0 16 0 8 8 0 1 0-16 0M11 12h2',
  lock:'M7 10V7a5 5 0 0 1 10 0v3M5 10h14v11H5zM12 14v3',
  play:'M6 4l14 8-14 8z',stop:'M5 5h14v14H5z',expand:'M6 9l6 6 6-6',
  wave:'M2 12h5l3-8 4 16 3-8h5', sensor:'M4 5h16v14H4zM1 9h3m16 0h3M1 15h3m16 0h3M9 9h6v6H9z',
}
function Icon({name}:{name:string}) {
  return <svg aria-hidden="true" width="19" height="19" viewBox="0 0 24 24"
    fill={name==='stop'||name==='play'?'currentColor':'none'} stroke="currentColor" strokeWidth="1.8"
    strokeLinecap="round" strokeLinejoin="round"><path d={icons[name]}/></svg>
}
function DuckMark() {
  return <svg viewBox="0 0 44 36" width="39" height="32" aria-hidden="true">
    <path d="M3 23C3 10 9 4 20 4h4c11 0 17 6 17 19v3a5 5 0 0 1-5 5H8a5 5 0 0 1-5-5Z" fill="#ffc260"/>
    <path d="M8 23c0-7 5-11 12-11h4c7 0 12 4 12 11v3H8Z" fill="#123645"/>
    <circle cx="22" cy="20" r="5" fill="#79ecdd"/><circle cx="22" cy="20" r="2.6" fill="#123645"/>
  </svg>
}
function Attitude({packet:p}:{packet?:Packet}) {
  const [w,x,y,z]=p?.body ?? [1,0,0,0]
  const deg=180/Math.PI
  const pitch=Math.asin(Math.max(-1,Math.min(1,2*(w*y-z*x))))*deg
  const vertical=Math.abs(pitch)>87
  const angles=[Math.atan2(2*(w*x+y*z),1-2*(x*x+y*y))*deg,pitch,
    Math.atan2(2*(w*z+x*y),1-2*(y*y+z*z))*deg]
  return <div className="duck-attitude">
    {['横滚','俯仰','航向'].map((label,i)=>{
      const valid=!!p?.imu && (!vertical || i===1)
      const angle=valid?angles[i]:0
      return <div className="duck-meter" key={label} title={vertical && i!==1?'接近竖直俯仰，横滚和航向无法独立判读':undefined}>
        <svg viewBox="0 0 52 52" aria-hidden="true" opacity={valid?1:.4}>
          <circle cx="26" cy="26" r="24" stroke="currentColor" opacity=".25" fill="none"/>
          <circle cx="26" cy="26" r="21" stroke="currentColor" strokeWidth="3" strokeDasharray="1 4.498" opacity=".5" fill="none"/>
          <g transform={'rotate('+(-angle)+' 26 26)'}>
            {i===2?<path d="M26 10 34 39 26 34 18 39Z" fill="currentColor"/>:
              <path d={i===0?'M10 26h32M26 17v9':'M10 26h29m-7-6 7 6-7 6'} stroke="currentColor" fill="none" strokeWidth="2.5" strokeLinecap="round"/>}
          </g>
          {i!==2 && <circle cx="26" cy="26" r="3.3" fill="#e9faff"/>}
        </svg>
        <div><span>{label} <small>{['ROLL','PITCH','YAW'][i]}</small></span>
          <b>{valid?(Math.abs(angle)<.05?'0.0':fmt(angle,1))+'°':'—'}</b>
        </div>
      </div>
    })}
  </div>
}
