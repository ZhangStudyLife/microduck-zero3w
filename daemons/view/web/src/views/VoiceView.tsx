import { useCallback, useEffect, useMemo, useRef, useState, type FormEvent } from 'react'
import { GlassButton, GlassButtonGroup, GlassButtonGroupItem, GlassTabs } from '@/components/liquid-glass'
import { Checkbox } from '@/components/liquid-glass/controls/Checkbox'
import { RangeSlider } from '@/components/liquid-glass/controls/RangeSlider'
import { Switch } from '@/components/liquid-glass/controls/Switch'
import { FieldInput, FieldSelect } from '@/components/FormField'
import { postCommand, useModuleStream, type NoticeState } from '@/lib/api'
import { CheckIcon, PlayIcon, SaveIcon, ScanIcon, StopIcon, TrashIcon } from '@/lib/icons'

interface KwsMeta {
  id: string
  label: string
  group: string
  family: 'sherpa' | 'tcn'
  recThresh: number
  mem_mb: number
  continuous_score: boolean
  keywords: string[]
  available?: boolean
  reason?: string
}

interface AsrMeta {
  id: string
  label: string
  group: string
  mode: string
  modeLabel: string
  streaming: boolean
  supports_verify: boolean
  uses_threads: boolean
  mem_mb: number
  loadSec: number
  available?: boolean
  reason?: string
}

interface VoiceConfig {
  kws_engine: string
  thresh: number
  boost: number
  cons: number
  cooldown_ms: number
  threads: number
  agc: boolean
  gain: number
  verify: boolean
  ding: boolean
  preroll: number
  hot: number
  asr_primary: string
  asr_secondary: string
  asr_threads: number
}

interface VoiceLogItem {
  ts: number
  tag: string
  level: string
  msg: string
}

interface VoiceSessionSlot {
  backend?: string
  connect_ms?: number
  ttft_ms?: number
  total_ms?: number
  text?: string
}

interface VoiceSessionItem {
  ts?: number
  manual?: boolean
  kws_engine?: string
  wake_keyword?: string
  verify_used?: boolean
  primary?: VoiceSessionSlot
  secondary?: VoiceSessionSlot
}

interface SlotLoad {
  state: string
  backend?: string
  elapsed_ms: number
  load_ms: number
  error?: string
}

interface VoicePacket {
  online?: boolean
  ev?: string
  state?: string
  v?: string
  connecting?: boolean
  rms_db?: number
  gain?: number
  kws_score?: number
  wakes?: number
  rejects?: number
  peak_mb?: number
  config?: Partial<VoiceConfig>
  capabilities?: { mem_avail_mb?: number; kws?: KwsMeta[]; asr?: AsrMeta[] }
  kws_load?: Partial<SlotLoad>
  primary_load?: Partial<SlotLoad>
  secondary_load?: Partial<SlotLoad>
  k_load?: string
  k_load_ms?: number
  p_load?: string
  p_load_ms?: number
  s_load?: string
  s_load_ms?: number
  reason?: string
  keyword?: string
  score?: number
  engine?: string
  manual?: boolean
  backend?: string
  connect_ms?: number
  secondary_connect_ms?: number
  ttft_ms?: number
  role?: string
  text?: string
  tag?: string
  level?: string
  msg?: string
  ts?: number
}

const KWS_META: KwsMeta[] = [
  { id: 'sherpa-en-int8', label: 'sherpa-en-int8 (英文推荐)', group: 'Sherpa Zipformer（0 误触推荐）', family: 'sherpa', recThresh: 0.25, mem_mb: 55, continuous_score: false, keywords: ['Hey Friday'] },
  { id: 'sherpa-zhen-c16-int8', label: 'sherpa-zhen-c16-int8 (中英 C16)', group: 'Sherpa Zipformer（0 误触推荐）', family: 'sherpa', recThresh: 0.2, mem_mb: 55, continuous_score: false, keywords: ['Hey Friday', '天猫精灵'] },
  { id: 'sherpa-zhen-c8-int8', label: 'sherpa-zhen-c8-int8 (中英 C8)', group: 'Sherpa Zipformer（0 误触推荐）', family: 'sherpa', recThresh: 0.18, mem_mb: 52, continuous_score: false, keywords: ['Hey Friday', '天猫精灵'] },
  { id: 'sherpa-en-fp32', label: 'sherpa-en-fp32 (英文 FP32)', group: 'Sherpa Zipformer（0 误触推荐）', family: 'sherpa', recThresh: 0.25, mem_mb: 62, continuous_score: false, keywords: ['Hey Friday'] },
  { id: 'sherpa-zhen-c16-fp32', label: 'sherpa-zhen-c16-fp32 (中英 FP32)', group: 'Sherpa Zipformer（0 误触推荐）', family: 'sherpa', recThresh: 0.2, mem_mb: 61, continuous_score: false, keywords: ['Hey Friday', '天猫精灵'] },
  { id: 'sherpa-zhen-c8-fp32', label: 'sherpa-zhen-c8-fp32 (中英 C8 FP32)', group: 'Sherpa Zipformer（0 误触推荐）', family: 'sherpa', recThresh: 0.18, mem_mb: 58, continuous_score: false, keywords: ['Hey Friday', '天猫精灵'] },
  { id: 'tcn-friday', label: 'tcn-friday (极轻 ~30MB)', group: 'Causal TCN（极轻专词 · 建议开校验）', family: 'tcn', recThresh: 0.8, mem_mb: 30, continuous_score: true, keywords: ['Hey Friday'] },
]

