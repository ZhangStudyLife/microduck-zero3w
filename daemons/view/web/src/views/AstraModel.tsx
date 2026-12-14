import { useEffect, useRef, useState } from 'react'
import * as T from 'three'
import { GLTFLoader } from 'three/examples/jsm/loaders/GLTFLoader.js'
import { RoomEnvironment } from 'three/examples/jsm/environments/RoomEnvironment.js'
import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js'

export type Packet = {
  online: boolean; mode: string; ms: number; reason: string; axis: number
  joints: number[][]; ack: number; relaxed: number; key: number; count: number
  cycle: number; inference: number; imu: number; imuHz: number; tilt: number
  age: number; raw: number[]; body: number[]; gravity: number[]; gyro: number[]
  command: number[]; bed: number; calibrated: number; mapped: number
  imuAxes: [number,number]; imuCalibrated: number
  verified: number; approved: number; model: number; sha: string; date: number
}

export function color(row: number[], online: boolean) {
  const [q, , , , , speed, , , , , error, warning, low, high, min, max, timeout] = row
  if (!online || error || warning || timeout || q < min || q > max) return '#e44444'
  if (q < low + 2 || q > high - 2) return '#df9216'
  return Math.abs(speed) > .08 ? '#008bd5' : ''
}

type Axis = [string, number, number, number]

const views = ['透视', '正面', '侧面', '背面']
const orientations = [[.88,-.56,.31], [1,0,.03], [0,-1,.03], [-1,0,.03]]
const axisColors = ['#ffac51','#44e2c4','#80b9ff']

// A horizontal reference on the floor. It stays fixed when the body tilts.
function bearingRing() {
  const points: number[] = []
  const point = (angle: number, radius: number) =>
    points.push(Math.cos(angle)*radius,Math.sin(angle)*radius,0)
  for (let i=0;i<144;i++) {
    const a = i*Math.PI/72
    point(a,.154)
    point(a, i%12===0 ? .166 : .158)
    point(a,.149)
    point(a+Math.PI/72,.149)
  }
  const geometry = new T.BufferGeometry()
  geometry.setAttribute('position',new T.Float32BufferAttribute(points,3))
  const lines = new T.LineSegments(geometry,new T.LineBasicMaterial({
    color:0x95dce4, transparent:true, opacity:.34, depthWrite:false,
  }))
  lines.position.z = -.112
  return lines
}

