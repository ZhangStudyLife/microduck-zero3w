import { useCallback, useEffect, useRef, useState, type DragEvent, type FormEvent } from 'react'
import { GlassButton, GlassButtonGroup, GlassButtonGroupItem } from '@/components/liquid-glass'
import { Checkbox } from '@/components/liquid-glass/controls/Checkbox'
import { FieldSelect } from '@/components/FormField'
import { formatFixed, formatSigned, MCU_ERRORS, postCommand, useModuleStream, type NoticeState } from '@/lib/api'
import { CheckIcon, ResetIcon, SaveIcon, ScanIcon, UploadIcon } from '@/lib/icons'
import { firstFrame } from '@/lib/timing'
import { usePageReady } from '@/lib/presence'

interface ImuStatus {
  baud: number
  rate: number
  mask: number
  cal_mode: number
  cal_state: number
  cal_error?: number
  poses: number
  samples: number
  sensor_error: number
  rx_errors: number
  tx_errors: number
  crc_errors: number
  tx_dropped: number
  missed: number
  dma_timeouts: number
  dma_errors: number
  host_overruns: number
  host_frame_errors: number
}

interface FlashState {
  stage?: string
  written?: number
  total?: number
  result?: number
  errno?: number
}

interface ImuPacket {
  online?: boolean
  age_ms?: number
  valid?: boolean
  pending?: boolean
  mask?: number
  seq?: number
  flags?: number
  sensor_error?: number
  euler?: number[]
  quaternion?: number[]
  raw?: number[]
  filtered?: number[]
  status?: ImuStatus
  flash?: FlashState
}

const CAL_STATES = ['空闲', '等待姿态', '等待稳定', '采样中', '求解中', '校准完成', '校准失败']
const BAUD_OPTIONS = [1000000, 2000000, 3000000, 6000000].map((v) => ({ value: String(v), label: String(v) }))
const RATE_OPTIONS = [10, 25, 50, 100, 200, 250, 500, 1000].map((v) => ({ value: String(v), label: `${v} Hz` }))

const validFlashFile = (file: File | null) => Boolean(file && file.size > 12 && file.size <= 57356)

type ImuViewProps = {
  active: boolean
  theme: 'light' | 'dark'
  onLinkStatus: (label: string, online: boolean) => void
}

