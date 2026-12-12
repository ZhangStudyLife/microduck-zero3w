import { useCallback, useEffect, useRef, useState, type FormEvent, type KeyboardEvent, type PointerEvent } from 'react'
import {
  GlassButton,
  GlassButtonGroup,
  GlassButtonGroupItem,
  GlassLens,
  GlassTabs,
} from '@/components/liquid-glass'
import { RangeSlider } from '@/components/liquid-glass/controls/RangeSlider'
import { Switch } from '@/components/liquid-glass/controls/Switch'
import { FieldInput, FieldSelect } from '@/components/FormField'
import { postCommand, useModuleStream, type NoticeState } from '@/lib/api'
import { firstFrame } from '@/lib/timing'
import { usePageReady } from '@/lib/presence'
import {
  CheckIcon,
  Cube3DIcon,
  Grid2DIcon,
  ResetIcon,
  SaveIcon,
  ScanIcon,
  SleepIcon,
  WakeIcon,
} from '@/lib/icons'

interface TofPacket {
  online?: boolean
  valid?: boolean
  state?: string
  age_ms?: number
  seq?: number
  device?: string
  resolution?: number
  grid?: number
  freq_hz?: number
  actual_fps?: number
  spi_hz?: number
  spi_read_us?: number
  integration_ms?: number
  sharpener_pct?: number
  target_order?: string
  ranging_mode?: string
  idle_sleep_ms?: number
  hflip?: boolean
  vflip?: boolean
  rotate_deg?: number
  min_mm?: number
  center_mm?: number
  valid_count?: number
  reconnects?: number
  disconnects?: number
  spi_errors?: number
  error?: string
  distance_mm?: number[]
  status?: number[]
  signal?: number[]
  sigma_mm?: number[]
}

interface TofDraft {
  resolution: number
  freq_hz: number
  integration_ms: number
  sharpener_pct: number
  target_order: 'closest' | 'strongest'
  ranging_mode: 'continuous' | 'autonomous'
  rotate_deg: number
  idle_sleep_ms: number
  spi_hz: number
  hflip: boolean
  vflip: boolean
}

const DEFAULT_DRAFT: TofDraft = {
  resolution: 64,
  freq_hz: 15,
  integration_ms: 5,
  sharpener_pct: 14,
  target_order: 'closest',
  ranging_mode: 'continuous',
  rotate_deg: 0,
  idle_sleep_ms: 0,
  spi_hz: 3000000,
  hflip: false,
  vflip: false,
}

const STATE_NAMES: Record<string, string> = {
  ranging: '在线',
  initializing: '初始化中',
  power_saved: '硬件休眠',
  sleeping: '等待接入',
  debouncing: '确认接入',
  offline: '服务离线',
  unavailable: '服务离线',
  error: '硬件异常',
}

const STATUS_NAMES: Record<number, string> = {
  0: '数据尚未更新',
  1: 'SPAD 信号过低',
  2: '目标相位异常',
  3: '标准差过大',
  4: '目标一致性失败',
  5: '有效',
  6: '尚未做距离折返校正',
  7: '信号率一致性失败',
  8: '目标信号率过低',
  9: '有效（大脉冲）',
  10: '本帧有效，上帧无目标',
  11: '测量一致性失败',
  12: '目标受锐化影响而模糊',
  13: '目标数据不一致',
  255: '无目标',
}

const DEFAULT_ANGLE = -0.6
const DEFAULT_PITCH = 0.64

type TofViewProps = {
  active: boolean
  theme: 'light' | 'dark'
  onLinkStatus: (label: string, online: boolean) => void
}

