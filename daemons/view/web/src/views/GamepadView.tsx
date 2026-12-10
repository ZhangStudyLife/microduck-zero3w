import { useCallback, useEffect, useRef, useState, type FormEvent } from 'react'
import { GlassButton } from '@/components/liquid-glass'
import { RangeSlider } from '@/components/liquid-glass/controls/RangeSlider'
import { FieldInput } from '@/components/FormField'
import { formatFixed, postCommand, useModuleStream, type NoticeState } from '@/lib/api'
import { StopIcon, WakeIcon } from '@/lib/icons'

interface GamepadPacket {
  online?: boolean
  age_ms?: number
  state?: string
  input?: string
  error?: string
  paired?: number
  trusted?: number
  connected?: number
  buttons?: number
  dx?: number
  dy?: number
  lx?: number
  ly?: number
  rx?: number
  ry?: number
  lt?: number
  rt?: number
}

const PAD_KEYS = ['A', 'B', 'X', 'Y', 'LB', 'RB', 'VIEW', 'MENU', 'L3', 'R3', 'LOGO'] as const
const ALL_PAD_INPUTS = [...PAD_KEYS, 'UP', 'DOWN', 'LEFT', 'RIGHT'] as const

const PAD_STATES: Record<string, string> = {
  waiting_bluetooth: '等待蓝牙',
  needs_pairing: '等待配对',
  connecting: '连接中',
  waiting_input: '等待输入',
  online: '在线',
  unavailable: '离线',
}

function getActiveKeys(s: GamepadPacket): string[] {
  const list: string[] = []
  const btns = s.buttons || 0
  for (let i = 0; i < PAD_KEYS.length; i++) {
    if (btns & (1 << i)) list.push(PAD_KEYS[i])
  }
  if ((s.dy || 0) < 0) list.push('UP')
  if ((s.dy || 0) > 0) list.push('DOWN')
  if ((s.dx || 0) < 0) list.push('LEFT')
  if ((s.dx || 0) > 0) list.push('RIGHT')
  return list
}

type GamepadViewProps = {
  active: boolean
  theme: 'light' | 'dark'
  onLinkStatus: (label: string, online: boolean) => void
}