export function ImuView({ active, theme, onLinkStatus }: ImuViewProps) {
  const ready = usePageReady()
  const [packet, setPacket] = useState<ImuPacket>({ online: false })
  const [busy, setBusy] = useState(false)
  const [baud, setBaud] = useState('2000000')
  const [rate, setRate] = useState('200')
  const [mask, setMask] = useState(1)
  const [configDirty, setConfigDirty] = useState(false)

  const [configNotice, setConfigNotice] = useState<NoticeState>({ text: '', error: false })
  const [calNotice, setCalNotice] = useState<NoticeState>({ text: '', error: false })
  const [flashNotice, setFlashNotice] = useState<NoticeState>({ text: '', error: false })
  const [debugText, setDebugText] = useState('')
  const [calParamsText, setCalParamsText] = useState('')
  const [firmwareInfo, setFirmwareInfo] = useState<{ size: number; crc32: number } | null>(null)
  const [flashFile, setFlashFile] = useState<File | null>(null)
  const [draggingFile, setDraggingFile] = useState(false)

  const canvasRef = useRef<HTMLCanvasElement>(null)
  const fileInputRef = useRef<HTMLInputElement>(null)
  const saveDialogRef = useRef<HTMLDialogElement>(null)

  const readyRef = useRef(false)
  const targetQRef = useRef<number[] | null>(null)
  const displayQRef = useRef<number[] | null>(null)
  const sizeRef = useRef({ w: 0, h: 0 })
  const rafRef = useRef(0)
  const lastTsRef = useRef(0)
  const configKeyRef = useRef('')
  const configDirtyRef = useRef(configDirty)
  const lastFlashKeyRef = useRef('')

  configDirtyRef.current = configDirty

  const scheduleDraw = useCallback(() => {
    if (!active || document.hidden || rafRef.current || !readyRef.current) return
    rafRef.current = requestAnimationFrame(function frame(now) {
      rafRef.current = 0
      if (!active || document.hidden) {
        lastTsRef.current = 0
        return
      }
      const canvas = canvasRef.current
      if (!canvas || !window.scenes) return
      const dt = lastTsRef.current ? Math.min((now - lastTsRef.current) / 1000, 0.05) : 1 / 60
      lastTsRef.current = now

      let moving = false
      const tq = targetQRef.current
      if (!tq) {
        displayQRef.current = null
      } else if (!displayQRef.current) {
        displayQRef.current = tq.slice()
      } else {
        const delta = window.scenes.quatDelta(displayQRef.current, tq)
        if (delta > 0.000004) {
          const alpha = 1 - Math.exp(-dt * 30)
          displayQRef.current = window.scenes.slerpQuat(displayQRef.current, tq, alpha)
          moving = true
        } else {
          displayQRef.current = tq.slice()
        }
      }
      window.scenes.imu(canvas, displayQRef.current, sizeRef.current.w ? sizeRef.current : null)
      if (tq) firstFrame('imu')
      if (moving) rafRef.current = requestAnimationFrame(frame)
      else lastTsRef.current = 0
    })
  }, [active])

  const syncConfig = useCallback((status?: ImuStatus, force = false) => {
    if (!status) return
    const key = `${status.baud}/${status.rate}/${status.mask}`
    if (force || (!configDirtyRef.current && key !== configKeyRef.current)) {
      setBaud(String(status.baud))
      setRate(String(status.rate))
      setMask(status.mask)
      configKeyRef.current = key
      configDirtyRef.current = false
      setConfigDirty(false)
    }
  }, [])

  const handlePacket = useCallback(
    (p: ImuPacket) => {
      readyRef.current = true
      setPacket(p)

      const flash = p.flash
      const flashKey = flash ? `${flash.stage}|${flash.result}|${flash.errno}` : ''
      if (flashKey !== lastFlashKeyRef.current) {
        lastFlashKeyRef.current = flashKey
        if (flash?.stage && flash.stage !== 'idle') setFlashNotice({ text: '', error: false })
      }
      if (flash?.stage === 'flashing') setFirmwareInfo(null)

      const fresh = Boolean(p.online && (p.age_ms ?? -1) >= 0 && (p.age_ms ?? -1) <= 200)
      const q = fresh && p.valid && window.scenes ? window.scenes.toQuaternion(p) : null
      targetQRef.current = q
      scheduleDraw()

      const statusText =
        flash?.stage === 'flashing'
          ? '升级中'
          : !p.online
            ? p.pending
              ? '待确认'
              : '离线'
            : !fresh
              ? '超时'
              : p.valid
                ? '在线'
                : '姿态无效'
      onLinkStatus(statusText, Boolean(fresh && p.valid))
      syncConfig(p.status)
    },
    [onLinkStatus, scheduleDraw, syncConfig],
  )

  useModuleStream<ImuPacket>('imu', active, handlePacket)

  useEffect(() => {
    if (!active || !ready) {
      if (rafRef.current) {
        cancelAnimationFrame(rafRef.current)
        rafRef.current = 0
      }
      lastTsRef.current = 0
      readyRef.current = false
      targetQRef.current = null
      displayQRef.current = null
      setPacket({ online: false })
      if (canvasRef.current) canvasRef.current.width = canvasRef.current.width
      return
    }
    scheduleDraw()
  }, [active, ready, theme, scheduleDraw])

  useEffect(() => {
    const canvas = canvasRef.current
    if (!canvas) return
    const ro = new ResizeObserver((entries) => {
      const rect = entries[0]?.contentRect
      if (rect && rect.width && rect.height) {
        sizeRef.current = { w: rect.width, h: rect.height }
        scheduleDraw()
      }
    })
    ro.observe(canvas)
    return () => ro.disconnect()
  }, [scheduleDraw])

  const runImuCmd = async <T = Record<string, unknown>,>(
    action: string,
    body: Record<string, unknown> | File,
    setTargetNotice: (n: NoticeState) => void,
    okText: string,
  ): Promise<T | null> => {
    if (busy) return null
    setBusy(true)
    setTargetNotice({ text: '执行中…', error: false })
    const res = await postCommand<T>('imu', action, body)
    setBusy(false)
    if (!res.ok) {
      setTargetNotice({ text: res.error, error: true })
      return null
    }
    if (okText) setTargetNotice({ text: okText, error: false })
    return res.data
  }

  const pickFlashFile = (file: File | null) => {
    setFlashFile(file)
    if (file) {
      const ok = validFlashFile(file)
      setFlashNotice({ text: ok ? '' : '升级包大小无效', error: !ok })
    }
  }

  const handleDrop = (e: DragEvent<HTMLLabelElement>) => {
    e.preventDefault()
    setDraggingFile(false)
    const file = e.dataTransfer?.files?.[0] ?? null
    if (file) pickFlashFile(file)
  }

  const handleConfigSubmit = async (e: FormEvent) => {
    e.preventDefault()
    if (!mask) {
      setConfigNotice({ text: '至少选择一组数据', error: true })
      return
    }
    const res = await runImuCmd<{ status?: ImuStatus }>(
      'set',
      { mask, baud: Number(baud), rate: Number(rate) },
      setConfigNotice,
      '已应用',
    )
    if (res?.status) syncConfig(res.status, true)
  }

  const handleFlashSubmit = async (e: FormEvent) => {
    e.preventDefault()
    if (!flashFile) {
      setFlashNotice({ text: '请先选择 .imu 升级包', error: true })
      return
    }
    if (!validFlashFile(flashFile)) {
      setFlashNotice({ text: '升级包大小无效', error: true })
      return
    }
    setFirmwareInfo(null)
    await runImuCmd('flash', flashFile, setFlashNotice, '升级请求已受理')
  }

  const fresh = Boolean(packet.online && (packet.age_ms ?? -1) >= 0 && (packet.age_ms ?? -1) <= 200)
  const q = fresh && packet.valid && window.scenes ? window.scenes.toQuaternion(packet) : null
  const angles = q && window.scenes ? window.scenes.euler(packet, q) : null
  const s = packet.status
  const flash = packet.flash
  const flashing = flash?.stage === 'flashing'
  const flashReady = validFlashFile(flashFile)

  let poseNote = ''
  if (flashing) poseNote = '固件升级中'
  else if (packet.pending) poseNote = '配置待确认，请扫描'
  else if (!packet.online) poseNote = '等待连接'
  else if (!fresh) poseNote = '数据超时'
  else if (packet.sensor_error || ((packet.flags ?? 0) & 32)) poseNote = '传感器异常'
  else if (!packet.valid && ((packet.flags ?? 0) & 64)) poseNote = '预热中'
  else if (!packet.valid) poseNote = '姿态无效'
  else if (!q) poseNote = '未启用姿态输出'

  const hasRaw = Boolean(fresh && packet.raw)
  const hasFiltered = Boolean(fresh && packet.filtered)

  const calMode = s?.cal_mode ?? 0
  const calStateIdx = s?.cal_state ?? 0
  const calLabel = [null, '陀螺', '加速度'][calMode]
  const calStateText = s ? [calLabel, CAL_STATES[calStateIdx] || '未知'].filter(Boolean).join(' · ') : '—'
  const calParts: string[] = []
  if (calMode === 1 && s) calParts.push(`${s.samples} / 60000`)
  if (calMode === 2 && s) calParts.push(`${s.poses} / 12`)
  if (s?.cal_error) calParts.push(MCU_ERRORS[s.cal_error] || `错误 ${s.cal_error}`)
  const calPct =
    calStateIdx === 5
      ? 100
      : calMode === 1 && s
        ? (100 * s.samples) / 60000
        : calMode === 2 && s
          ? (100 * s.poses) / 12
          : 0

  const calWorking = calStateIdx >= 1 && calStateIdx <= 4
  const calReady = calMode === 2 && calStateIdx === 1
  const calPermitted = {
    gyro: !calWorking,
    accel: !calWorking,
    capture: calReady,
    solve: calReady && (s?.poses ?? 0) >= 12,
    cancel: calWorking,
  }

  let flashMsg = ''
  let flashKind = ''
  let flashPct = 0
  if (flash?.stage === 'flashing') {
    flashKind = 'active'
    flashPct = (flash.total ?? 0) > 0 ? Math.min(100, Math.round((100 * (flash.written ?? 0)) / (flash.total ?? 1))) : 0
    flashMsg = `升级中 · ${flash.written} / ${flash.total} B`
  } else if (flash?.stage === 'verified') {
    flashKind = 'ok'
    flashPct = 100
    flashMsg = '升级完成，运行固件已核对'
  } else if (flash?.result) {
    flashKind = 'error'
    flashPct = (flash.total ?? 0) > 0 ? Math.min(100, Math.round((100 * (flash.written ?? 0)) / (flash.total ?? 1))) : 0
    if (flash.result === 8) flashMsg = '旧固件需先通过 SWD 安装 Bootloader'
    else if (flash.errno === 110) flashMsg = `${flash.stage} 应答超时，可重新提交同一升级包`
    else flashMsg = `${flash.stage} 失败 · ${flash.result > 0 ? `MCU ${flash.result}` : `errno ${flash.errno}`}`
  }

  return (
    <section id="page-imu" role="tabpanel" aria-labelledby="tab-imu" hidden={!active}>
      <div className="grid grid-cols-1 items-start gap-5 lg:grid-cols-[minmax(0,1fr)_356px]">
        {/* Left Column: 3D Attitude + 6-Axis + Diagnostics */}
        <div className="grid gap-5">
          <section className="panel-surface overflow-hidden">
            <div className="optical-stage relative h-[clamp(240px,38vw,420px)] overflow-hidden">
              <canvas ref={canvasRef} id="imu-canvas" aria-label="三维姿态" className="block size-full" />
              <div className="mono pointer-events-none absolute top-3.5 left-4 flex gap-3 text-xs font-bold" aria-hidden="true">
                <span className="text-rose-500">X</span>
                <span className="text-emerald-500">Y</span>
                <span className="text-sky-500">Z</span>
              </div>
              <p
                id="pose-note"
                hidden={!poseNote}
                className="pointer-events-none absolute top-1/2 left-1/2 -translate-x-1/2 -translate-y-1/2 rounded-full border border-[var(--line-strong)] bg-[var(--surface-elev)] px-4 py-1.5 text-xs font-medium text-[var(--text-secondary)] shadow-sm backdrop-blur-md"
              >
                {poseNote}
              </p>
            </div>
            <div
              aria-label="欧拉角"
              className="grid grid-cols-3 divide-x divide-[var(--line-subtle)] border-t border-[var(--line-subtle)] bg-[var(--surface-subtle)]"
            >
              {[
                { label: 'Roll', id: 'roll', val: formatSigned(angles?.[0], 2) },
                { label: 'Pitch', id: 'pitch', val: formatSigned(angles?.[1], 2) },
                { label: 'Yaw', id: 'yaw', val: formatSigned(angles?.[2], 2) },
              ].map((item) => (
                <div key={item.id} className="flex flex-wrap items-baseline justify-center gap-x-2 gap-y-0.5 px-3 py-3.5">
                  <span className="text-xs font-medium text-[var(--muted)]">{item.label}</span>
                  <strong id={item.id} className="mono text-lg font-bold text-[var(--text)]">
                    {item.val}
                  </strong>
                  <small className="text-xs text-[var(--dim)]">°</small>
                </div>
              ))}
            </div>
          </section>

          <section className="panel-surface overflow-hidden">
            <div className="flex items-center justify-between border-b border-[var(--line-subtle)] px-5 py-3.5">
              <h2 className="text-[14px] font-semibold text-[var(--text)]">六轴</h2>
              <span id="imu-seq" className="mono text-xs text-[var(--dim)]">
                {fresh && packet.mask ? `# ${packet.seq}` : '# —'}
              </span>
            </div>
            <div className="grid grid-cols-1 divide-y divide-[var(--line-subtle)] md:grid-cols-2 md:divide-x md:divide-y-0">
              {[
                { title: '陀螺仪', unit: '°/s', cols: ['Gx', 'Gy', 'Gz'], offset: 0, prefix: 'gyro' },
                { title: '加速度计', unit: 'g', cols: ['Ax', 'Ay', 'Az'], offset: 3, prefix: 'accel' },
              ].map((grp) => (
                <div key={grp.prefix} className="px-5 py-3.5">
                  <div className="mb-2 flex items-center justify-between text-xs font-semibold text-[var(--muted)]">
                    <span>{grp.title}</span>
                    <span className="mono text-[var(--dim)]">{grp.unit}</span>
                  </div>
                  <div className="grid text-xs">
                    <div className="grid grid-cols-[40px_repeat(3,minmax(0,1fr))] border-b border-[var(--line-subtle)] pb-1.5 text-right font-semibold">
                      <span />
                      <span className="mono text-rose-500">{grp.cols[0]}</span>
                      <span className="mono text-emerald-500">{grp.cols[1]}</span>
                      <span className="mono text-sky-500">{grp.cols[2]}</span>
                    </div>
                    <div
                      id={`raw-${grp.prefix}-row`}
                      className={`grid grid-cols-[40px_repeat(3,minmax(0,1fr))] items-baseline border-b border-[var(--line-subtle)] py-2 ${
                        hasRaw ? 'text-[var(--text)]' : 'text-[var(--dim)]'
                      }`}
                    >
                      <span className="text-[var(--muted)]">原始</span>
                      {[0, 1, 2].map((i) => (
                        <span key={i} id={`raw-${grp.offset + i}`} className="mono truncate text-right">
                          {formatSigned(hasRaw ? packet.raw?.[grp.offset + i] : undefined, 3)}
                        </span>
                      ))}
                    </div>
                    <div
                      id={`filtered-${grp.prefix}-row`}
                      className={`grid grid-cols-[40px_repeat(3,minmax(0,1fr))] items-baseline py-2 ${
                        hasFiltered ? 'text-[var(--text)]' : 'text-[var(--dim)]'
                      }`}
                    >
                      <span className="text-[var(--muted)]">滤波</span>
                      {[0, 1, 2].map((i) => (
                        <span key={i} id={`filtered-${grp.offset + i}`} className="mono truncate text-right">
                          {formatSigned(hasFiltered ? packet.filtered?.[grp.offset + i] : undefined, 3)}
                        </span>
                      ))}
                    </div>
                  </div>
                </div>
              ))}
            </div>
          </section>

          <section className="panel-surface overflow-hidden">
            <div className="flex items-center justify-between border-b border-[var(--line-subtle)] px-5 py-3.5">
              <h2 className="text-[14px] font-semibold text-[var(--text)]">诊断</h2>
              <GlassButton
                size="sm"
                material="clear"
                data-imu="debug"
                disabled={busy || flashing || !packet.online}
                onClick={async () => {
                  const res = await runImuCmd<{ diagnostic?: Record<string, unknown> }>(
                    'debug',
                    {},
                    setConfigNotice,
                    '诊断已刷新',
                  )
                  if (res?.diagnostic) {
                    setDebugText(
                      Object.entries(res.diagnostic)
                        .map(([k, v]) => `${k} = ${v}`)
                        .join('\n'),
                    )
                  }
                }}
              >
                刷新
              </GlassButton>
            </div>
            <dl className="grid grid-cols-2 gap-2.5 p-4 sm:grid-cols-4">
              {[
                { dt: '传感器', id: 'sensor-error', val: s?.sensor_error ?? '—' },
                { dt: 'RX / TX', id: 'uart-errors', val: s ? `${s.rx_errors} / ${s.tx_errors}` : '—' },
                { dt: 'CRC', id: 'crc-errors', val: s?.crc_errors ?? '—' },
                { dt: '丢帧', id: 'tx-dropped', val: s?.tx_dropped ?? '—' },
                { dt: '漏采样', id: 'imu-missed', val: s?.missed ?? '—' },
                { dt: 'DMA', id: 'dma-errors', val: s ? `${s.dma_timeouts} / ${s.dma_errors}` : '—' },
                { dt: 'UART 溢出', id: 'host-overruns', val: s?.host_overruns ?? '—' },
                { dt: 'UART 帧错', id: 'host-frame-errors', val: s?.host_frame_errors ?? '—' },
              ].map((d) => (
                <div key={d.id} className="rounded-xl border border-[var(--line-subtle)] bg-[var(--surface-subtle)] px-3 py-2">
                  <dt className="text-[11px] text-[var(--muted)]">{d.dt}</dt>
                  <dd id={d.id} className="mono mt-0.5 text-sm font-semibold text-[var(--text)]">
                    {String(d.val)}
                  </dd>
                </div>
              ))}
            </dl>
            <pre
              id="imu-debug"
              hidden={!debugText}
              className="mono mx-4 mb-4 overflow-auto rounded-xl border border-[var(--line)] bg-[var(--log-bg)] p-3 text-xs text-[var(--log-text)]"
            >
              {debugText}
            </pre>
          </section>
        </div>

        {/* Right Column: Config, Calibration, OTA Firmware */}
        <aside className="grid gap-5">
          <section className="panel-surface overflow-hidden">
            <div className="flex items-center justify-between border-b border-[var(--line-subtle)] px-5 py-3.5">
              <h2 className="text-[14px] font-semibold text-[var(--text)]">配置</h2>
              <GlassButton
                size="sm"
                material="clear"
                data-imu="scan"
                icon={<ScanIcon />}
                iconPosition="start"
                disabled={busy || flashing}
                onClick={async () => {
                  const res = await runImuCmd<{ status?: ImuStatus }>('scan', {}, setConfigNotice, '扫描完成')
                  if (res?.status) syncConfig(res.status, true)
                }}
              >
                扫描
              </GlassButton>
            </div>
            <form id="config-form" onSubmit={handleConfigSubmit} className="space-y-4 p-5">
              <div className="grid grid-cols-2 gap-3">
                <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                  <span>波特率</span>
                  <FieldSelect
                    id="imu-baud"
                    aria-label="波特率"
                    value={baud}
                    onValueChange={(v) => {
                      setBaud(v)
                      setConfigDirty(true)
                    }}
                    options={BAUD_OPTIONS}
                  />
                </div>
                <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                  <span>频率</span>
                  <FieldSelect
                    id="imu-rate"
                    aria-label="频率"
                    value={rate}
                    onValueChange={(v) => {
                      setRate(v)
                      setConfigDirty(true)
                    }}
                    options={RATE_OPTIONS}
                  />
                </div>
              </div>

              <div role="group" aria-label="数据组" className="grid grid-cols-2 gap-2.5">
                {[
                  { bit: 1, label: '欧拉角' },
                  { bit: 2, label: '四元数' },
                  { bit: 4, label: '原始六轴' },
                  { bit: 8, label: '滤波六轴' },
                ].map((item) => (
                  <div
                    key={item.bit}
                    className="rounded-xl border border-[var(--line)] bg-[var(--field-bg)] px-3 py-2"
                  >
                    <Checkbox
                      checked={Boolean(mask & item.bit)}
                      onChange={(checked) => {
                        setMask((prev) => (checked ? prev | item.bit : prev & ~item.bit))
                        setConfigDirty(true)
                      }}
                      label={item.label}
                      size="sm"
                      theme={theme}
                    />
                  </div>
                ))}
              </div>

              <div className="flex items-center gap-2.5">
                <GlassButton
                  type="submit"
                  size="md"
                  material="tinted"
                  data-imu="set"
                  disabled={busy || flashing || !packet.online}
                  icon={<CheckIcon />}
                  iconPosition="start"
                  className="flex-1 bg-[#0071e3] text-white dark:bg-[#3291ff]"
                >
                  应用
                </GlassButton>
                <GlassButton
                  type="button"
                  size="md"
                  material="clear"
                  data-imu="save"
                  disabled={busy || flashing || !packet.online}
                  icon={<SaveIcon />}
                  iconPosition="start"
                  onClick={() => {
                    if (saveDialogRef.current) {
                      saveDialogRef.current.returnValue = ''
                      saveDialogRef.current.showModal()
                    }
                  }}
                  className="flex-1"
                >
                  保存
                </GlassButton>
              </div>
              <p id="config-notice" role="status" data-error={configNotice.error ? 'true' : 'false'} className="notice-pill">
                {configNotice.text}
              </p>
            </form>
          </section>

          <section className="panel-surface overflow-hidden">
            <div className="flex items-center justify-between border-b border-[var(--line-subtle)] px-5 py-3.5">
              <h2 className="text-[14px] font-semibold text-[var(--text)]">校准</h2>
              <GlassButton
                size="sm"
                material="clear"
                data-imu="params"
                disabled={busy || flashing || !packet.online}
                onClick={async () => {
                  const res = await runImuCmd<{
                    flags: number
                    gyro_bias_dps: number[]
                    accel_bias_g: number[]
                    matrix: number[]
                  }>('params', {}, setCalNotice, '参数已读取')
                  if (res) {
                    const row = (g: number[]) => g.map((v) => formatFixed(v, 6)).join('  ')
                    setCalParamsText(
                      [
                        `Flags  0x${res.flags.toString(16)}`,
                        `Gyro   ${row(res.gyro_bias_dps)}`,
                        `Accel  ${row(res.accel_bias_g)}`,
                        `Matrix ${row(res.matrix.slice(0, 3))}`,
                        `       ${row(res.matrix.slice(3, 6))}`,
                        `       ${row(res.matrix.slice(6))}`,
                      ].join('\n'),
                    )
                  }
                }}
              >
                参数
              </GlassButton>
            </div>
            <div className="space-y-3.5 p-5">
              <div className="flex items-center justify-between text-xs">
                <span id="cal-state" className="font-semibold text-[var(--text)]">
                  {calStateText}
                </span>
                <span id="cal-detail" className="mono text-[var(--dim)]">
                  {calParts.join(' · ')}
                </span>
              </div>
              <progress id="cal-progress" value={calPct} max={100} aria-label="校准进度" className="micro-progress" />
              <div className="flex flex-col gap-2">
                <GlassButtonGroup aria-label="校准模式" size="sm" material="clear" className="w-full [&>button]:flex-1">
                  <GlassButtonGroupItem
                    data-cal="gyro"
                    disabled={busy || !packet.online || !s || !calPermitted.gyro}
                    onClick={() => runImuCmd('cal', { action: 'gyro' }, setCalNotice, '已发送')}
                  >
                    陀螺
                  </GlassButtonGroupItem>
                  <GlassButtonGroupItem
                    data-cal="accel"
                    disabled={busy || !packet.online || !s || !calPermitted.accel}
                    onClick={() => runImuCmd('cal', { action: 'accel' }, setCalNotice, '已发送')}
                  >
                    加速度
                  </GlassButtonGroupItem>
                </GlassButtonGroup>

                <GlassButtonGroup aria-label="校准步骤" size="sm" material="clear" className="w-full [&>button]:flex-1">
                  <GlassButtonGroupItem
                    data-cal="capture"
                    disabled={busy || !packet.online || !s || !calPermitted.capture}
                    onClick={() => runImuCmd('cal', { action: 'capture' }, setCalNotice, '已发送')}
                  >
                    采点
                  </GlassButtonGroupItem>
                  <GlassButtonGroupItem
                    data-cal="solve"
                    disabled={busy || !packet.online || !s || !calPermitted.solve}
                    onClick={() => runImuCmd('cal', { action: 'solve' }, setCalNotice, '已发送')}
                  >
                    求解
                  </GlassButtonGroupItem>
                  <GlassButtonGroupItem
                    data-cal="cancel"
                    disabled={busy || !packet.online || !s || !calPermitted.cancel}
                    onClick={() => runImuCmd('cal', { action: 'cancel' }, setCalNotice, '已发送')}
                  >
                    取消
                  </GlassButtonGroupItem>
                </GlassButtonGroup>
              </div>
              <p id="cal-notice" role="status" data-error={calNotice.error ? 'true' : 'false'} className="notice-pill">
                {calNotice.text}
              </p>
              <pre
                id="cal-params"
                hidden={!calParamsText}
                className="mono overflow-auto rounded-xl border border-[var(--line)] bg-[var(--log-bg)] p-3 text-xs text-[var(--log-text)]"
              >
                {calParamsText}
              </pre>
            </div>
          </section>

          <section className="panel-surface overflow-hidden">
            <div className="flex items-center justify-between border-b border-[var(--line-subtle)] px-5 py-3.5">
              <h2 className="text-[14px] font-semibold text-[var(--text)]">固件</h2>
              <GlassButton
                size="sm"
                material="clear"
                data-imu="firmware"
                disabled={busy || flashing || !packet.online}
                onClick={async () => {
                  const res = await runImuCmd<{ size: number; crc32: number }>(
                    'firmware',
                    {},
                    setFlashNotice,
                    '已读取运行固件',
                  )
                  if (res) setFirmwareInfo({ size: res.size, crc32: res.crc32 })
                }}
              >
                查询
              </GlassButton>
            </div>
            <form id="flash-form" onSubmit={handleFlashSubmit} className="space-y-3.5 p-5">
              <dl
                id="firmware-id"
                aria-label="当前运行固件"
                className={`grid grid-cols-2 divide-x divide-[var(--line-subtle)] rounded-2xl border border-[var(--line)] bg-[var(--surface-subtle)] ${
                  firmwareInfo ? 'loaded' : ''
                }`}
              >
                <div className="px-3 py-2.5">
                  <dt className="text-[11px] text-[var(--muted)]">镜像大小</dt>
                  <dd id="firmware-size" className="mono mt-0.5 text-xs font-semibold text-[var(--text)]">
                    {firmwareInfo ? `${firmwareInfo.size} B` : '—'}
                  </dd>
                </div>
                <div className="px-3 py-2.5">
                  <dt className="text-[11px] text-[var(--muted)]">CRC32</dt>
                  <dd id="firmware-crc" className="mono mt-0.5 text-xs font-semibold text-[var(--text)]">
                    {firmwareInfo ? firmwareInfo.crc32.toString(16).padStart(8, '0') : '—'}
                  </dd>
                </div>
              </dl>

              <label
                id="flash-drop"
                onDragOver={(e) => {
                  e.preventDefault()
                  setDraggingFile(true)
                }}
                onDragLeave={(e) => {
                  if (!e.currentTarget.contains(e.relatedTarget as Node)) setDraggingFile(false)
                }}
                onDrop={handleDrop}
                className={`flex cursor-pointer items-center gap-3 rounded-2xl border border-dashed px-3.5 py-3 transition-colors ${
                  draggingFile || (flashFile && flashReady)
                    ? 'border-[var(--accent-border)] bg-[var(--accent-soft)]'
                    : flashFile && !flashReady
                      ? 'border-[var(--amber-border)] bg-[var(--amber-soft)]'
                      : 'border-[var(--line-strong)] bg-[var(--surface-subtle)]'
                }`}
              >
                <input
                  ref={fileInputRef}
                  type="file"
                  id="flash-file"
                  accept=".imu"
                  className="sr-only"
                  onClick={() => {
                    if (fileInputRef.current) fileInputRef.current.value = ''
                  }}
                  onChange={(e) => pickFlashFile(e.target.files?.[0] ?? null)}
                />
                <span className="inline-grid size-8 shrink-0 place-items-center rounded-xl border border-[var(--line)] bg-[var(--surface-solid)] text-[var(--muted)]">
                  <UploadIcon className="size-4" />
                </span>
                <span className="grid min-w-0 flex-1 gap-0.5">
                  <strong id="flash-file-name" className="truncate text-xs font-semibold text-[var(--text)]">
                    {flashFile ? flashFile.name : '选择 .imu 固件包'}
                  </strong>
                  <small id="flash-file-meta" className="mono truncate text-[11px] text-[var(--muted)]">
                    {flashFile
                      ? `${flashFile.size} B${flashReady ? '' : ' · 大小无效'}`
                      : '点击或拖拽至此 · ≤ 56 KB'}
                  </small>
                </span>
                <span
                  id="flash-pick-tag"
                  className="rounded-full border border-[var(--line)] bg-[var(--surface-solid)] px-2.5 py-1 text-[11px] font-semibold text-[var(--text-secondary)]"
                >
                  {flashFile ? '更换' : '选择'}
                </span>
              </label>

              <GlassButton
                type="submit"
                size="md"
                material="tinted"
                data-imu="flash"
                disabled={busy || flashing || !flashReady}
                icon={<ResetIcon />}
                iconPosition="start"
                className="w-full bg-[#0071e3] text-white dark:bg-[#3291ff]"
              >
                升级固件
              </GlassButton>

              <div
                id="flash-progress-wrap"
                hidden={!flashMsg}
                data-state={flashKind}
                className="space-y-2 rounded-2xl border border-[var(--line)] bg-[var(--surface-subtle)] p-3"
              >
                <div className="flex items-baseline justify-between gap-2 text-xs">
                  <output id="flash-state">{flashMsg}</output>
                  <span id="flash-pct" className="mono text-[var(--dim)]">
                    {flashKind === 'active' || flashKind === 'ok' ? `${flashPct}%` : ''}
                  </span>
                </div>
                <progress
                  id="flash-progress"
                  hidden={flashKind === 'error' && flashPct === 0}
                  value={flashPct}
                  max={100}
                  aria-label="固件升级进度"
                  className="micro-progress"
                />
              </div>
              <p id="flash-notice" role="status" data-error={flashNotice.error ? 'true' : 'false'} className="notice-pill">
                {flashNotice.text}
              </p>
            </form>
          </section>
        </aside>
      </div>

      <dialog
        ref={saveDialogRef}
        id="save-dialog"
        className="glass-dialog"
        onClose={() => {
          if (saveDialogRef.current?.returnValue === 'save') {
            runImuCmd('save', { confirm: true }, setConfigNotice, '已保存')
          }
        }}
      >
        <form method="dialog" className="grid gap-3">
          <h2 className="text-base font-semibold text-[var(--text)]">保存到 Flash</h2>
          <p className="text-xs text-[var(--muted)]">写入当前配置与校准参数</p>
          <div className="mt-2 flex items-center justify-end gap-2">
            <button
              value="cancel"
              className="h-9 rounded-full border border-[var(--line)] bg-[var(--surface-subtle)] px-4 text-xs font-semibold text-[var(--text)]"
            >
              取消
            </button>
            <button
              value="save"
              className="h-9 rounded-full bg-[var(--accent)] px-4 text-xs font-semibold text-white"
            >
              确认
            </button>
          </div>
        </form>
      </dialog>
    </section>
  )
}