const ASR_META: AsrMeta[] = [
  { id: 'doubao-2.0', label: 'doubao-2.0 (豆包流式 2.0)', group: '云端流式', mode: 'cloud', modeLabel: '云端流式', streaming: true, supports_verify: true, uses_threads: false, mem_mb: 5, loadSec: 0 },
  { id: 'cloud-aliyun', label: 'cloud-aliyun (阿里云流式)', group: '云端流式', mode: 'cloud', modeLabel: '云端流式', streaming: true, supports_verify: false, uses_threads: false, mem_mb: 5, loadSec: 0 },
  { id: 'cloud-doubao', label: 'cloud-doubao (豆包 v1)', group: '云端流式', mode: 'cloud', modeLabel: '云端流式', streaming: true, supports_verify: false, uses_threads: false, mem_mb: 5, loadSec: 0 },
  { id: 'cpu-zipformer-small', label: 'cpu-zipformer-small (~106MB)', group: '本地流式（CPU · 实时出字）', mode: 'cpu-stream', modeLabel: 'CPU 流式', streaming: true, supports_verify: false, uses_threads: true, mem_mb: 106, loadSec: 10 },
  { id: 'cpu-zipformer', label: 'cpu-zipformer (~290MB)', group: '本地流式（CPU · 实时出字）', mode: 'cpu-stream', modeLabel: 'CPU 流式', streaming: true, supports_verify: false, uses_threads: true, mem_mb: 290, loadSec: 28 },
  { id: 'cpu-paraformer', label: 'cpu-paraformer (~315MB)', group: '本地流式（CPU · 实时出字）', mode: 'cpu-stream', modeLabel: 'CPU 流式', streaming: true, supports_verify: false, uses_threads: true, mem_mb: 315, loadSec: 21 },
  { id: 'vad-paraformer', label: 'vad-paraformer (~172MB)', group: '本地断句（VAD · 停顿出整句）', mode: 'cpu-vad', modeLabel: 'CPU 断句', streaming: false, supports_verify: false, uses_threads: true, mem_mb: 172, loadSec: 16 },
  { id: 'vad-sensevoice', label: 'vad-sensevoice (~337MB)', group: '本地断句（VAD · 停顿出整句）', mode: 'cpu-vad', modeLabel: 'CPU 断句', streaming: false, supports_verify: false, uses_threads: true, mem_mb: 337, loadSec: 22 },
  { id: 'rknn-paraformer', label: 'rknn-paraformer (NPU ~749MB)', group: '本地断句（VAD · 停顿出整句）', mode: 'npu-vad', modeLabel: 'NPU 断句', streaming: false, supports_verify: false, uses_threads: false, mem_mb: 749, loadSec: 23 },
  { id: 'rknn-sensevoice', label: 'rknn-sensevoice (NPU)', group: '本地断句（VAD · 停顿出整句）', mode: 'npu-vad', modeLabel: 'NPU 断句', streaming: false, supports_verify: false, uses_threads: false, mem_mb: 360, loadSec: 20 },
]

const DEFAULT_CFG: VoiceConfig = {
  kws_engine: 'sherpa-zhen-c16-int8',
  thresh: 0.2,
  boost: 1.5,
  cons: 3,
  cooldown_ms: 1200,
  threads: 1,
  agc: true,
  gain: 16,
  verify: false,
  ding: true,
  preroll: 2000,
  hot: 6000,
  asr_primary: 'doubao-2.0',
  asr_secondary: '',
  asr_threads: 2,
}

const PRESETS: Record<string, { name: string; patch: Partial<VoiceConfig> }> = {
  cloud: { name: '主力·豆包', patch: { kws_engine: 'sherpa-zhen-c16-int8', thresh: 0.2, boost: 1.5, threads: 1, asr_primary: 'doubao-2.0', asr_secondary: '', verify: false, agc: true, gain: 16, hot: 6000 } },
  local: { name: '纯本地离线', patch: { kws_engine: 'sherpa-zhen-c16-int8', thresh: 0.2, boost: 1.5, threads: 1, asr_primary: 'cpu-zipformer-small', asr_secondary: '', asr_threads: 2, verify: false, agc: true, gain: 16, hot: 6000 } },
  ab: { name: '云端 vs 本地', patch: { kws_engine: 'sherpa-zhen-c16-int8', thresh: 0.2, boost: 1.5, threads: 1, asr_primary: 'doubao-2.0', asr_secondary: 'cpu-zipformer-small', asr_threads: 2, verify: false, agc: true, gain: 16, hot: 6000 } },
}

const STATE_LABELS: Record<string, string> = {
  IDLE: '待机',
  VERIFYING: '云端校验',
  LISTENING: '聆听中',
  HOT_WINDOW: '连续热窗',
  unavailable: '语音离线',
}

const fmtClock = (ts?: number) => new Date(ts || Date.now()).toTimeString().slice(0, 8)

type VoiceViewProps = {
  active: boolean
  theme: 'light' | 'dark'
  onLinkStatus: (label: string, online: boolean) => void
}