export function AstraModel({ packet }: { packet?: Packet }) {
  const host = useRef<HTMLDivElement>(null)
  const compass = useRef<SVGSVGElement>(null)
  const data = useRef(packet)
  const view = useRef((_index: number) => {})
  const [error, setError] = useState('')
  const [loaded, setLoaded] = useState(false)
  const [follow, setFollow] = useState(true)
  const following = useRef(true)
  const [preset,setPreset] = useState(0)
  useEffect(() => { data.current = packet }, [packet])
  useEffect(() => { following.current = follow }, [follow])
  useEffect(() => {
    const div = host.current!
    let renderer: T.WebGLRenderer
    try { renderer = new T.WebGLRenderer({ antialias: true, alpha: true }) }
    catch { setError('WebGL 不可用，可展开关节数据'); return }
    renderer.setPixelRatio(Math.min(2, devicePixelRatio))
    renderer.toneMapping = T.ACESFilmicToneMapping
    renderer.toneMappingExposure = 1.12
    div.appendChild(renderer.domElement)
    const scene = new T.Scene()
    const camera = new T.PerspectiveCamera(32, 1, .01, 4)
    camera.up.set(0,0,1)
    const orbit = new OrbitControls(camera, renderer.domElement)
    orbit.enablePan = false
    orbit.minDistance = .19
    orbit.maxDistance = 1.45
    orbit.target.set(0,0,.023)
    const distance = () => .68/Math.min(1, camera.aspect*1.25)
    let zoomed = false
    orbit.addEventListener('start',()=>{ zoomed=true; setPreset(-1) })
    view.current = i => {
      zoomed=false
      camera.position.fromArray(orientations[i]).setLength(distance()).add(orbit.target)
      orbit.update()
      setPreset(i)
    }
    const resize = new ResizeObserver(() => {
      if (!div.clientWidth || !div.clientHeight) return
      camera.aspect = div.clientWidth / div.clientHeight
      camera.updateProjectionMatrix()
      renderer.setSize(div.clientWidth,div.clientHeight)
      if (!zoomed) camera.position.sub(orbit.target).setLength(distance()).add(orbit.target)
      orbit.update()
    })
    resize.observe(div)
    view.current(0)
    const room = new RoomEnvironment()
    const pmrem = new T.PMREMGenerator(renderer)
    const env = pmrem.fromScene(room,.04)
    scene.environment = env.texture
    scene.environmentIntensity = .76
    room.dispose()
    pmrem.dispose()
    const key = new T.DirectionalLight(0xfff0d7,2.05)
    key.position.set(.6,-.5,.9)
    const rim = new T.DirectionalLight(0xa5eaff,2.8)
    rim.position.set(-.45,.45,.32)
    scene.add(key,rim,bearingRing())
    const markers = compass.current!.querySelectorAll<SVGGElement>(':scope > g')
    const direction = new T.Vector3()
    const inverse = new T.Quaternion()
    let disposed = false
    function release(root: T.Object3D) {
      root.traverse(node => {
        if (node instanceof T.Mesh || node instanceof T.LineSegments) {
          node.geometry.dispose()
          for (const m of [node.material].flat()) m.dispose()
        }
      })
    }
    const loader = new GLTFLoader()
    Promise.all([loader.loadAsync('/static/astra.glb'),
      fetch('/static/astra.json').then(r => r.json() as Promise<Axis[]>)]).then(([model,axes])=>{
      if (disposed) return release(model.scene)
      scene.add(model.scene)
      const joints = axes.map(([name,x,y,z])=>{
        const node = model.scene.getObjectByName(name)!
        const materials = new Map<T.MeshStandardMaterial,T.MeshStandardMaterial>()
        for (const child of node.children) if (child instanceof T.Mesh) {
          const source = child.material as T.MeshStandardMaterial
          if (!materials.has(source)) materials.set(source,source.clone())
          child.material=materials.get(source)!
        }
        return {node,axis:new T.Vector3(x,y,z).normalize(),materials,target:new T.Quaternion()}
      })
      const body = new T.Quaternion()
      const identity = new T.Quaternion()
      let last=0, received=0, interval=33
      setLoaded(true)
      renderer.setAnimationLoop(now=>{
        const p=data.current
        if (p?.ms && p.ms!==last) {
          interval=Math.max(15,Math.min(60,p.ms-last))
          last=p.ms
          received=now
          if (p.imu) {
            const [w,x,y,z]=p.body
            body.set(x,y,z,w).normalize()
          }
          joints.forEach((joint,i)=>{
            const row=p.joints[i]
            const online=!!(p.ack & (1<<i))
            if (online && p.calibrated) joint.target.setFromAxisAngle(joint.axis,row[0]*Math.PI/180)
            const tint=color(row,online)
            for (const mat of joint.materials.values()) mat.emissive.set(tint || 0).multiplyScalar(.22)
          })
        }
        const fresh=p?.online && now-received<150
        const t=Math.min(1,(now-received+1)/interval)
        if (!following.current) model.scene.quaternion.copy(identity)
        else if (fresh && p.imu) model.scene.quaternion.slerp(body,t)
        if (fresh) for (const j of joints) j.node.quaternion.slerp(j.target,t)
        inverse.copy(camera.quaternion).invert()
        markers.forEach((g,i)=>{
          direction.set(0,0,0).setComponent(i,1).applyQuaternion(model.scene.quaternion).applyQuaternion(inverse)
          const x=42+direction.x*29, y=42-direction.y*29
          g.children[0].setAttribute('x2',String(x))
          g.children[0].setAttribute('y2',String(y))
          g.children[1].setAttribute('transform','translate('+x+' '+y+')')
          g.style.opacity=String(.8+.2*direction.z)
        })
        renderer.render(scene,camera)
      })
    }).catch(()=>{ if (!disposed) setError('模型加载失败') })
    return ()=>{
      disposed=true
      renderer.setAnimationLoop(null)
      resize.disconnect()
      orbit.dispose()
      release(scene)
      env.dispose()
      renderer.dispose()
      renderer.domElement.remove()
    }
  },[])
  const label=error || (!loaded?'加载模型…':!packet?.online || !packet.ms?'姿态预览':
    !packet.imu?'IMU 已过期':!follow?'固定躯干':!packet.calibrated?'关节待标定':packet.bed?'仰卧静止':'实时姿态')
  return <div className="duck-stage">
    <div className="duck-canvas" ref={host} />
    <span className="duck-caption">{label}</span>
    <button className="duck-follow" aria-pressed={follow} onClick={()=>setFollow(!follow)}>
      <i/> 跟随 IMU
    </button>
    <svg className="duck-compass" ref={compass} viewBox="0 0 84 84" aria-label="机身轴 X 前 Y 左 Z 上">
      {axisColors.map((c,i)=><g key={c}>
        <line x1="42" y1="42" stroke={c} strokeWidth="1.6"/>
        <g><circle r="8" fill={c}/><text textAnchor="middle" y="3.5" fill="#082032" fontSize="10" fontWeight="bold">{'XYZ'[i]}</text></g>
      </g>)}
      <circle cx="42" cy="42" r="3.5" fill="white"/>
    </svg>
    <div className="duck-cameras">
      {views.map((label,i)=><button key={label} aria-pressed={preset===i} onClick={()=>view.current(i)}>{label}</button>)}
    </div>
  </div>
}