export function TofView({ active, theme, onLinkStatus }: TofViewProps) {
  const ready = usePageReady()
  const [tofState, setTofState] = useState<TofPacket>({ state: 'unavailable' })
  const [draft, setDraft] = useState<TofDraft>(DEFAULT_DRAFT)
  const [dirty, setDirty] = useState(false)
  const [busy, setBusy] = useState(false)
  const [notice, setNotice] = useState<NoticeState>({ text: '', error: false })
  const [mode, setMode] = useState<'2d' | '3d'>('2d')
  const [scaleMax, setScaleMax] = useState(2500)
  const [showNumbers, setShowNumbers] = useState(false)
  const [probe, setProbe] = useState(-1)
  const [locked, setLocked] = useState(false)

  const canvasRef = useRef<HTMLCanvasElement>(null)
  const stateRef = useRef<TofPacket>(tofState)
  const modeRef = useRef<'2d' | '3d'>(mode)
  const scaleRef = useRef(scaleMax)
  const numbersRef = useRef(showNumbers)
  const probeRef = useRef(probe)
  const lockedRef = useRef(locked)
  const dirtyRef = useRef(dirty)
  const busyRef = useRef(busy)

  const angleRef = useRef(DEFAULT_ANGLE)
  const pitchRef = useRef(DEFAULT_PITCH)
  const levelsRef = useRef<number[]>([])
  const rafRef = useRef(0)
  const lastDrawRef = useRef(0)
  const hitRef = useRef<(x: number, y: number) => number>(() => -1)
  const dragRef = useRef<{ x: number; y: number; angle: number; pitch: number; moved: boolean } | null>(null)

  stateRef.current = tofState
  modeRef.current = mode
  scaleRef.current = scaleMax
  numbersRef.current = showNumbers
  probeRef.current = probe
  lockedRef.current = locked
  dirtyRef.current = dirty
  busyRef.current = busy

  const scheduleDraw = useCallback(() => {
    if (!active || document.hidden || rafRef.current) return
    rafRef.current = requestAnimationFrame((timestamp) => {
      rafRef.current = 0
      const canvas = canvasRef.current
      if (!canvas || !window.scenes) return
      const s = stateRef.current
      const max = scaleRef.current
      const distances = s.valid && s.distance_mm ? s.distance_mm : []
      let moving = false
      if (modeRef.current === '3d') {
        const blend = 1 - Math.exp(-Math.min(50, timestamp - lastDrawRef.current || 16) / 40)
        if (levelsRef.current.length !== distances.length) {
          levelsRef.current = distances.map(() => 0.04)
        }
        distances.forEach((mm, i) => {
          const h = mm < 0 ? 0.04 : 0.04 + 3.15 * (1 - Math.min(mm / max, 1))
          const diff = h - levelsRef.current[i]
          if (Math.abs(diff) > 0.015) {
            levelsRef.current[i] += blend * diff
            moving = true
          } else {
            levelsRef.current[i] = h
          }
        })
      }
      lastDrawRef.current = timestamp
      hitRef.current = window.scenes.tof(canvas, s, {
        mode: modeRef.current,
        max,
        numbers: numbersRef.current,
        selected: probeRef.current,
        azimuth: angleRef.current,
        pitch: pitchRef.current,
        levels: levelsRef.current,
      })
      if (s.valid && s.state === 'ranging') firstFrame('tof')
      if (moving) scheduleDraw()
    })
  }, [active])

  const applyServerState = useCallback(
    (next: TofPacket) => {
      const maxAge = Math.max(200, 2000 / (next.freq_hz || 15))
      const age = next.age_ms ?? -1
      if (next.valid && (age < 0 || age > maxAge || next.state !== 'ranging')) {
        next = { ...next, valid: false, distance_mm: [] }
      }
      const prev = stateRef.current
      if (prev.grid !== next.grid || !next.valid) {
        lockedRef.current = false
        probeRef.current = -1
        levelsRef.current = []
        setLocked(false)
        setProbe(-1)
      }
      stateRef.current = next
      setTofState(next)

      const waiting = next.state === 'ranging' && !next.valid
      const label = waiting ? '等待有效帧' : STATE_NAMES[next.state || ''] || '等待状态'
      onLinkStatus(label, next.state === 'ranging' && !!next.valid)

      if (!dirtyRef.current && !busyRef.current && next.resolution) {
        const maxFreq = next.resolution === 64 ? 15 : 60
        setDraft({
          resolution: next.resolution,
          freq_hz: Math.min(next.freq_hz ?? 15, maxFreq),
          integration_ms: next.integration_ms ?? 5,
          sharpener_pct: next.sharpener_pct ?? 14,
          target_order: next.target_order === 'strongest' ? 'strongest' : 'closest',
          ranging_mode: next.ranging_mode === 'autonomous' ? 'autonomous' : 'continuous',
          rotate_deg: next.rotate_deg ?? 0,
          idle_sleep_ms: next.idle_sleep_ms ?? 0,
          spi_hz: next.spi_hz ?? 3000000,
          hflip: Boolean(next.hflip),
          vflip: Boolean(next.vflip),
        })
      }
      scheduleDraw()
    },
    [onLinkStatus, scheduleDraw],
  )

  useModuleStream<TofPacket>('tof', active, applyServerState)

  useEffect(() => {
    if (!active || !ready) {
      if (rafRef.current) {
        cancelAnimationFrame(rafRef.current)
        rafRef.current = 0
      }
      dragRef.current = null
      levelsRef.current = []
      setTofState({ state: 'unavailable' })
      if (canvasRef.current) canvasRef.current.width = canvasRef.current.width
      return
    }
    scheduleDraw()
  }, [active, ready, mode, scaleMax, showNumbers, probe, theme, scheduleDraw])

  useEffect(() => {
    const canvas = canvasRef.current
    if (!canvas) return
    const ro = new ResizeObserver(() => scheduleDraw())
    ro.observe(canvas)
    return () => ro.disconnect()
  }, [scheduleDraw])

  const updateDraft = (patch: Partial<TofDraft>) => {
    setDraft((prev) => {
      const merged = { ...prev, ...patch }
      const limit = merged.resolution === 64 ? 15 : 60
      if (merged.freq_hz > limit) merged.freq_hz = limit
      return merged
    })
    setDirty(true)
    setNotice({ text: '参数待应用', error: false })
  }

  const runAction = async (action: 'scan' | 'sleep' | 'wake' | 'reset') => {
    if (busy) return
    setBusy(true)
    setNotice({ text: '执行中…', error: false })
    const res = await postCommand<{ ok: boolean; status?: TofPacket }>('tof', action, {})
    setBusy(false)
    if (!res.ok) {
      setNotice({ text: res.error, error: true })
      return
    }
    setNotice({ text: '指令已提交', error: false })
    if (res.data.status) applyServerState(res.data.status)
  }

  const handleSubmit = async (e: FormEvent) => {
    e.preventDefault()
    if (busy) return
    setBusy(true)
    setNotice({ text: '执行中…', error: false })
    const payload = {
      resolution: Number(draft.resolution),
      freq_hz: Number(draft.freq_hz),
      integration_ms: Number(draft.integration_ms),
      sharpener_pct: Number(draft.sharpener_pct),
      target_order: draft.target_order,
      ranging_mode: draft.ranging_mode,
      rotate_deg: Number(draft.rotate_deg),
      idle_sleep_ms: Number(draft.idle_sleep_ms),
      spi_hz: Number(draft.spi_hz),
      hflip: Boolean(draft.hflip),
      vflip: Boolean(draft.vflip),
    }
    const res = await postCommand<{ ok: boolean; status?: TofPacket }>('tof', 'set', payload)
    setBusy(false)
    if (!res.ok) {
      setNotice({ text: res.error, error: true })
      return
    }
    setDirty(false)
    dirtyRef.current = false
    setNotice({ text: '参数已提交', error: false })
    if (res.data.status) applyServerState(res.data.status)
  }

  const handleSave = async () => {
    if (busy) return
    setBusy(true)
    setNotice({ text: '执行中…', error: false })
    const res = await postCommand('tof', 'save', {})
    setBusy(false)
    if (!res.ok) {
      setNotice({ text: res.error, error: true })
      return
    }
    setNotice({ text: '参数已保存', error: false })
  }

  const pointerZone = (e: PointerEvent<HTMLCanvasElement>) => {
    const rect = e.currentTarget.getBoundingClientRect()
    return hitRef.current(e.clientX - rect.left, e.clientY - rect.top)
  }

  const handlePointerDown = (e: PointerEvent<HTMLCanvasElement>) => {
    e.currentTarget.setPointerCapture(e.pointerId)
    dragRef.current = {
      x: e.clientX,
      y: e.clientY,
      angle: angleRef.current,
      pitch: pitchRef.current,
      moved: false,
    }
  }

  const handlePointerMove = (e: PointerEvent<HTMLCanvasElement>) => {
    const d = dragRef.current
    if (d && mode === '3d') {
      const dx = e.clientX - d.x
      const dy = e.clientY - d.y
      if (Math.hypot(dx, dy) > 4) d.moved = true
      if (d.moved) {
        angleRef.current = d.angle + dx * 0.012
        pitchRef.current = Math.max(0.25, Math.min(1.35, d.pitch + dy * 0.008))
      }
      scheduleDraw()
    } else if (!locked && !d) {
      setProbe(pointerZone(e))
    }
  }

  const handlePointerUp = (e: PointerEvent<HTMLCanvasElement>) => {
    const d = dragRef.current
    if (d && !d.moved) {
      const zone = pointerZone(e)
      const nextLock = zone >= 0 && (!locked || probe !== zone)
      setLocked(nextLock)
      setProbe(zone)
    }
    dragRef.current = null
    scheduleDraw()
  }

  const handleKeyDown = (e: KeyboardEvent<HTMLCanvasElement>) => {
    if (!tofState.valid || !tofState.grid) return
    const g = tofState.grid
    const steps: Record<string, number> = { ArrowLeft: -1, ArrowRight: 1, ArrowUp: -g, ArrowDown: g }
    if (!(e.key in steps) && e.key !== 'Escape') return
    e.preventDefault()
    if (e.key === 'Escape') {
      setLocked(false)
      setProbe(-1)
      return
    }
    setLocked(true)
    setProbe((prev) => Math.max(0, Math.min(g * g - 1, prev < 0 ? 0 : prev + steps[e.key])))
  }

  const grid = tofState.grid || 8
  const meters = Boolean(tofState.valid)
  const detected = meters && probe >= 0 && probe < grid * grid
  const zoneCoord = detected ? `(${Math.floor(probe / grid) + 1}, ${(probe % grid) + 1})` : '—'
  const zoneMm = detected && tofState.distance_mm ? tofState.distance_mm[probe] : -1
  const zoneDistText = zoneMm >= 0 ? `${zoneMm} mm` : '—'
  const zoneCode = detected && tofState.status ? tofState.status[probe] : null
  const zoneStatusText = zoneCode === null ? '—' : `${zoneCode} · ${STATUS_NAMES[zoneCode] || '无效'}`
  const zoneSignalText = detected && tofState.signal ? String(tofState.signal[probe]) : '—'
  const zoneSigmaText = detected && tofState.sigma_mm ? String(tofState.sigma_mm[probe]) : '—'

  const unavailable = tofState.state === 'unavailable'
  const blocked = unavailable || busy || tofState.state === 'initializing'
  const freqMax = draft.resolution === 64 ? 15 : 60
  const statusLabel = STATE_NAMES[tofState.state || ''] || '等待状态'
  const plotMessage =
    tofState.state === 'ranging'
      ? '等待测距帧'
      : tofState.error && tofState.error !== '-'
        ? '传感器通信异常'
        : statusLabel

  return (
    <section id="page-tof" role="tabpanel" aria-labelledby="tab-tof" hidden={!active}>
      <div className="grid grid-cols-1 items-start gap-5 lg:grid-cols-[minmax(0,1.48fr)_minmax(340px,1fr)]">
        {/* Left: Optical Depth Viewport + Probe + KPIs */}
        <div className="panel-surface overflow-hidden">
          <div className="flex flex-wrap items-center justify-between gap-3 border-b border-[var(--line-subtle)] px-5 py-3.5">
            <div className="flex items-center gap-2.5">
              <h2 className="text-[15px] font-semibold tracking-tight text-[var(--text)]">深度视图</h2>
              <span
                id="tof-grid-label"
                className="mono inline-flex h-6 items-center rounded-full border border-[var(--line)] bg-[var(--surface-subtle)] px-2.5 text-[11.5px] font-semibold text-[var(--muted)]"
              >
                {grid} × {grid}
              </span>
            </div>

            <div
              role="radiogroup"
              aria-label="深度视图模式"
              data-glass-host=""
              className="relative isolate inline-flex items-center gap-1 rounded-full bg-black/[0.05] p-1 dark:bg-white/[0.08]"
            >
              <GlassLens value={mode} orientation="horizontal" />
              <button
                type="button"
                role="radio"
                id="tof-2d"
                data-tof-view="2d"
                aria-checked={mode === '2d'}
                aria-pressed={mode === '2d'}
                onClick={() => setMode('2d')}
                className={`relative inline-flex h-8 cursor-pointer items-center justify-center gap-1.5 rounded-full px-3.5 text-[13px] font-semibold whitespace-nowrap transition-colors outline-none select-none [[data-glass-moving]_&]:transition-none focus-visible:ring-2 focus-visible:ring-[#3291FF] ${
                  mode === '2d'
                    ? 'text-neutral-900 dark:text-white [[data-glass-traveling]_&]:text-neutral-500 dark:[[data-glass-traveling]_&]:text-neutral-400'
                    : 'text-neutral-500 hover:text-neutral-900 dark:text-neutral-400 dark:hover:text-white'
                }`}
              >
                {mode === '2d' && (
                  <span
                    aria-hidden="true"
                    data-glass-highlight=""
                    className="absolute inset-0 rounded-full bg-white shadow-xs dark:bg-neutral-700 [[data-glass-moving]_&]:opacity-0"
                  />
                )}
                <Grid2DIcon className="relative z-20 size-3.5" />
                <span className="relative z-20">热力矩阵</span>
              </button>
              <button
                type="button"
                role="radio"
                id="tof-3d"
                data-tof-view="3d"
                aria-checked={mode === '3d'}
                aria-pressed={mode === '3d'}
                onClick={() => setMode('3d')}
                className={`relative inline-flex h-8 cursor-pointer items-center justify-center gap-1.5 rounded-full px-3.5 text-[13px] font-semibold whitespace-nowrap transition-colors outline-none select-none [[data-glass-moving]_&]:transition-none focus-visible:ring-2 focus-visible:ring-[#3291FF] ${
                  mode === '3d'
                    ? 'text-neutral-900 dark:text-white [[data-glass-traveling]_&]:text-neutral-500 dark:[[data-glass-traveling]_&]:text-neutral-400'
                    : 'text-neutral-500 hover:text-neutral-900 dark:text-neutral-400 dark:hover:text-white'
                }`}
              >
                {mode === '3d' && (
                  <span
                    aria-hidden="true"
                    data-glass-highlight=""
                    className="absolute inset-0 rounded-full bg-white shadow-xs dark:bg-neutral-700 [[data-glass-moving]_&]:opacity-0"
                  />
                )}
                <Cube3DIcon className="relative z-20 size-3.5" />
                <span className="relative z-20">3D 地形</span>
              </button>
            </div>
          </div>

          <div className="space-y-4 p-4 sm:p-5">
            {/* Optical Stage */}
            <div className="optical-stage relative overflow-hidden rounded-2xl border border-[var(--line)]">
              <canvas
                ref={canvasRef}
                id="tof-canvas"
                tabIndex={0}
                data-mode={mode}
                aria-label="ToF 深度区域图"
                aria-describedby="tof-zone"
                onPointerDown={handlePointerDown}
                onPointerMove={handlePointerMove}
                onPointerUp={handlePointerUp}
                onPointerCancel={() => {
                  dragRef.current = null
                }}
                onPointerLeave={() => {
                  if (!locked && !dragRef.current) setProbe(-1)
                }}
                onDoubleClick={() => {
                  if (mode !== '3d') return
                  angleRef.current = DEFAULT_ANGLE
                  pitchRef.current = DEFAULT_PITCH
                  scheduleDraw()
                }}
                onKeyDown={handleKeyDown}
                className={`block h-[clamp(270px,42vw,440px)] w-full touch-none outline-none focus-visible:ring-2 focus-visible:ring-inset focus-visible:ring-[var(--accent)] ${
                  mode === '3d' ? 'cursor-grab active:cursor-grabbing' : 'cursor-crosshair'
                }`}
              />
              <span
                id="tof-plot-message"
                hidden={meters}
                className="pointer-events-none absolute top-1/2 left-1/2 -translate-x-1/2 -translate-y-1/2 rounded-full border border-[var(--line-strong)] bg-[var(--surface-elev)] px-4 py-1.5 text-xs font-medium text-[var(--text-secondary)] shadow-sm backdrop-blur-md"
              >
                {plotMessage}
              </span>
              <span
                id="tof-zone-badge"
                hidden={!detected}
                className="mono pointer-events-none absolute top-3 left-3 rounded-full border border-[var(--line-strong)] bg-[var(--surface-elev)] px-3 py-1 text-xs font-semibold text-[var(--text)] shadow-xs backdrop-blur-md"
              >
                {detected ? `${locked ? '已锁定 ' : 'Zone '}${zoneCoord} · ${zoneDistText}` : ''}
              </span>
            </div>

            {/* Gradient Legend + RangeSlider & Switch */}
            <div className="rounded-2xl border border-[var(--line-subtle)] bg-[var(--surface-subtle)] px-4 py-3">
              <div className="mono grid grid-cols-[auto_minmax(0,1fr)_auto] items-center gap-3 text-xs text-[var(--muted)]">
                <span>0 mm</span>
                <span className="tof-gradient h-2 rounded-full shadow-inner" aria-hidden="true" />
                <output id="tof-scale-label" htmlFor="tof-scale">
                  {scaleMax} mm
                </output>
              </div>
              <div className="mt-3 flex flex-wrap items-center justify-between gap-4 border-t border-[var(--line-subtle)] pt-3">
                <div className="flex min-w-[210px] flex-1 items-center gap-3">
                  <span className="shrink-0 text-xs font-medium text-[var(--muted)]">色阶上限</span>
                  <div className="relative flex-1 max-w-[220px]">
                    <RangeSlider
                      label=""
                      value={scaleMax}
                      onChange={setScaleMax}
                      min={500}
                      max={4000}
                      step={100}
                      size="sm"
                      showValue={false}
                      lensScale={0.7}
                      theme={theme}
                    />
                    <input
                      id="tof-scale"
                      type="range"
                      min={500}
                      max={4000}
                      step={100}
                      value={scaleMax}
                      onChange={(e) => setScaleMax(Number(e.target.value))}
                      className="sr-only"
                      aria-label="色阶上限"
                    />
                  </div>
                </div>
                <div className="relative inline-flex items-center gap-2.5">
                  <Switch
                    checked={showNumbers}
                    onChange={setShowNumbers}
                    label="格内数值"
                    labelSide="left"
                    size="sm"
                    theme={theme}
                  />
                  <input
                    id="tof-values"
                    type="checkbox"
                    checked={showNumbers}
                    onChange={(e) => setShowNumbers(e.target.checked)}
                    aria-label="格内数值"
                    className="sr-only"
                  />
                </div>
              </div>
            </div>

            {/* Unified 5-Cell Zone Probe Ribbon */}
            <dl
              id="tof-zone"
              className={`grid grid-cols-2 overflow-hidden rounded-2xl border transition-colors sm:grid-cols-5 ${
                detected
                  ? 'border-[var(--accent-border)] bg-[var(--accent-soft)]'
                  : 'border-[var(--line)] bg-[var(--surface-solid)]'
              }`}
            >
              {[
                { dt: '区域', id: 'tof-zone-index', val: zoneCoord },
                { dt: '距离', id: 'tof-zone-distance', val: zoneDistText },
                { dt: '状态', id: 'tof-zone-status', val: zoneStatusText },
                { dt: '信号', id: 'tof-zone-signal', val: zoneSignalText },
                { dt: 'σ', id: 'tof-zone-sigma', val: zoneSigmaText },
              ].map((cell, idx) => (
                <div
                  key={cell.id}
                  className={`px-3.5 py-2.5 ${idx > 0 ? 'border-t border-[var(--line-subtle)] sm:border-t-0 sm:border-l' : ''}`}
                >
                  <dt className="text-[11px] font-medium text-[var(--muted)]">{cell.dt}</dt>
                  <dd id={cell.id} className="mono mt-0.5 truncate text-[13px] font-semibold text-[var(--text)]">
                    {cell.val}
                  </dd>
                </div>
              ))}
            </dl>

            {/* Tiered KPI Grid */}
            <dl className="grid grid-cols-1 gap-2.5 sm:grid-cols-3">
              <div className="rounded-2xl border border-[var(--line)] bg-[var(--surface-solid)] px-4 py-3">
                <dt className="text-xs text-[var(--muted)]">最近距离</dt>
                <dd id="tof-min" className="mono mt-1 text-lg font-bold tracking-tight text-[var(--text)]">
                  {meters && (tofState.min_mm ?? -1) >= 0 ? `${tofState.min_mm} mm` : '—'}
                </dd>
              </div>
              <div className="rounded-2xl border border-[var(--line)] bg-[var(--surface-solid)] px-4 py-3">
                <dt className="text-xs text-[var(--muted)]">中心距离</dt>
                <dd id="tof-center" className="mono mt-1 text-lg font-bold tracking-tight text-[var(--text)]">
                  {meters && (tofState.center_mm ?? -1) >= 0 ? `${tofState.center_mm} mm` : '—'}
                </dd>
              </div>
              <div className="rounded-2xl border border-[var(--line)] bg-[var(--surface-solid)] px-4 py-3">
                <dt className="text-xs text-[var(--muted)]">有效区域</dt>
                <dd id="tof-valid" className="mono mt-1 text-lg font-bold tracking-tight text-[var(--text)]">
                  {meters ? `${tofState.valid_count} / ${tofState.resolution}` : '—'}
                </dd>
              </div>

              <div className="rounded-xl border border-[var(--line-subtle)] bg-[var(--surface-subtle)] px-3.5 py-2.5">
                <dt className="text-[11px] text-[var(--muted)]">实际帧率</dt>
                <dd id="tof-fps" className="mono mt-0.5 text-sm font-semibold text-[var(--text)]">
                  {meters && tofState.actual_fps !== undefined ? `${Number(tofState.actual_fps).toFixed(1)} fps` : '—'}
                </dd>
              </div>
              <div className="rounded-xl border border-[var(--line-subtle)] bg-[var(--surface-subtle)] px-3.5 py-2.5">
                <dt className="text-[11px] text-[var(--muted)]">SPI 耗时</dt>
                <dd id="tof-spi" className="mono mt-0.5 text-sm font-semibold text-[var(--text)]">
                  {meters && tofState.spi_read_us !== undefined ? `${(tofState.spi_read_us / 1000).toFixed(2)} ms` : '—'}
                </dd>
              </div>
              <div className="rounded-xl border border-[var(--line-subtle)] bg-[var(--surface-subtle)] px-3.5 py-2.5">
                <dt className="text-[11px] text-[var(--muted)]">重连 / 断连 / SPI 错误</dt>
                <dd id="tof-counts" className="mono mt-0.5 text-sm font-semibold text-[var(--text)]">
                  {tofState.reconnects === undefined
                    ? '—'
                    : `${tofState.reconnects} / ${tofState.disconnects} / ${tofState.spi_errors}`}
                </dd>
              </div>
            </dl>
          </div>
        </div>

        {/* Right: Sensor Controls & Configuration Inspector */}
        <aside className="panel-surface overflow-hidden">
          <div className="flex items-center justify-between gap-3 border-b border-[var(--line-subtle)] px-5 py-3.5">
            <h2 className="text-[15px] font-semibold tracking-tight text-[var(--text)]">传感器</h2>
          </div>

          {/* Hardware Action Bar */}
          <div className="flex flex-wrap items-center gap-2 border-b border-[var(--line-subtle)] bg-[var(--surface-subtle)] px-5 py-3">
            <GlassButtonGroup aria-label="传感器电源与探测" size="sm" material="clear">
              <GlassButtonGroupItem
                id="tof-scan"
                data-tof-action="scan"
                disabled={blocked}
                onClick={() => runAction('scan')}
              >
                <ScanIcon />
                重新探测
              </GlassButtonGroupItem>
              <GlassButtonGroupItem
                id="tof-sleep"
                data-tof-action="sleep"
                disabled={blocked || tofState.state !== 'ranging'}
                onClick={() => runAction('sleep')}
              >
                <SleepIcon />
                硬件休眠
              </GlassButtonGroupItem>
              <GlassButtonGroupItem
                id="tof-wake"
                data-tof-action="wake"
                disabled={blocked}
                onClick={() => runAction('wake')}
              >
                <WakeIcon />
                立即唤醒
              </GlassButtonGroupItem>
            </GlassButtonGroup>

            <GlassButton
              id="tof-reset"
              data-tof-action="reset"
              size="sm"
              material="clear"
              icon={<ResetIcon />}
              iconPosition="start"
              disabled={blocked || !tofState.online}
              onClick={() => runAction('reset')}
            >
              软复位
            </GlassButton>
          </div>

          <form id="tof-form" onSubmit={handleSubmit}>
            <div className="space-y-4 p-5">
              {/* Group 1: Sampling & Optics */}
              <div className="space-y-3">
                <div className="grid grid-cols-1 gap-3 sm:grid-cols-2">
                  <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                    <span>分辨率</span>
                    <FieldSelect
                      name="resolution"
                      aria-label="分辨率"
                      value={String(draft.resolution)}
                      disabled={busy}
                      onValueChange={(v) => updateDraft({ resolution: Number(v) })}
                      options={[
                        { value: '64', label: '8 × 8' },
                        { value: '16', label: '4 × 4' },
                      ]}
                    />
                  </div>

                  <label className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                    <span>目标帧率</span>
                    <FieldInput
                      name="freq_hz"
                      type="number"
                      min={1}
                      max={freqMax}
                      value={draft.freq_hz}
                      onChange={(e) => updateDraft({ freq_hz: Number(e.target.value) })}
                      unit="Hz"
                      required
                      disabled={busy}
                    />
                  </label>

                  <label className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                    <span>积分时间</span>
                    <FieldInput
                      name="integration_ms"
                      type="number"
                      min={2}
                      max={1000}
                      value={draft.integration_ms}
                      onChange={(e) => updateDraft({ integration_ms: Number(e.target.value) })}
                      unit="ms"
                      required
                      disabled={busy}
                    />
                  </label>

                  <label className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                    <span>锐化</span>
                    <FieldInput
                      name="sharpener_pct"
                      type="number"
                      min={0}
                      max={99}
                      value={draft.sharpener_pct}
                      onChange={(e) => updateDraft({ sharpener_pct: Number(e.target.value) })}
                      unit="%"
                      required
                      disabled={busy}
                    />
                  </label>
                </div>

                <div className="grid grid-cols-1 gap-3 sm:grid-cols-2">
                  <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                    <span>目标排序</span>
                    <FieldSelect
                      name="target_order"
                      aria-label="目标排序"
                      value={draft.target_order}
                      disabled={busy}
                      onValueChange={(v) => {
                        if (v === 'closest' || v === 'strongest') updateDraft({ target_order: v })
                      }}
                      options={[
                        { value: 'closest', label: '最近目标' },
                        { value: 'strongest', label: '最强信号' },
                      ]}
                    />
                  </div>

                  <div className="grid gap-1.5">
                    <span className="text-xs font-medium text-[var(--muted)]">测距模式</span>
                    <GlassTabs
                      aria-label="测距模式"
                      size="sm"
                      className="w-full [&>button]:flex-1"
                      value={draft.ranging_mode}
                      onValueChange={(v) => updateDraft({ ranging_mode: v })}
                      options={[
                        { value: 'continuous', label: '连续' },
                        { value: 'autonomous', label: '自主' },
                      ]}
                    />
                    <input type="hidden" name="ranging_mode" value={draft.ranging_mode} />
                  </div>
                </div>
              </div>

              {/* Group 2: Spatial Orientation */}
              <div className="space-y-3 border-t border-[var(--line-subtle)] pt-4">
                <div className="grid gap-1.5">
                  <span className="text-xs font-medium text-[var(--muted)]">旋转角度</span>
                  <GlassTabs
                    aria-label="旋转角度"
                    size="sm"
                    className="w-full [&>button]:flex-1"
                    value={String(draft.rotate_deg)}
                    onValueChange={(v) => updateDraft({ rotate_deg: Number(v) })}
                    options={[
                      { value: '0', label: '0°' },
                      { value: '90', label: '90°' },
                      { value: '180', label: '180°' },
                      { value: '270', label: '270°' },
                    ]}
                  />
                  <input type="hidden" name="rotate_deg" value={draft.rotate_deg} />
                </div>

                <div className="grid grid-cols-2 gap-2.5">
                  <label className="relative flex cursor-pointer items-center justify-between gap-2 rounded-xl border border-[var(--line)] bg-[var(--field-bg)] px-3 py-2 transition-colors hover:border-[var(--line-strong)]">
                    <span className="text-xs font-medium text-[var(--text-secondary)]">水平镜像</span>
                    <Switch
                      checked={draft.hflip}
                      onChange={(checked) => updateDraft({ hflip: checked })}
                      label=""
                      size="sm"
                      disabled={busy}
                      theme={theme}
                    />
                    <input
                      type="checkbox"
                      name="hflip"
                      checked={draft.hflip}
                      disabled={busy}
                      onChange={(e) => updateDraft({ hflip: e.target.checked })}
                      aria-label="水平镜像"
                      className="absolute inset-0 z-20 m-0 size-full cursor-pointer opacity-0"
                    />
                  </label>

                  <label className="relative flex cursor-pointer items-center justify-between gap-2 rounded-xl border border-[var(--line)] bg-[var(--field-bg)] px-3 py-2 transition-colors hover:border-[var(--line-strong)]">
                    <span className="text-xs font-medium text-[var(--text-secondary)]">垂直镜像</span>
                    <Switch
                      checked={draft.vflip}
                      onChange={(checked) => updateDraft({ vflip: checked })}
                      label=""
                      size="sm"
                      disabled={busy}
                      theme={theme}
                    />
                    <input
                      type="checkbox"
                      name="vflip"
                      checked={draft.vflip}
                      disabled={busy}
                      onChange={(e) => updateDraft({ vflip: e.target.checked })}
                      aria-label="垂直镜像"
                      className="absolute inset-0 z-20 m-0 size-full cursor-pointer opacity-0"
                    />
                  </label>
                </div>
              </div>

              {/* Group 3: Power & Bus */}
              <div className="grid grid-cols-1 gap-3 border-t border-[var(--line-subtle)] pt-4 sm:grid-cols-2">
                <label className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                  <span>空闲休眠</span>
                  <FieldInput
                    name="idle_sleep_ms"
                    type="number"
                    min={0}
                    max={600000}
                    value={draft.idle_sleep_ms}
                    onChange={(e) => updateDraft({ idle_sleep_ms: Number(e.target.value) })}
                    unit="ms"
                    required
                    disabled={busy}
                  />
                </label>

                <label className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                  <span>SPI 频率</span>
                  <FieldInput
                    name="spi_hz"
                    type="number"
                    min={500000}
                    max={3000000}
                    value={draft.spi_hz}
                    onChange={(e) => updateDraft({ spi_hz: Number(e.target.value) })}
                    unit="Hz"
                    required
                    disabled={busy}
                  />
                </label>
              </div>
            </div>

            {/* Footer Action Bar */}
            <div className="space-y-2 border-t border-[var(--line-subtle)] bg-[var(--surface-subtle)] px-5 py-4">
              <div className="flex flex-wrap items-center gap-2.5">
                <GlassButton
                  id="tof-apply"
                  type="submit"
                  size="md"
                  material="tinted"
                  disabled={blocked}
                  icon={<CheckIcon />}
                  iconPosition="start"
                  className={`flex-1 bg-[#0071e3] text-white dark:bg-[#3291ff] ${
                    dirty ? 'ring-2 ring-[var(--accent-ring)]' : ''
                  }`}
                >
                  应用参数
                </GlassButton>
                <GlassButton
                  id="tof-save"
                  type="button"
                  size="md"
                  material="clear"
                  disabled={blocked || dirty}
                  icon={<SaveIcon />}
                  iconPosition="start"
                  onClick={handleSave}
                  className="flex-1"
                >
                  保存到设备
                </GlassButton>
              </div>
              <p
                id="tof-notice"
                role="status"
                data-error={notice.error ? 'true' : 'false'}
                className={`notice-pill px-1 text-xs ${notice.text ? 'pt-0.5' : 'min-h-0'}`}
              >
                {notice.text}
              </p>
            </div>
          </form>
        </aside>
      </div>
    </section>
  )
}