export function GamepadView({ active, theme, onLinkStatus }: GamepadViewProps) {
  const [packet, setPacket] = useState<GamepadPacket>({ online: false, state: 'unavailable' })
  const [leftPower, setLeftPower] = useState(50)
  const [rightPower, setRightPower] = useState(50)
  const [duration, setDuration] = useState('400')
  const [busy, setBusy] = useState(false)
  const [notice, setNotice] = useState<NoticeState>({ text: '', error: false })

  const canvasRef = useRef<HTMLCanvasElement>(null)
  const targetRef = useRef<GamepadPacket>({ online: false })
  const displayRef = useRef({ online: false, lx: 0, ly: 0, rx: 0, ry: 0, lt: 0, rt: 0 })
  const glowRef = useRef<Record<string, number>>(Object.fromEntries(ALL_PAD_INPUTS.map((k) => [k, 0])))
  const sizeRef = useRef({ w: 0, h: 0 })
  const rafRef = useRef(0)
  const lastTsRef = useRef(0)

  const scheduleDraw = useCallback(() => {
    if (!active || document.hidden || rafRef.current) return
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

      const alpha = 1 - Math.exp(-dt * 48)
      let moving = false
      const target = targetRef.current
      const disp = displayRef.current
      disp.online = Boolean(target.online)
      for (const axis of ['lx', 'ly', 'rx', 'ry', 'lt', 'rt'] as const) {
        const tv = target[axis] || 0
        const diff = tv - disp[axis]
        if (Math.abs(diff) > 0.0005) {
          disp[axis] += diff * alpha
          moving = true
        } else {
          disp[axis] = tv
        }
      }

      const decay = dt * 11
      const bits = target.buttons || 0
      const glow = glowRef.current
      for (let i = 0; i < PAD_KEYS.length; i++) {
        const name = PAD_KEYS[i]
        if (bits & (1 << i)) glow[name] = 1
        else if (glow[name] > 0) {
          glow[name] = Math.max(0, glow[name] - decay)
          if (glow[name] > 0) moving = true
        }
      }
      const dpad: [string, boolean][] = [
        ['UP', (target.dy || 0) < 0],
        ['DOWN', (target.dy || 0) > 0],
        ['LEFT', (target.dx || 0) < 0],
        ['RIGHT', (target.dx || 0) > 0],
      ]
      for (const [name, on] of dpad) {
        if (on) glow[name] = 1
        else if (glow[name] > 0) {
          glow[name] = Math.max(0, glow[name] - decay)
          if (glow[name] > 0) moving = true
        }
      }

      window.scenes.gamepad(canvas, disp, glow, sizeRef.current.w ? sizeRef.current : null)
      if (moving) rafRef.current = requestAnimationFrame(frame)
      else lastTsRef.current = 0
    })
  }, [active])

  const handlePacket = useCallback(
    (p: GamepadPacket) => {
      const next = p.online
        ? p
        : { online: false, buttons: 0, dx: 0, dy: 0, lx: 0, ly: 0, rx: 0, ry: 0, lt: 0, rt: 0 }
      if (!next.online) {
        for (const k of ALL_PAD_INPUTS) glowRef.current[k] = 0
      } else {
        for (const k of getActiveKeys(next)) glowRef.current[k] = 1
      }
      targetRef.current = next
      setPacket(p)
      onLinkStatus(next.online ? '在线' : PAD_STATES[p.state || ''] || '连接中', Boolean(next.online))
      scheduleDraw()
    },
    [onLinkStatus, scheduleDraw],
  )

  useModuleStream<GamepadPacket>('gamepad', active, handlePacket)

  useEffect(() => {
    if (!active) {
      if (rafRef.current) {
        cancelAnimationFrame(rafRef.current)
        rafRef.current = 0
      }
      lastTsRef.current = 0
      return
    }
    scheduleDraw()
  }, [active, theme, scheduleDraw])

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

  const sendRumble = async (payload: { left: number; right: number; duration: number }, okMsg: string) => {
    if (busy) return
    setBusy(true)
    setNotice({ text: '执行中…', error: false })
    const res = await postCommand('gamepad', 'rumble', payload)
    setBusy(false)
    if (!res.ok) {
      setNotice({ text: res.error, error: true })
      return
    }
    setNotice({ text: okMsg, error: false })
  }

  const handleSubmit = (e: FormEvent) => {
    e.preventDefault()
    sendRumble(
      { left: Number(leftPower), right: Number(rightPower), duration: Number(duration) },
      '已发送',
    )
  }

  const online = Boolean(packet.online)
  const pressed = online ? getActiveKeys(packet) : []
  const pair = (a?: number, b?: number, digits = 3) => `${formatFixed(a, digits)} / ${formatFixed(b, digits)}`
  const padDisabled = busy || !online
  const showError = Boolean(packet.error && packet.error !== '-')

  return (
    <section id="page-gamepad" role="tabpanel" aria-labelledby="tab-gamepad" hidden={!active}>
      <div className="grid grid-cols-1 items-start gap-5 lg:grid-cols-[minmax(0,1fr)_348px]">
        <div className="panel-surface overflow-hidden">
          <div className="optical-stage relative h-[clamp(240px,42vw,470px)] overflow-hidden">
            <canvas ref={canvasRef} id="pad-canvas" aria-label="手柄视图" className="block size-full" />
            <div
              id="pad-pressed"
              aria-live="off"
              className="pointer-events-none absolute right-4 bottom-3.5 left-4 flex min-h-7 flex-wrap justify-center gap-1.5"
            >
              {pressed.map((k) => (
                <span
                  key={k}
                  className="mono rounded-full border border-[var(--accent-border)] bg-[var(--surface-elev)] px-2.5 py-0.5 text-xs font-semibold text-[var(--accent)] shadow-xs backdrop-blur-md"
                >
                  {k}
                </span>
              ))}
            </div>
          </div>

          <div className="flex flex-wrap items-center justify-between gap-3 border-t border-[var(--line-subtle)] bg-[var(--surface-subtle)] px-5 py-3">
            <div className="flex flex-wrap items-center gap-2">
              <span id="pad-paired" className={`flag ${packet.paired === 1 ? 'on' : ''}`}>
                <span className="dot" />
                配对
              </span>
              <span id="pad-trusted" className={`flag ${packet.trusted === 1 ? 'on' : ''}`}>
                <span className="dot" />
                信任
              </span>
              <span id="pad-connected" className={`flag ${packet.connected === 1 ? 'on' : ''}`}>
                <span className="dot" />
                连接
              </span>
            </div>
            <span id="pad-input" className="mono text-xs text-[var(--dim)]">
              {packet.input && packet.input !== '-' ? packet.input : '—'}
            </span>
          </div>
          <p
            id="pad-error"
            hidden={!showError}
            className="border-t border-[var(--red-border)] bg-[var(--red-soft)] px-5 py-2.5 text-xs text-[var(--red)]"
          >
            {showError ? packet.error : ''}
          </p>
        </div>

        <aside className="grid gap-5">
          <section className="panel-surface overflow-hidden">
            <div className="border-b border-[var(--line-subtle)] px-5 py-3.5">
              <h2 className="text-[14px] font-semibold text-[var(--text)]">模拟量</h2>
            </div>
            <dl className="divide-y divide-[var(--line-subtle)] px-5 py-1.5">
              {[
                { label: '左摇杆', id: 'pad-left', val: online ? pair(packet.lx, packet.ly, 3) : '—' },
                { label: '右摇杆', id: 'pad-right', val: online ? pair(packet.rx, packet.ry, 3) : '—' },
                { label: '方向键', id: 'pad-dpad', val: online ? pair(packet.dx, packet.dy, 0) : '—' },
                { label: '扳机', id: 'pad-trigger', val: online ? pair(packet.lt, packet.rt, 3) : '—' },
              ].map((row) => (
                <div key={row.id} className="flex min-h-10 items-center justify-between gap-3 py-2">
                  <dt className="text-[13px] text-[var(--muted)]">{row.label}</dt>
                  <dd id={row.id} className="mono text-[13px] font-semibold text-[var(--text)]">
                    {row.val}
                  </dd>
                </div>
              ))}
            </dl>
          </section>

          <section className="panel-surface overflow-hidden">
            <div className="border-b border-[var(--line-subtle)] px-5 py-3.5">
              <h2 className="text-[14px] font-semibold text-[var(--text)]">振动</h2>
            </div>
            <form id="rumble-form" onSubmit={handleSubmit} className="space-y-4 p-5">
              <div className="space-y-2">
                <div className="flex items-center justify-between text-xs font-medium text-[var(--muted)]">
                  <span>左握把</span>
                  <div className="flex items-center gap-1">
                    <input
                      id="rumble-left"
                      type="number"
                      min={0}
                      max={100}
                      value={leftPower}
                      aria-label="左握把"
                      onChange={(e) => setLeftPower(Math.max(0, Math.min(100, Number(e.target.value) || 0)))}
                      className="mono h-7 w-14 rounded-lg border border-[var(--line)] bg-[var(--field-bg)] px-2 text-right text-xs font-semibold text-[var(--text)] outline-none focus:border-[var(--accent)]"
                    />
                    <output id="rumble-left-out" className="mono text-xs">
                      %
                    </output>
                  </div>
                </div>
                <RangeSlider
                  label=""
                  value={leftPower}
                  onChange={setLeftPower}
                  min={0}
                  max={100}
                  step={1}
                  size="sm"
                  showValue={false}
                  lensScale={0.7}
                  theme={theme}
                />
              </div>

              <div className="space-y-2">
                <div className="flex items-center justify-between text-xs font-medium text-[var(--muted)]">
                  <span>右握把</span>
                  <div className="flex items-center gap-1">
                    <input
                      id="rumble-right"
                      type="number"
                      min={0}
                      max={100}
                      value={rightPower}
                      aria-label="右握把"
                      onChange={(e) => setRightPower(Math.max(0, Math.min(100, Number(e.target.value) || 0)))}
                      className="mono h-7 w-14 rounded-lg border border-[var(--line)] bg-[var(--field-bg)] px-2 text-right text-xs font-semibold text-[var(--text)] outline-none focus:border-[var(--accent)]"
                    />
                    <output id="rumble-right-out" className="mono text-xs">
                      %
                    </output>
                  </div>
                </div>
                <RangeSlider
                  label=""
                  value={rightPower}
                  onChange={setRightPower}
                  min={0}
                  max={100}
                  step={1}
                  size="sm"
                  showValue={false}
                  lensScale={0.7}
                  theme={theme}
                />
              </div>

              <label className="flex items-center justify-between gap-3 border-t border-[var(--line-subtle)] pt-3 text-xs font-medium text-[var(--muted)]">
                <span className="shrink-0 whitespace-nowrap">时长</span>
                <FieldInput
                  id="rumble-duration"
                  type="number"
                  min={10}
                  max={2550}
                  step={10}
                  value={duration}
                  onChange={(e) => setDuration(e.target.value)}
                  unit="ms"
                  aria-label="振动时长"
                  required
                  wrapperClassName="w-28 shrink-0"
                  className="text-right"
                />
              </label>

              <div className="flex items-center gap-2.5 pt-1">
                <GlassButton
                  type="submit"
                  size="md"
                  material="tinted"
                  data-rumble=""
                  disabled={padDisabled}
                  icon={<WakeIcon />}
                  iconPosition="start"
                  className="flex-1 bg-[#0071e3] text-white dark:bg-[#3291ff]"
                >
                  振动
                </GlassButton>
                <GlassButton
                  id="rumble-stop"
                  type="button"
                  size="md"
                  material="clear"
                  data-rumble=""
                  disabled={padDisabled}
                  icon={<StopIcon />}
                  iconPosition="start"
                  onClick={() => sendRumble({ left: 0, right: 0, duration: 0 }, '已停止')}
                  className="flex-1"
                >
                  停止
                </GlassButton>
              </div>
              <p id="pad-notice" role="status" data-error={notice.error ? 'true' : 'false'} className="notice-pill">
                {notice.text}
              </p>
            </form>
          </section>
        </aside>
      </div>
    </section>
  )
}