export function VoiceView({ active, theme, onLinkStatus }: VoiceViewProps) {
  const [online, setOnline] = useState(false)
  const [runtimeState, setRuntimeState] = useState('IDLE')
  const [connecting, setConnecting] = useState(false)
  const [busy, setBusy] = useState(false)
  const [notice, setNotice] = useState<NoticeState>({ text: '', error: false })

  const [serverCfg, setServerCfg] = useState<VoiceConfig | null>(null)
  const [draft, setDraft] = useState<VoiceConfig>(DEFAULT_CFG)
  const [lastSecondary, setLastSecondary] = useState('cpu-zipformer-small')
  const [memAvailMb, setMemAvailMb] = useState(-1)
  const [kwsCaps, setKwsCaps] = useState<Record<string, KwsMeta>>(() =>
    Object.fromEntries(KWS_META.map((m) => [m.id, { ...m, available: true, reason: '' }])),
  )
  const [asrCaps, setAsrCaps] = useState<Record<string, AsrMeta>>(() =>
    Object.fromEntries(ASR_META.map((m) => [m.id, { ...m, available: true, reason: '' }])),
  )
  const [slotLoad, setSlotLoad] = useState<{ kws: SlotLoad; primary: SlotLoad; secondary: SlotLoad }>({
    kws: { state: 'ready', elapsed_ms: 0, load_ms: 0 },
    primary: { state: 'ready', elapsed_ms: 0, load_ms: 0 },
    secondary: { state: 'idle', elapsed_ms: 0, load_ms: -1 },
  })

  const [wakes, setWakes] = useState(0)
  const [rejects, setRejects] = useState(0)
  const [peakMb, setPeakMb] = useState<number | null>(null)
  const [rmsDb, setRmsDb] = useState<number | null>(null)
  const [liveGain, setLiveGain] = useState<number | null>(null)
  const [kwsScore, setKwsScore] = useState(0)
  const [hitKeyword, setHitKeyword] = useState('')

  const [session, setSession] = useState({
    active: false,
    pConnect: -1,
    pTtft: -1,
    pText: '',
    pPartial: false,
    sConnect: -1,
    sTtft: -1,
    sText: '',
    sPartial: false,
  })
  const [logs, setLogs] = useState<VoiceLogItem[]>([])
  const [comparisons, setComparisons] = useState<VoiceSessionItem[]>([])
  const [inspectorView, setInspectorView] = useState<'log' | 'cmp'>('log')
  const [logFilter, setLogFilter] = useState('all')

  const hitTimerRef = useRef(0)
  const logBoxRef = useRef<HTMLDivElement>(null)
  const serverCfgRef = useRef(serverCfg)
  const draftRef = useRef(draft)
  const lastDbRef = useRef<number | null>(null)

  serverCfgRef.current = serverCfg
  draftRef.current = draft

  const getKws = useCallback((id: string) => kwsCaps[id] || KWS_META.find((m) => m.id === id) || KWS_META[0], [kwsCaps])
  const getAsr = useCallback((id: string) => asrCaps[id] || ASR_META.find((m) => m.id === id) || ASR_META[0], [asrCaps])

  const secDisableReason = useCallback(
    (primaryId: string, candId: string) => {
      const cand = getAsr(candId)
      if (!cand.available) return cand.reason || '模型不可用'
      if (candId === primaryId) return '已作为主引擎'
      const prim = getAsr(primaryId)
      if (prim.mode !== 'cloud' && cand.mode !== 'cloud' && prim.mem_mb + cand.mem_mb > 350) return '双本地超内存'
      return ''
    },
    [getAsr],
  )

  const pickSecondary = useCallback(
    (primaryId: string, preferred: string) => {
      for (const id of [preferred, lastSecondary, 'cpu-zipformer-small', 'doubao-2.0', 'vad-paraformer', ...ASR_META.map((m) => m.id)]) {
        if (id && !secDisableReason(primaryId, id)) return id
      }
      return ''
    },
    [lastSecondary, secDisableReason],
  )

  const computeDiffs = useCallback(
    (a: VoiceConfig | null, b: VoiceConfig) => {
      if (!a) return []
      const diffs: string[] = []
      const effA = Boolean(a.verify && getAsr(a.asr_primary).supports_verify)
      const effB = Boolean(b.verify && getAsr(b.asr_primary).supports_verify)
      if (effA !== effB) diffs.push(effB ? '开启云端校验(4步)' : '关闭云端校验(3步)')
      if (a.asr_primary !== b.asr_primary) diffs.push(`主引擎→${b.asr_primary}`)
      if ((a.asr_secondary || '') !== (b.asr_secondary || '')) {
        diffs.push(b.asr_secondary ? `开启对比→${b.asr_secondary}` : '关闭 A/B 对比')
      }
      if (a.kws_engine !== b.kws_engine) diffs.push(`唤醒→${b.kws_engine}`)
      if (Math.abs((a.thresh ?? 0.25) - b.thresh) > 0.004) diffs.push(`阈值→${b.thresh.toFixed(2)}`)
      if (Math.abs((a.boost ?? 1.5) - b.boost) > 0.04 && getKws(b.kws_engine).family === 'sherpa') {
        diffs.push(`Boost→${b.boost.toFixed(1)}`)
      }
      if ((a.cons ?? 3) !== b.cons && getKws(b.kws_engine).family === 'tcn') diffs.push(`连续帧→${b.cons}`)
      if ((a.cooldown_ms ?? 1200) !== b.cooldown_ms) diffs.push(`冷却→${b.cooldown_ms}ms`)
      if ((a.threads ?? 1) !== b.threads) diffs.push(`KWS核→${b.threads}`)
      if ((a.asr_threads ?? 2) !== b.asr_threads) diffs.push(`ASR核→${b.asr_threads}`)
      if (Boolean(a.agc) !== Boolean(b.agc)) diffs.push(b.agc ? '开启AGC' : '关闭AGC')
      if (Math.round(a.gain ?? 16) !== Math.round(b.gain)) diffs.push(`增益→${Math.round(b.gain)}x`)
      if (Boolean(a.ding) !== Boolean(b.ding)) diffs.push(b.ding ? '开启提示音' : '关闭提示音')
      if (effB && (a.preroll ?? 2000) !== b.preroll) diffs.push(`预卷→${b.preroll}ms`)
      if ((a.hot ?? 6000) !== b.hot) diffs.push(`热窗→${(b.hot / 1000).toFixed(1)}s`)
      return diffs
    },
    [getAsr, getKws],
  )

  const appendLog = useCallback((ts: number | undefined, tag: string, level: string, msg: string) => {
    setLogs((prev) => [...prev.slice(-199), { ts: ts || Date.now(), tag, level: level || 'info', msg }])
  }, [])

  const handlePacket = useCallback(
    (data: VoicePacket) => {
      if (data.online === false || data.state === 'unavailable') {
        setOnline(false)
        setRuntimeState('')
        setConnecting(false)
        onLinkStatus('语音离线', false)
        return
      }
      setOnline(true)
      const ev = data.ev || ''

      if (ev === 'status') {
        if (data.capabilities) {
          if (typeof data.capabilities.mem_avail_mb === 'number') setMemAvailMb(data.capabilities.mem_avail_mb)
          if (Array.isArray(data.capabilities.kws)) {
            setKwsCaps((prev) => {
              const next = { ...prev }
              for (const item of data.capabilities!.kws!) {
                const base = KWS_META.find((m) => m.id === item.id)
                next[item.id] = { ...(base || ({} as KwsMeta)), ...item }
              }
              return next
            })
          }
          if (Array.isArray(data.capabilities.asr)) {
            setAsrCaps((prev) => {
              const next = { ...prev }
              for (const item of data.capabilities!.asr!) {
                const base = ASR_META.find((m) => m.id === item.id)
                next[item.id] = { ...(base || ({} as AsrMeta)), ...item }
              }
              return next
            })
          }
        }
        setSlotLoad((prev) => ({
          kws: data.kws_load ? { ...prev.kws, ...data.kws_load } : prev.kws,
          primary: data.primary_load ? { ...prev.primary, ...data.primary_load } : prev.primary,
          secondary: data.secondary_load ? { ...prev.secondary, ...data.secondary_load } : prev.secondary,
        }))
        const st = data.state || 'IDLE'
        setRuntimeState(st)
        setConnecting(Boolean(data.connecting))
        setSession((prev) => ({ ...prev, active: st !== 'IDLE' }))
        if (typeof data.rms_db === 'number') {
          lastDbRef.current = data.rms_db
          setRmsDb(data.rms_db)
        }
        setWakes(data.wakes ?? 0)
        setRejects(data.rejects ?? 0)
        setPeakMb(typeof data.peak_mb === 'number' ? data.peak_mb : null)
        onLinkStatus(STATE_LABELS[st] || st, true)
        if (data.config) {
          const merged = { ...DEFAULT_CFG, ...data.config }
          const wasDirty = computeDiffs(serverCfgRef.current, draftRef.current).length > 0
          setServerCfg(merged)
          if (!wasDirty) {
            setDraft(merged)
            if (merged.asr_secondary) setLastSecondary(merged.asr_secondary)
          }
        }
      } else if (ev === 'telemetry') {
        const st = data.state || 'IDLE'
        setRuntimeState(st)
        setConnecting(Boolean(data.connecting))
        if (data.k_load || data.p_load || data.s_load) {
          setSlotLoad((prev) => ({
            kws: data.k_load ? { ...prev.kws, state: data.k_load, ...(data.k_load === 'loading' ? { elapsed_ms: data.k_load_ms || 0 } : { load_ms: data.k_load_ms ?? prev.kws.load_ms }) } : prev.kws,
            primary: data.p_load ? { ...prev.primary, state: data.p_load, ...(data.p_load === 'loading' ? { elapsed_ms: data.p_load_ms || 0 } : { load_ms: data.p_load_ms ?? prev.primary.load_ms }) } : prev.primary,
            secondary: data.s_load ? { ...prev.secondary, state: data.s_load, ...(data.s_load === 'loading' ? { elapsed_ms: data.s_load_ms || 0 } : { load_ms: data.s_load_ms ?? prev.secondary.load_ms }) } : prev.secondary,
          }))
        }
        const db = typeof data.rms_db === 'number' ? data.rms_db : -60
        lastDbRef.current = db
        setRmsDb(db)
        if (typeof data.gain === 'number') setLiveGain(data.gain)
        if (typeof data.kws_score === 'number') setKwsScore(data.kws_score)
        onLinkStatus(STATE_LABELS[st] || st, true)
      } else if (ev === 'state') {
        const nextSt = data.v || 'IDLE'
        setRuntimeState(nextSt)
        setConnecting(Boolean(data.connecting))
        if (nextSt === 'IDLE') {
          setSession((prev) => ({ ...prev, active: false }))
          setConnecting(false)
          if (data.reason === 'asr_error') setNotice({ text: '本次识别异常中断，请查看下方日志', error: true })
        } else {
          setSession((prev) =>
            prev.active
              ? prev
              : { active: true, pConnect: -1, pTtft: -1, pText: '', pPartial: false, sConnect: -1, sTtft: -1, sText: '', sPartial: false },
          )
        }
        onLinkStatus(STATE_LABELS[nextSt] || nextSt, true)
        appendLog(data.ts, 'STATE', data.reason === 'asr_error' ? 'error' : 'info', `状态 -> ${nextSt}${data.reason ? ` (${data.reason})` : ''}`)
      } else if (ev === 'kws_hit') {
        setHitKeyword(data.keyword || 'KWS')
        window.clearTimeout(hitTimerRef.current)
        hitTimerRef.current = window.setTimeout(() => setHitKeyword(''), 2400)
        appendLog(data.ts, 'KWS', 'info', `唤醒词命中 [${data.keyword || ''}] score=${(data.score ?? 0).toFixed(3)} (${data.engine || ''})`)
      } else if (ev === 'wake_ok') {
        setConnecting(false)
        setSession({
          active: true,
          pConnect: typeof data.connect_ms === 'number' ? data.connect_ms : -1,
          sConnect: typeof data.secondary_connect_ms === 'number' ? data.secondary_connect_ms : -1,
          pTtft: typeof data.ttft_ms === 'number' ? data.ttft_ms : -1,
          sTtft: -1,
          pText: '',
          sText: '',
          pPartial: false,
          sPartial: false,
        })
        appendLog(data.ts, 'KWS', 'info', `${data.manual ? '手动唤醒就绪' : '唤醒确认'} (${data.backend || ''}) connect=${data.connect_ms}ms`)
      } else if (ev === 'wake_rejected') {
        appendLog(data.ts, 'KWS', 'warn', `云端校验拦截误触: ${data.text || '超时无有效唤醒词'}`)
      } else if (ev === 'asr_partial' || ev === 'asr_final') {
        const isSec = data.role === 'secondary'
        setSession((prev) => ({
          ...prev,
          ...(isSec
            ? { sText: data.text || '', sPartial: ev === 'asr_partial', sTtft: typeof data.ttft_ms === 'number' && data.ttft_ms >= 0 ? data.ttft_ms : prev.sTtft }
            : { pText: data.text || '', pPartial: ev === 'asr_partial', pTtft: typeof data.ttft_ms === 'number' && data.ttft_ms >= 0 ? data.ttft_ms : prev.pTtft }),
        }))
        if (ev === 'asr_final') appendLog(data.ts, 'ASR', 'info', `[${data.backend || ''}] ${data.text || ''}`)
      } else if (ev === 'asr_session') {
        setComparisons((prev) => [data as unknown as VoiceSessionItem, ...prev.slice(0, 23)])
      } else if (ev === 'log') {
        appendLog(data.ts, data.tag || 'SYS', data.level || 'info', data.msg || '')
      }
    },
    [appendLog, computeDiffs, onLinkStatus],
  )

  useModuleStream<VoicePacket>('voice', active, handlePacket)

  useEffect(() => {
    if (active) {
      setLogs([])
      setComparisons([])
    }
  }, [active])

  useEffect(() => {
    const box = logBoxRef.current
    if (box) box.scrollTop = box.scrollHeight
  }, [logs, logFilter])

  const pCap = getAsr(draft.asr_primary)
  const canVerify = Boolean(pCap.supports_verify)
  const effVerify = Boolean(draft.verify && canVerify)
  const isCompare = Boolean(draft.asr_secondary)
  const sCap = isCompare ? getAsr(draft.asr_secondary) : null
  const kCap = getKws(draft.kws_engine)
  const isTcn = Boolean(kCap.continuous_score)
  const diffs = useMemo(() => computeDiffs(serverCfg, draft), [computeDiffs, serverCfg, draft])
  const isDirty = diffs.length > 0
  const preloading = online && (slotLoad.primary.state === 'loading' || (Boolean(serverCfg?.asr_secondary) && slotLoad.secondary.state === 'loading'))
  const inSession = online && runtimeState !== 'IDLE' && runtimeState !== ''

  const verifyOrder = effVerify ? ['IDLE', 'VERIFYING', 'LISTENING', 'HOT_WINDOW'] : ['IDLE', 'LISTENING', 'HOT_WINDOW']
  const effectiveState = !effVerify && runtimeState === 'VERIFYING' ? 'LISTENING' : runtimeState
  const activeIdx = verifyOrder.indexOf(effectiveState)

  const handleSubmit = async (e: FormEvent) => {
    e.preventDefault()
    if (busy) return
    setBusy(true)
    setNotice({ text: '执行中…', error: false })
    const payload = { ...draft, verify: effVerify }
    const res = await postCommand<VoicePacket>('voice', 'set', payload)
    setBusy(false)
    if (!res.ok) {
      setNotice({ text: res.error, error: true })
      return
    }
    if (res.data.config) {
      const merged = { ...DEFAULT_CFG, ...res.data.config }
      setServerCfg(merged)
      setDraft(merged)
    }
    setNotice({ text: '参数已应用', error: false })
  }

  const runVoiceAct = async (act: 'wake' | 'stop' | 'status') => {
    if (busy) return
    setBusy(true)
    const res = await postCommand('voice', act, {})
    setBusy(false)
    if (!res.ok) {
      setNotice({ text: res.error, error: true })
      return
    }
    setNotice({ text: act === 'wake' ? '已触发手动唤醒' : act === 'stop' ? '已停止本次识别' : '状态已刷新', error: false })
  }

  const rmsPct = rmsDb !== null ? Math.max(0, Math.min(100, ((rmsDb + 60) / 60) * 100)) : 0
  const availAsrCount = ASR_META.filter((m) => getAsr(m.id).available).length

  return (
    <section id="page-voice" role="tabpanel" aria-labelledby="tab-voice" hidden={!active}>
      <div className="grid grid-cols-1 items-start gap-5 lg:grid-cols-[minmax(0,1fr)_364px]">
        <div className="grid gap-5">
          <section className="panel-surface space-y-4 p-5">
            <div className="flex flex-wrap items-center justify-between gap-3">
              <div className="flex flex-wrap items-center gap-2">
                <h2 className="text-[15px] font-semibold text-[var(--text)]">语音控制台</h2>
                <span id="voice-mode-pill" className="rounded-full border border-[var(--line)] bg-[var(--surface-subtle)] px-2.5 py-0.5 text-xs font-semibold text-[var(--muted)]">
                  {isCompare ? 'A/B 对比' : '单引擎'}
                </span>
                <span id="voice-ab-delta" hidden={!isCompare || session.pTtft < 0 || session.sTtft < 0} className="mono rounded-full bg-[var(--accent-soft)] px-2.5 py-0.5 text-xs font-semibold text-[var(--accent)]" />
                <span id="voice-preview-pill" hidden={!isDirty} className="rounded-full bg-[var(--amber-soft)] px-2.5 py-0.5 text-xs font-semibold text-[var(--amber)]">
                  待应用
                </span>
              </div>
              <div className="flex flex-wrap items-center gap-2 text-xs text-[var(--muted)]">
                <span className="rounded-full border border-[var(--line)] bg-[var(--surface-subtle)] px-2.5 py-1">
                  唤醒 <strong id="voice-wakes" className="mono text-[var(--text)]">{wakes}</strong>
                </span>
                <span id="voice-rejects-chip" hidden={!effVerify} className="rounded-full border border-[var(--line)] bg-[var(--surface-subtle)] px-2.5 py-1">
                  拦截 <strong id="voice-rejects" className="mono text-[var(--text)]">{rejects}</strong>
                </span>
                <span className="rounded-full border border-[var(--line)] bg-[var(--surface-subtle)] px-2.5 py-1">
                  内存 <strong id="voice-peak-mb" className="mono text-[var(--text)]">{peakMb !== null ? `${peakMb.toFixed(1)} MB` : '—'}</strong>
                </span>
              </div>
            </div>

            <div id="voice-pipeline" aria-label="语音状态流" className="flex flex-wrap items-center gap-2 rounded-2xl border border-[var(--line-subtle)] bg-[var(--surface-subtle)] px-4 py-3">
              {[
                { key: 'IDLE', label: '待机' },
                { key: 'VERIFYING', label: '云端校验' },
                { key: 'LISTENING', label: effectiveState === 'LISTENING' && connecting ? '连接中…' : '聆听' },
                { key: 'HOT_WINDOW', label: '连续热窗' },
              ]
                .filter((n) => effVerify || n.key !== 'VERIFYING')
                .map((node, idx, arr) => {
                  const pos = verifyOrder.indexOf(node.key)
                  const isActive = node.key === effectiveState
                  const isPassed = activeIdx > 0 && pos >= 0 && pos < activeIdx
                  return (
                    <div key={node.key} className="contents">
                      <div data-vstate={node.key} className={`v-node ${isActive ? 'active' : ''} ${isPassed ? 'passed' : ''}`}>
                        <span className="v-node-idx mono">{idx + 1}</span>
                        <strong id={node.key === 'LISTENING' ? 'v-listen-label' : undefined}>{node.label}</strong>
                      </div>
                      {idx < arr.length - 1 && <div className={`v-conn ${activeIdx > idx ? 'passed' : ''}`} />}
                    </div>
                  )
                })}
            </div>

            <div id="voice-stage" data-mode={isCompare ? 'compare' : 'single'}>
              <div id="voice-transcript-grid" className={`grid gap-3 ${isCompare ? 'md:grid-cols-2' : 'grid-cols-1'}`}>
                <article id="voice-p-card" className="rounded-2xl border border-[var(--line)] bg-[var(--surface-solid)] p-4">
                  <header className="mb-2 flex items-center justify-between gap-2">
                    <div className="flex items-center gap-2">
                      <span id="voice-p-badge" className="mono rounded-full bg-[var(--accent-soft)] px-2.5 py-0.5 text-xs font-semibold text-[var(--accent)]">
                        {isCompare ? `A · ${draft.asr_primary}` : draft.asr_primary}
                      </span>
                      <span id="voice-p-mode" className="text-xs text-[var(--muted)]">{pCap.modeLabel}</span>
                    </div>
                    <span id="voice-p-lat" className="mono text-xs text-[var(--dim)]">
                      {session.pTtft >= 0 ? `首字 ${session.pTtft}ms` : session.active ? '聆听中' : '已就绪'}
                    </span>
                  </header>
                  <div id="voice-p-text" className="min-h-[64px] text-sm font-medium text-[var(--text)]">
                    {session.pText || (
                      <span className="text-xs text-[var(--muted)]">
                        说 {(kCap.keywords || ['Hey Friday']).join(' 或 ')} 唤醒，或点击「手动唤醒」
                      </span>
                    )}
                  </div>
                </article>

                <article id="voice-s-card" hidden={!isCompare} className="rounded-2xl border border-[var(--line)] bg-[var(--surface-solid)] p-4">
                  <header className="mb-2 flex items-center justify-between gap-2">
                    <div className="flex items-center gap-2">
                      <span id="voice-s-badge" className="mono rounded-full bg-[var(--surface-hover)] px-2.5 py-0.5 text-xs font-semibold text-[var(--text)]">
                        B · {draft.asr_secondary || '—'}
                      </span>
                      <span id="voice-s-mode" className="text-xs text-[var(--muted)]">{sCap?.modeLabel || '—'}</span>
                    </div>
                    <span id="voice-s-lat" className="mono text-xs text-[var(--dim)]">
                      {session.sTtft >= 0 ? `首字 ${session.sTtft}ms` : '—'}
                    </span>
                  </header>
                  <div id="voice-s-text" className="min-h-[64px] text-sm font-medium text-[var(--text)]">
                    {session.sText || <span className="text-xs text-[var(--muted)]">唤醒后同步接收同源音频</span>}
                  </div>
                </article>
              </div>
            </div>

            <div className="grid grid-cols-1 gap-3 sm:grid-cols-2">
              <div className="rounded-2xl border border-[var(--line-subtle)] bg-[var(--surface-subtle)] p-3.5">
                <div className="mb-2 flex items-center justify-between text-xs">
                  <span className="font-medium text-[var(--muted)]">
                    拾音 <em id="voice-agc-live" className="mono not-italic text-[var(--text)]">{liveGain !== null ? `AGC ${liveGain.toFixed(1)}x` : 'AGC —'}</em>
                  </span>
                  <span id="voice-rms-text" className="mono text-[var(--text)]">{rmsDb !== null ? `${rmsDb.toFixed(1)} dBFS` : '— dBFS'}</span>
                </div>
                <div className="relative h-2 overflow-hidden rounded-full bg-[var(--line)]">
                  <div id="voice-rms-bar" style={{ width: `${rmsPct.toFixed(1)}%` }} className="h-full rounded-full bg-[var(--accent)] transition-all duration-100" />
                </div>
              </div>

              <div id="voice-kws-meter-cell" hidden={!isTcn} className="rounded-2xl border border-[var(--line-subtle)] bg-[var(--surface-subtle)] p-3.5">
                <div className="mb-2 flex items-center justify-between text-xs">
                  <span className="font-medium text-[var(--muted)]">TCN 得分</span>
                  <span id="voice-kws-text" className="mono text-[var(--text)]">{kwsScore.toFixed(3)} / {draft.thresh.toFixed(2)}</span>
                </div>
                <div className="relative h-2 overflow-hidden rounded-full bg-[var(--line)]">
                  <div id="voice-kws-bar" style={{ width: `${Math.min(100, kwsScore * 100).toFixed(1)}%` }} className="h-full rounded-full bg-emerald-500 transition-all duration-100" />
                  <div id="voice-kws-thresh" style={{ left: `${Math.min(99, Math.max(1, draft.thresh * 100))}%` }} className="absolute inset-y-0 w-0.5 bg-amber-500" />
                </div>
              </div>

              <div id="voice-kws-pulse-cell" hidden={isTcn} className="rounded-2xl border border-[var(--line-subtle)] bg-[var(--surface-subtle)] p-3.5">
                <div className="mb-1 flex items-center justify-between text-xs">
                  <span className="font-medium text-[var(--muted)]">唤醒监听</span>
                  <span id="voice-kws-thresh-label" className="mono text-[var(--dim)]">阈值 {draft.thresh.toFixed(2)}</span>
                </div>
                <div id="voice-kws-pulse" className="flex items-center gap-2 text-xs font-medium text-[var(--text)]">
                  <span className={`size-2 rounded-full ${hitKeyword ? 'bg-emerald-500' : 'bg-[var(--accent)]'}`} />
                  <span id="voice-kws-pulse-text">
                    {hitKeyword ? `已命中唤醒词 · ${hitKeyword}` : runtimeState !== 'IDLE' ? '会话进行中' : `监听中 · ${(kCap.keywords || ['Hey Friday']).join(' / ')}`}
                  </span>
                </div>
              </div>
            </div>

            <div className="flex flex-wrap items-center gap-2.5 pt-1">
              <GlassButton
                id="voice-wake"
                size="md"
                material="tinted"
                disabled={!online || busy || inSession || preloading}
                icon={<PlayIcon />}
                iconPosition="start"
                onClick={() => runVoiceAct('wake')}
                className="bg-[#0071e3] text-white dark:bg-[#3291ff]"
              >
                手动唤醒
              </GlassButton>
              <GlassButton
                id="voice-stop"
                size="md"
                material="clear"
                disabled={!online || busy || !inSession}
                icon={<StopIcon />}
                iconPosition="start"
                onClick={() => runVoiceAct('stop')}
              >
                停止识别
              </GlassButton>
              <GlassButton
                id="voice-refresh"
                size="md"
                material="clear"
                icon={<ScanIcon />}
                iconPosition="start"
                onClick={() => runVoiceAct('status')}
              >
                刷新
              </GlassButton>
            </div>
          </section>

          <section className="panel-surface overflow-hidden">
            <div className="flex flex-wrap items-center justify-between gap-2 border-b border-[var(--line-subtle)] px-5 py-3">
              <GlassTabs
                aria-label="调试视图"
                size="sm"
                value={inspectorView}
                onValueChange={setInspectorView}
                options={[
                  { value: 'log', label: '日志' },
                  { value: 'cmp', label: `历史与对比 (${comparisons.length})` },
                ]}
              />

              <div id="voice-log-tools" hidden={inspectorView !== 'log'} className="flex flex-wrap items-center gap-2">
                <GlassButtonGroup aria-label="日志过滤" size="sm" material="clear">
                  {[
                    { k: 'all', l: '全部' },
                    { k: 'KWS', l: '唤醒' },
                    { k: 'ASR', l: '识别' },
                    { k: 'STATE', l: '状态' },
                  ].map((f) => (
                    <GlassButtonGroupItem
                      key={f.k}
                      data-log-filter={f.k}
                      aria-pressed={logFilter === f.k}
                      onClick={() => setLogFilter(f.k)}
                    >
                      {f.l}
                    </GlassButtonGroupItem>
                  ))}
                </GlassButtonGroup>
                <GlassButton
                  id="voice-log-clear"
                  size="sm"
                  material="clear"
                  icon={<TrashIcon />}
                  className="w-8 !px-0"
                  aria-label="清空日志"
                  onClick={async () => {
                    setLogs([])
                    await postCommand('voice', 'clear', {})
                  }}
                />
              </div>

              <div id="voice-cmp-tools" hidden={inspectorView !== 'cmp'}>
                <GlassButton
                  id="voice-cmp-clear"
                  size="sm"
                  material="clear"
                  icon={<TrashIcon />}
                  className="w-8 !px-0"
                  aria-label="清空对比记录"
                  onClick={async () => {
                    setComparisons([])
                    await postCommand('voice', 'clear_sessions', {})
                  }}
                />
              </div>
            </div>

            <div id="voice-view-log" hidden={inspectorView !== 'log'} className="p-4">
              <div
                ref={logBoxRef}
                id="voice-log-box"
                aria-live="off"
                className="mono h-56 overflow-y-auto rounded-2xl border border-[var(--line)] bg-[var(--log-bg)] p-3 text-xs leading-relaxed text-[var(--log-text)]"
              >
                {logs.filter((l) => logFilter === 'all' || l.tag === logFilter).length === 0 ? (
                  <div className="py-16 text-center text-[var(--muted)]">暂无运行日志，唤醒测试或应用参数后将在此实时显示</div>
                ) : (
                  logs
                    .filter((l) => logFilter === 'all' || l.tag === logFilter)
                    .map((item, idx) => (
                      <div key={idx} className="flex gap-2 py-0.5">
                        <span className="shrink-0 text-[var(--dim)]">{fmtClock(item.ts)}</span>
                        <span className="shrink-0 font-semibold text-[var(--accent)]">{item.tag}</span>
                        <span className="break-all">{item.msg}</span>
                      </div>
                    ))
                )}
              </div>
            </div>

            <div id="voice-view-cmp" hidden={inspectorView !== 'cmp'} className="p-4">
              <div id="voice-cmp-list" className="grid max-h-60 gap-2.5 overflow-y-auto">
                {comparisons.length === 0 ? (
                  <div className="py-12 text-center text-xs text-[var(--muted)]">暂无识别记录</div>
                ) : (
                  comparisons.map((row, idx) => (
                    <article key={idx} className="rounded-xl border border-[var(--line)] bg-[var(--surface-subtle)] p-3 text-xs">
                      <div className="mono mb-1 flex justify-between text-[var(--dim)]">
                        <span>{fmtClock(row.ts)}</span>
                        <span>{row.primary?.backend}</span>
                      </div>
                      <div className="font-medium text-[var(--text)]">{row.primary?.text || '(无有效文本)'}</div>
                    </article>
                  ))
                )}
              </div>
            </div>
          </section>
        </div>

        {/* Right: Voice Config */}
        <aside className="panel-surface overflow-hidden">
          <div className="flex items-center justify-between border-b border-[var(--line-subtle)] px-5 py-3.5">
            <h2 className="text-[14px] font-semibold text-[var(--text)]">配置</h2>
            <span id="voice-mem-badge" className="mono text-xs text-[var(--dim)]">
              {memAvailMb > 0 ? `可用 RAM ${memAvailMb} MB` : '—'}
            </span>
          </div>

          <form id="voice-form" onSubmit={handleSubmit} className="space-y-4 p-5">
            <GlassButtonGroup aria-label="快捷方案" size="sm" material="clear" className="w-full [&>button]:flex-1">
              {Object.entries(PRESETS).map(([k, p]) => (
                <GlassButtonGroupItem
                  key={k}
                  data-preset={k}
                  onClick={() => {
                    const next = { ...draft, ...p.patch }
                    if (!getAsr(next.asr_primary).available) {
                      setNotice({ text: '该方案所需主引擎在板端未就绪', error: true })
                      return
                    }
                    setDraft(next)
                    if (next.asr_secondary) setLastSecondary(next.asr_secondary)
                    setNotice({ text: `已预填「${p.name}」`, error: false })
                  }}
                >
                  {p.name}
                </GlassButtonGroupItem>
              ))}
            </GlassButtonGroup>

            <div className="space-y-3 border-t border-[var(--line-subtle)] pt-3.5">
              <div className="flex items-center justify-between">
                <h3 className="text-xs font-semibold text-[var(--text)]">识别引擎</h3>
                <span id="voice-asr-avail" className="mono text-[11px] text-[var(--dim)]">可用 {availAsrCount}/{ASR_META.length}</span>
              </div>

              <GlassTabs
                aria-label="识别模式"
                size="md"
                className="w-full [&>button]:flex-1"
                value={isCompare ? 'compare' : 'single'}
                onValueChange={(v) => {
                  if (v === 'compare') {
                    const nextSec = pickSecondary(draft.asr_primary, draft.asr_secondary || lastSecondary)
                    if (!nextSec) {
                      setNotice({ text: '当前主引擎下暂无可用对比引擎', error: true })
                      return
                    }
                    setDraft((d) => ({ ...d, asr_secondary: nextSec }))
                    setLastSecondary(nextSec)
                  } else {
                    if (draft.asr_secondary) setLastSecondary(draft.asr_secondary)
                    setDraft((d) => ({ ...d, asr_secondary: '' }))
                  }
                }}
                options={[
                  { value: 'single', label: '单引擎' },
                  { value: 'compare', label: 'A/B 对比' },
                ]}
              />

              <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                <span>主引擎 (A)</span>
                <FieldSelect
                  id="voice-asr-primary"
                  aria-label="主引擎 (A)"
                  value={draft.asr_primary}
                  onValueChange={(val) => {
                    setDraft((d) => ({
                      ...d,
                      asr_primary: val,
                      verify: getAsr(val).supports_verify ? d.verify : false,
                    }))
                  }}
                  options={ASR_META.map((m) => {
                    const cap = getAsr(m.id)
                    return {
                      value: m.id,
                      group: m.group,
                      disabled: !cap.available,
                      label: cap.available ? m.label : `${m.id} · [不可选]`,
                    }
                  })}
                />
              </div>

              <div hidden={!isCompare}>
                <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                  <span>对比引擎 (B)</span>
                  <FieldSelect
                    id="voice-asr-secondary"
                    aria-label="对比引擎 (B)"
                    value={draft.asr_secondary}
                    onValueChange={(v) => {
                      setDraft((d) => ({ ...d, asr_secondary: v }))
                      if (v) setLastSecondary(v)
                    }}
                    options={ASR_META.map((m) => {
                      const reason = secDisableReason(draft.asr_primary, m.id)
                      return {
                        value: m.id,
                        group: m.group,
                        disabled: Boolean(reason),
                        label: reason ? `${m.id} · [${reason}]` : m.label,
                      }
                    })}
                  />
                </div>
              </div>
            </div>

            <div className="space-y-3 border-t border-[var(--line-subtle)] pt-3.5">
              <div className="flex items-center justify-between">
                <h3 className="text-xs font-semibold text-[var(--text)]">唤醒与校验</h3>
                <span className="mono text-[11px] text-[var(--dim)]">{(kCap.keywords || ['Hey Friday']).join(' · ')}</span>
              </div>

              <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                <span>唤醒模型 (KWS)</span>
                <FieldSelect
                  id="voice-kws-engine"
                  aria-label="唤醒模型 (KWS)"
                  value={draft.kws_engine}
                  onValueChange={(nextId) => {
                    const nextMeta = KWS_META.find((m) => m.id === nextId) || KWS_META[0]
                    setDraft((d) => ({
                      ...d,
                      kws_engine: nextId,
                      thresh: nextMeta.family !== kCap.family ? nextMeta.recThresh : d.thresh,
                    }))
                  }}
                  options={KWS_META.map((m) => {
                    const cap = getKws(m.id)
                    return {
                      value: m.id,
                      group: m.group,
                      disabled: !cap.available,
                      label: cap.available ? m.label : `${m.id} · [不可选]`,
                    }
                  })}
                />
              </div>

              <div className="flex items-center justify-between rounded-xl border border-[var(--line)] bg-[var(--field-bg)] px-3 py-2">
                <div className="grid gap-0.5">
                  <strong className="text-xs font-semibold text-[var(--text)]">云端二次校验</strong>
                  <small className="text-[11px] text-[var(--muted)]">
                    {!canVerify ? '仅豆包 2.0 可用' : effVerify ? '开启 · 4 步流程' : '关闭 · 3 步流程'}
                  </small>
                </div>
                <Switch
                  checked={effVerify}
                  disabled={!canVerify}
                  onChange={(c) => setDraft((d) => ({ ...d, verify: c }))}
                  label=""
                  size="sm"
                  theme={theme}
                />
              </div>

              <div className="space-y-1.5">
                <div className="flex items-center justify-between text-xs font-medium text-[var(--muted)]">
                  <span>KWS 阈值</span>
                  <output className="mono font-semibold text-[var(--text)]">{draft.thresh.toFixed(2)}</output>
                </div>
                <RangeSlider
                  label=""
                  value={Math.round(draft.thresh * 100)}
                  onChange={(v) => setDraft((d) => ({ ...d, thresh: v / 100 }))}
                  min={5}
                  max={99}
                  step={1}
                  size="sm"
                  showValue={false}
                  lensScale={0.7}
                  theme={theme}
                />
              </div>
            </div>

            <details className="rounded-xl border border-[var(--line)] bg-[var(--field-bg)] px-3.5 py-2.5">
              <summary className="flex cursor-pointer items-center justify-between text-xs font-semibold text-[var(--text)]">
                <span>进阶参数</span>
                <span className="mono text-[var(--dim)]">
                  {draft.agc ? 'AGC开' : `固定${Math.round(draft.gain)}x`} · 热窗{(draft.hot / 1000).toFixed(0)}s
                </span>
              </summary>
              <div className="mt-3 space-y-3 border-t border-[var(--line-subtle)] pt-3">
                <div className="grid grid-cols-2 gap-2.5">
                  <label className="grid gap-1 text-xs text-[var(--muted)]">
                    <span>冷却</span>
                    <FieldInput
                      type="number"
                      min={100}
                      max={10000}
                      step={100}
                      value={draft.cooldown_ms}
                      onChange={(e) => setDraft((d) => ({ ...d, cooldown_ms: Number(e.target.value) || 1200 }))}
                      unit="ms"
                    />
                  </label>
                  <label className="grid gap-1 text-xs text-[var(--muted)]">
                    <span>热窗</span>
                    <FieldInput
                      type="number"
                      min={500}
                      max={30000}
                      step={500}
                      value={draft.hot}
                      onChange={(e) => setDraft((d) => ({ ...d, hot: Number(e.target.value) || 6000 }))}
                      unit="ms"
                    />
                  </label>
                </div>

                <div className="grid grid-cols-2 gap-2.5">
                  <div className="grid gap-1 text-xs text-[var(--muted)]">
                    <span>KWS 线程</span>
                    <FieldSelect
                      aria-label="KWS 线程"
                      value={String(draft.threads)}
                      onValueChange={(v) => setDraft((d) => ({ ...d, threads: Number(v) }))}
                      options={['1', '2', '3', '4'].map((n) => ({ value: n, label: `${n} 核` }))}
                    />
                  </div>
                  <div className="grid gap-1 text-xs text-[var(--muted)]">
                    <span>ASR 线程</span>
                    <FieldSelect
                      aria-label="ASR 线程"
                      value={String(draft.asr_threads)}
                      onValueChange={(v) => setDraft((d) => ({ ...d, asr_threads: Number(v) }))}
                      options={['1', '2', '3', '4'].map((n) => ({ value: n, label: `${n} 核` }))}
                    />
                  </div>
                </div>

                <div className="flex items-center gap-5">
                  <Checkbox checked={draft.agc} onChange={(c) => setDraft((d) => ({ ...d, agc: c }))} label="软 AGC" size="sm" theme={theme} />
                  <Checkbox checked={draft.ding} onChange={(c) => setDraft((d) => ({ ...d, ding: c }))} label="提示音" size="sm" theme={theme} />
                </div>
              </div>
            </details>

            <div className="space-y-2.5 border-t border-[var(--line-subtle)] pt-3">
              <div hidden={!isDirty} className="flex items-center justify-between rounded-xl bg-[var(--amber-soft)] px-3 py-1.5 text-xs text-[var(--amber)]">
                <span className="truncate">待应用：{diffs.slice(0, 2).join(' · ')}</span>
                <button type="button" onClick={() => serverCfg && setDraft(serverCfg)} className="shrink-0 font-semibold underline">
                  撤销
                </button>
              </div>
              <div className="flex items-center gap-2.5">
                <GlassButton
                  id="voice-apply"
                  type="submit"
                  size="md"
                  material="tinted"
                  disabled={busy}
                  icon={<CheckIcon />}
                  iconPosition="start"
                  className="flex-1 bg-[#0071e3] text-white dark:bg-[#3291ff]"
                >
                  应用
                </GlassButton>
                <GlassButton
                  id="voice-save"
                  type="button"
                  size="md"
                  material="clear"
                  disabled={busy}
                  icon={<SaveIcon />}
                  iconPosition="start"
                  onClick={async () => {
                    if (isDirty) {
                      setNotice({ text: '请先点击「应用」生效，再保存', error: true })
                      return
                    }
                    const res = await postCommand('voice', 'save', {})
                    setNotice(res.ok ? { text: '已保存为默认配置', error: false } : { text: res.error, error: true })
                  }}
                  className="flex-1"
                >
                  保存
                </GlassButton>
              </div>
              <p id="voice-notice" role="status" data-error={notice.error ? 'true' : 'false'} className="notice-pill">
                {notice.text}
              </p>
            </div>
          </form>
        </aside>
      </div>
    </section>
  )
}
