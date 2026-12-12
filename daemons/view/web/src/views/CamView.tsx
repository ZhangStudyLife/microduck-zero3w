import { useCallback, useEffect, useRef, useState, type FormEvent } from 'react'
import { GlassButton, GlassButtonGroup, GlassButtonGroupItem } from '@/components/liquid-glass'
import { RangeSlider } from '@/components/liquid-glass/controls/RangeSlider'
import { Switch } from '@/components/liquid-glass/controls/Switch'
import { FieldSelect } from '@/components/FormField'
import { postCommand, useModuleStream, type NoticeState } from '@/lib/api'
import { pageId, setCameraDemand, useCameraReady } from '@/lib/presence'
import { firstFrame } from '@/lib/timing'
import {
  CameraShotIcon,
  CheckIcon,
  FullscreenIcon,
  PauseIcon,
  PlayIcon,
  SaveIcon,
} from '@/lib/icons'

interface CamPacket {
  state?: string
  online?: boolean
  age_ms?: number
  codec?: string
  sensor?: string
  device?: string
  width?: number
  height?: number
  fps?: number
  actual_fps?: number
  actual_kbps?: number
  bitrate_kbps?: number
  quality?: number
  gop?: number
  hflip?: boolean
  vflip?: boolean
  generation?: number
  frame_seq?: number
  dropped?: number
  viewers?: number
  presets?: string[]
  error?: string
}

type CamViewProps = {
  active: boolean
  theme: 'light' | 'dark'
  onLinkStatus: (label: string, online: boolean) => void
}

type Player = { abort: () => void; pc?: RTCPeerConnection; session?: string; key: string }

function closeWebRtc(session: string) {
  void fetch('/api/cam/webrtc/close', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ session }),
    keepalive: true,
  }).catch(() => {})
}

export function CamView({ active, theme, onLinkStatus }: CamViewProps) {
  const cameraReady = useCameraReady()
  const [camState, setCamState] = useState<CamPacket>({})
  const [paused, setPaused] = useState(false)
  const [busy, setBusy] = useState(false)
  const [dirty, setDirty] = useState(false)
  const [note, setNote] = useState('等待连接')
  const [shotReady, setShotReady] = useState(false)
  const [notice, setNotice] = useState<NoticeState>({ text: '', error: false })

  const [transport, setTransport] = useState<'fmp4' | 'webrtc'>(() =>
    localStorage.getItem('camTransport') === 'webrtc' ? 'webrtc' : 'fmp4',
  )
  const [resVal, setResVal] = useState('1920x1080')
  const [fpsVal, setFpsVal] = useState('30')
  const [codecVal, setCodecVal] = useState('h264')
  const [gopVal, setGopVal] = useState('30')
  const [bitrate, setBitrate] = useState(2000)
  const [quality, setQuality] = useState(75)
  const [hflip, setHflip] = useState(false)
  const [vflip, setVflip] = useState(false)

  const defaultBitrateRef = useRef(2000)
  const defaultQualityRef = useRef(75)
  const viewportRef = useRef<HTMLDivElement>(null)
  const videoRef = useRef<HTMLVideoElement>(null)
  const imgRef = useRef<HTMLImageElement>(null)
  const playerRef = useRef<Player | null>(null)
  const retryTimerRef = useRef(0)
  const camStateRef = useRef<CamPacket>({})
  const pageHiddenRef = useRef(false)
  const dirtyRef = useRef(dirty)
  const busyRef = useRef(busy)

  dirtyRef.current = dirty
  busyRef.current = busy

  const stopPlayer = useCallback(() => {
    window.clearTimeout(retryTimerRef.current)
    retryTimerRef.current = 0
    const player = playerRef.current
    playerRef.current = null
    if (player) {
      player.abort()
      if (player.pc) {
        player.pc.onconnectionstatechange = null
        player.pc.close()
      }
      if (player.session) closeWebRtc(player.session)
    }
    const video = videoRef.current
    const img = imgRef.current
    if (img) {
      img.removeAttribute('src')
      img.hidden = true
    }
    if (video) {
      video.srcObject = null
      if (video.hasAttribute('src')) {
        const u = video.src
        video.removeAttribute('src')
        video.load()
        URL.revokeObjectURL(u)
      }
      video.hidden = true
    }
    setShotReady(false)
  }, [])

  const syncPlayer = useCallback(
    (s: CamPacket, isPaused: boolean, activeTransport: 'fmp4' | 'webrtc') => {
      const video = videoRef.current
      const img = imgRef.current
      if (!video || !img) return

      const { codec, generation, online, hflip: hf, vflip: vf } = s
      if (!active || !cameraReady || pageHiddenRef.current || document.hidden || isPaused || online !== true || !codec) {
        stopPlayer()
        setNote(isPaused ? '已暂停' : s.error && s.error !== '-' ? s.error : '等待连接')
        return
      }

      const jpeg = codec === 'mjpeg'
      const mode = jpeg ? 'http' : activeTransport
      const key = `${codec}/${mode}/${generation}`
      img.style.transform = jpeg ? `scale(${hf ? -1 : 1}, ${vf ? -1 : 1})` : ''
      if (playerRef.current?.key === key || retryTimerRef.current) return

      stopPlayer()
      const controller = new AbortController()
      const { signal } = controller
      const session: Player = { abort: () => controller.abort(), key }
      playerRef.current = session
      setNote('等待画面…')

      const retry = () => {
        if (playerRef.current !== session) return
        stopPlayer()
        setNote('连接中断，正在重连…')
        retryTimerRef.current = window.setTimeout(() => {
          retryTimerRef.current = 0
          syncPlayer(s, isPaused, activeTransport)
        }, 1000)
      }

      const ready = () => {
        if (playerRef.current !== session) return
        firstFrame('cam', jpeg ? 'mjpeg' : activeTransport)
        setNote('')
        setShotReady(true)
      }

      if (jpeg) {
        img.hidden = false
        img.addEventListener('load', ready, { signal })
        img.addEventListener('error', retry, { signal })
        img.src = `/api/cam/stream.mjpeg?g=${generation}&page=${pageId}`
        return
      }

      video.hidden = false
      video.style.transform = ''
      if (typeof video.requestVideoFrameCallback === 'function') {
        const handle = video.requestVideoFrameCallback(ready)
        signal.addEventListener('abort', () => video.cancelVideoFrameCallback(handle), { once: true })
      } else {
        video.addEventListener('loadeddata', ready, { signal })
      }

      if (mode === 'webrtc') {
        void (async () => {
          try {
            if (!window.RTCPeerConnection) throw Error('当前浏览器不支持 WebRTC')
            const pc = (session.pc = new RTCPeerConnection())
            pc.addTransceiver('video', { direction: 'recvonly' })
            pc.ontrack = (e) => {
              if (signal.aborted) return
              video.srcObject = e.streams[0] || new MediaStream([e.track])
              video.play().catch(() => {})
            }
            pc.onconnectionstatechange = () => {
              if (['failed', 'disconnected', 'closed'].includes(pc.connectionState)) retry()
            }
            const offer = await pc.createOffer()
            await pc.setLocalDescription(offer)
            if (signal.aborted) return
            const response = await fetch(`/api/cam/webrtc/offer?page=${pageId}`, {
              method: 'POST',
              headers: { 'Content-Type': 'application/json' },
              signal,
              body: JSON.stringify({ sdp: offer.sdp, codec }),
            })
            const res = (await response.json()) as { ok?: boolean; error?: string; sdp?: string; session?: string }
            if (!response.ok || !res.ok || !res.sdp) {
              const messages: Record<string, string> = {
                browser_no_h265: '当前浏览器 WebRTC 不支持 H.265，请切回 fMP4 或 H.264',
                webrtc_sdp: '浏览器没有可用的 WebRTC 视频格式',
                viewers: '观看人数已达上限',
              }
              throw Error(messages[res.error || ''] || 'WebRTC 连接协商失败')
            }
            if (signal.aborted) {
              if (res.session) closeWebRtc(res.session)
              return
            }
            session.session = res.session
            await pc.setRemoteDescription({ type: 'answer', sdp: res.sdp })
          } catch (err) {
            if (signal.aborted) return
            if (session.pc) {
              session.pc.onconnectionstatechange = null
              session.pc.close()
            }
            if (session.session) {
              closeWebRtc(session.session)
              session.session = undefined
            }
            setNote(err instanceof Error ? err.message : 'WebRTC 连接失败')
          }
        })()
        return
      }

      const codecs =
        codec === 'h265'
          ? ['hvc1.1.6.L120.80', 'hvc1.1.6.L120.90', 'hev1.1.6.L120.80']
          : ['avc1.4d4028']
      const camMime = codecs
        .map((c) => `video/mp4; codecs="${c}"`)
        .find((m) => window.MediaSource?.isTypeSupported(m))
      if (!camMime) {
        setNote(
          codec === 'h265'
            ? '当前浏览器不支持 H.265 播放，请切换 H.264 或 MJPEG'
            : '浏览器不支持 H.264 实时播放，请切换到 MJPEG 并应用',
        )
        return
      }

      const catchUp = () => {
        const ranges = video.buffered
        if (ranges.length && ranges.end(ranges.length - 1) - video.currentTime > 0.35) {
          video.currentTime = ranges.end(ranges.length - 1) - 0.08
        }
      }

      const media = new MediaSource()
      video.addEventListener('error', retry, { signal })
      video.addEventListener('timeupdate', catchUp, { signal })
      media.addEventListener(
        'sourceopen',
        async () => {
          try {
            const buffer = media.addSourceBuffer(camMime)
            const response = await fetch(`/api/cam/stream.mp4?g=${generation}&page=${pageId}`, { signal })
            if (!response.ok || !response.body) throw Error()
            const reader = response.body.getReader()
            const pump = async () => {
              if (signal.aborted) return
              try {
                catchUp()
                if (buffer.buffered.length && video.currentTime - buffer.buffered.start(0) > 4) {
                  buffer.remove(0, video.currentTime - 1.5)
                  return
                }
                const { value, done } = await reader.read()
                if (done) return retry()
                if (!signal.aborted && value) buffer.appendBuffer(value)
              } catch {
                retry()
              }
            }
            buffer.addEventListener('error', retry, { signal })
            buffer.addEventListener('updateend', pump, { signal })
            void pump()
          } catch {
            retry()
          }
        },
        { once: true, signal },
      )
      video.src = URL.createObjectURL(media)
      video.play().catch(() => {})
    },
    [active, cameraReady, stopPlayer],
  )

  const handlePacket = useCallback(
    (s: CamPacket) => {
      camStateRef.current = s
      setCamState(s)
      const waiting = s.state === 'warming' || s.state === 'idle'
      const label = s.state === 'error' ? '硬件异常' : s.state === 'offline' ? '未接入' : '服务离线'
      onLinkStatus(s.online ? (waiting ? '准备中' : '在线') : label, !!s.online && !waiting)
      const res = `${s.width}x${s.height}`
      if (s.presets && !busyRef.current && !dirtyRef.current) {
        setResVal(res)
        if (s.fps !== undefined) setFpsVal(String(s.fps))
        if (s.gop !== undefined) setGopVal(String(s.gop))
        if (s.codec) setCodecVal(s.codec)
        if (s.bitrate_kbps !== undefined) {
          setBitrate(s.bitrate_kbps)
          defaultBitrateRef.current = s.bitrate_kbps
        }
        if (s.quality !== undefined) {
          setQuality(s.quality)
          defaultQualityRef.current = s.quality
        }
        setHflip(Boolean(s.hflip))
        setVflip(Boolean(s.vflip))
      }
      syncPlayer(s, paused, transport)
      if (playerRef.current && imgRef.current && !imgRef.current.hidden && imgRef.current.naturalWidth) {
        setNote('')
        setShotReady(true)
      }
    },
    [onLinkStatus, paused, syncPlayer, transport],
  )

  useModuleStream<CamPacket>('cam', active, handlePacket)

  useEffect(() => stopPlayer, [stopPlayer])

  useEffect(() => {
    if (!active) {
      stopPlayer()
      camStateRef.current = {}
      setCamState({})
      return
    }
    syncPlayer(camStateRef.current, paused, transport)
  }, [active, paused, transport, stopPlayer, syncPlayer])

  useEffect(() => {
    const restore = () => {
      if (active && !paused) syncPlayer(camStateRef.current, paused, transport)
    }
    const visibility = () => {
      if (document.hidden) stopPlayer()
      else restore()
    }
    const pagehide = () => {
      pageHiddenRef.current = true
      stopPlayer()
    }
    const pageshow = () => {
      pageHiddenRef.current = false
      restore()
    }
    document.addEventListener('visibilitychange', visibility)
    window.addEventListener('pagehide', pagehide)
    window.addEventListener('pageshow', pageshow)
    return () => {
      document.removeEventListener('visibilitychange', visibility)
      window.removeEventListener('pagehide', pagehide)
      window.removeEventListener('pageshow', pageshow)
    }
  }, [active, paused, transport, stopPlayer, syncPlayer])

  const handleSubmit = async (e: FormEvent) => {
    e.preventDefault()
    if (busy) return
    setBusy(true)
    setNotice({ text: '执行中…', error: false })
    const [width, height] = resVal.split('x').map(Number)
    const settings: Record<string, unknown> = {
      width,
      height,
      fps: Number(fpsVal),
      codec: codecVal,
      hflip,
      vflip,
    }
    const jpeg = codecVal === 'mjpeg'
    if (jpeg) {
      if (quality !== defaultQualityRef.current) settings.quality = quality
    } else {
      if (bitrate !== defaultBitrateRef.current) settings.bitrate_kbps = bitrate
      settings.gop = Number(gopVal)
    }
    setDirty(false)
    const res = await postCommand<{ ok: boolean; status?: CamPacket }>('cam', 'set', settings)
    setBusy(false)
    if (!res.ok) {
      setDirty(true)
      setNotice({ text: res.error, error: true })
      return
    }
    setNotice({ text: '已应用', error: false })
    if (res.data.status) handlePacket(res.data.status)
  }

  const handleSave = async () => {
    if (busy) return
    setBusy(true)
    setNotice({ text: '执行中…', error: false })
    const res = await postCommand('cam', 'save', {})
    setBusy(false)
    setNotice(res.ok ? { text: '已保存当前运行参数', error: false } : { text: res.error, error: true })
  }

  const takeShot = () => {
    const img = imgRef.current
    const video = videoRef.current
    if (!img || !video) return
    const jpeg = !img.hidden
    const c = document.createElement('canvas')
    c.width = jpeg ? img.naturalWidth : video.videoWidth
    c.height = jpeg ? img.naturalHeight : video.videoHeight
    if (!c.width || !c.height) return
    const ctx = c.getContext('2d')
    if (!ctx) return
    if (jpeg) {
      ctx.translate(camState.hflip ? c.width : 0, camState.vflip ? c.height : 0)
      ctx.scale(camState.hflip ? -1 : 1, camState.vflip ? -1 : 1)
    }
    ctx.drawImage(jpeg ? img : video, 0, 0)
    c.toBlob((blob) => {
      if (!blob) return
      const a = document.createElement('a')
      a.href = URL.createObjectURL(blob)
      a.download = `microduck-cam-${Date.now()}.png`
      a.click()
      setTimeout(() => URL.revokeObjectURL(a.href), 1000)
    }, 'image/png')
  }

  const resList = camState.presets
    ? camState.width && camState.height && !camState.presets.includes(`${camState.width}x${camState.height}`)
      ? [...camState.presets, `${camState.width}x${camState.height}`]
      : camState.presets
    : ['1920x1080']

  const fpsOptions = [10, 15, 20, 25, 30]
  if (camState.fps && !fpsOptions.includes(camState.fps)) fpsOptions.push(camState.fps)
  const gopOptions = [15, 30, 60]
  if (camState.gop && !gopOptions.includes(camState.gop)) gopOptions.push(camState.gop)

  const fpsText = camState.actual_fps == null ? '—' : `${camState.actual_fps} fps`
  const kbpsText = camState.actual_kbps == null ? '—' : `${Math.round(camState.actual_kbps)} kbps`
  const hudText = camState.codec
    ? [
        `${camState.width}x${camState.height}`,
        camState.codec.toUpperCase(),
        camState.codec === 'mjpeg' ? 'HTTP' : transport === 'webrtc' ? 'WebRTC' : 'MSE',
        fpsText,
        kbpsText,
        `丢帧 ${camState.dropped}`,
      ].join(' · ')
    : ''

  const jpeg = codecVal === 'mjpeg'
  const controlsDisabled = busy || !camState.presets

  return (
    <section id="page-cam" role="tabpanel" aria-labelledby="tab-cam" hidden={!active}>
      <div className="grid grid-cols-1 items-start gap-5 lg:grid-cols-[minmax(0,1fr)_348px]">
        <div className="panel-surface overflow-hidden">
          <div
            ref={viewportRef}
            id="cam-viewport"
            className="relative flex aspect-video min-h-[260px] items-center justify-center overflow-hidden bg-[#08090c]"
          >
            <video ref={videoRef} id="cam-video" autoPlay muted playsInline hidden className="size-full object-contain" />
            <img ref={imgRef} id="cam-img" alt="摄像头实时画面" hidden className="size-full object-contain" />
            <p
              id="cam-note"
              role="status"
              hidden={!note}
              className="pointer-events-none absolute top-1/2 left-1/2 -translate-x-1/2 -translate-y-1/2 rounded-full border border-white/15 bg-neutral-900/75 px-4 py-1.5 text-xs font-medium text-white/90 backdrop-blur-md"
            >
              {note}
            </p>
            <div
              id="cam-hud"
              hidden={!hudText}
              className="mono pointer-events-none absolute top-3 left-3 rounded-full border border-white/15 bg-neutral-950/65 px-3 py-1 text-[11.5px] font-medium text-white/90 backdrop-blur-md"
            >
              {hudText}
            </div>
          </div>

          <div className="flex flex-wrap items-center justify-between gap-2 border-t border-[var(--line-subtle)] bg-[var(--surface-subtle)] px-5 py-3.5">
            <GlassButtonGroup aria-label="画面操作" size="md" material="clear" className="w-full [&>button]:flex-1">
              <GlassButtonGroupItem id="cam-pause" onClick={() => {
                setCameraDemand(paused)
                setPaused(!paused)
              }}>
                {paused ? <PlayIcon /> : <PauseIcon />}
                {paused ? '继续' : '暂停'}
              </GlassButtonGroupItem>
              <GlassButtonGroupItem id="cam-shot" disabled={!shotReady} onClick={takeShot}>
                <CameraShotIcon />
                截屏
              </GlassButtonGroupItem>
              <GlassButtonGroupItem
                id="cam-full"
                onClick={async () => {
                  try {
                    if (document.fullscreenElement) await document.exitFullscreen()
                    else await viewportRef.current?.requestFullscreen()
                  } catch {
                    setNotice({ text: '无法进入全屏', error: true })
                  }
                }}
              >
                <FullscreenIcon />
                全屏
              </GlassButtonGroupItem>
            </GlassButtonGroup>
          </div>
        </div>

        <aside className="grid gap-5">
          <section className="panel-surface overflow-hidden">
            <div className="border-b border-[var(--line-subtle)] px-5 py-3.5">
              <h2 className="text-[14px] font-semibold text-[var(--text)]">视频参数</h2>
            </div>
            <form id="cam-form" onSubmit={handleSubmit} className="space-y-4 p-5">
              <div className="grid grid-cols-2 gap-3">
                <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                  <span>分辨率</span>
                  <FieldSelect
                    id="cam-res"
                    aria-label="分辨率"
                    value={resVal}
                    required
                    onValueChange={(v) => {
                      setResVal(v)
                      setDirty(true)
                    }}
                    options={resList.map((r) => ({ value: r, label: r }))}
                  />
                </div>
                <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                  <span>帧率</span>
                  <FieldSelect
                    id="cam-fps"
                    aria-label="帧率"
                    value={fpsVal}
                    required
                    onValueChange={(v) => {
                      setFpsVal(v)
                      setDirty(true)
                    }}
                    options={fpsOptions.map((f) => ({ value: String(f), label: `${f} fps` }))}
                  />
                </div>
              </div>

              <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                <span>编码模式</span>
                <FieldSelect
                  id="cam-codec"
                  aria-label="编码模式"
                  value={codecVal}
                  onValueChange={(v) => {
                    setCodecVal(v)
                    setDirty(true)
                  }}
                  options={[
                    { value: 'h264', label: 'H.264 硬件低带宽' },
                    { value: 'h265', label: 'H.265 硬件省流' },
                    { value: 'mjpeg', label: 'MJPEG 硬件低延迟' },
                  ]}
                />
              </div>

              <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                <span>传输方式</span>
                <FieldSelect
                  id="cam-transport"
                  aria-label="传输方式"
                  value={jpeg ? 'http' : transport}
                  disabled={jpeg}
                  onValueChange={(v) => {
                    if (v === 'fmp4' || v === 'webrtc') {
                      setTransport(v)
                      localStorage.setItem('camTransport', v)
                      stopPlayer()
                    }
                  }}
                  options={[
                    { value: 'fmp4', label: 'fMP4 + MSE' },
                    { value: 'webrtc', label: 'WebRTC 低延迟' },
                    ...(jpeg ? [{ value: 'http', label: 'HTTP multipart（MJPEG）' }] : []),
                  ]}
                />
              </div>

              <div id="cam-h264-opts" hidden={jpeg} className="space-y-3">
                <div className="space-y-1.5">
                  <div className="flex items-center justify-between text-xs font-medium text-[var(--muted)]">
                    <span>码率</span>
                    <output id="cam-bitrate-out" className="mono font-semibold text-[var(--text)]">
                      {bitrate} kbps
                    </output>
                  </div>
                  <RangeSlider
                    label=""
                    value={bitrate}
                    onChange={(v) => {
                      setBitrate(v)
                      setDirty(true)
                    }}
                    min={500}
                    max={8000}
                    step={100}
                    size="sm"
                    showValue={false}
                    lensScale={0.7}
                    theme={theme}
                  />
                </div>

                <div className="grid gap-1.5 text-xs font-medium text-[var(--muted)]">
                  <span>GOP</span>
                  <FieldSelect
                    id="cam-gop"
                    aria-label="GOP"
                    value={gopVal}
                    onValueChange={(v) => {
                      setGopVal(v)
                      setDirty(true)
                    }}
                    options={gopOptions.map((g) => ({ value: String(g), label: String(g) }))}
                  />
                </div>
              </div>

              <div id="cam-mjpeg-opts" hidden={!jpeg} className="space-y-1.5">
                <div className="flex items-center justify-between text-xs font-medium text-[var(--muted)]">
                  <span>画质</span>
                  <output id="cam-quality-out" className="mono font-semibold text-[var(--text)]">
                    {quality}
                  </output>
                </div>
                <RangeSlider
                  label=""
                  value={quality}
                  onChange={(v) => {
                    setQuality(v)
                    setDirty(true)
                  }}
                  min={30}
                  max={95}
                  step={5}
                  size="sm"
                  showValue={false}
                  lensScale={0.7}
                  theme={theme}
                />
              </div>

              <div role="group" aria-label="画面翻转" className="grid grid-cols-2 gap-2.5">
                <label className="relative flex cursor-pointer items-center justify-between gap-2 rounded-xl border border-[var(--line)] bg-[var(--field-bg)] px-3 py-2 transition-colors hover:border-[var(--line-strong)]">
                  <span className="text-xs font-medium text-[var(--text-secondary)]">水平翻转</span>
                  <Switch checked={hflip} onChange={(c) => { setHflip(c); setDirty(true) }} label="" size="sm" theme={theme} />
                  <input
                    id="cam-hflip"
                    type="checkbox"
                    checked={hflip}
                    onChange={(e) => { setHflip(e.target.checked); setDirty(true) }}
                    className="sr-only"
                    aria-label="水平翻转"
                  />
                </label>
                <label className="relative flex cursor-pointer items-center justify-between gap-2 rounded-xl border border-[var(--line)] bg-[var(--field-bg)] px-3 py-2 transition-colors hover:border-[var(--line-strong)]">
                  <span className="text-xs font-medium text-[var(--text-secondary)]">垂直翻转</span>
                  <Switch checked={vflip} onChange={(c) => { setVflip(c); setDirty(true) }} label="" size="sm" theme={theme} />
                  <input
                    id="cam-vflip"
                    type="checkbox"
                    checked={vflip}
                    onChange={(e) => { setVflip(e.target.checked); setDirty(true) }}
                    className="sr-only"
                    aria-label="垂直翻转"
                  />
                </label>
              </div>

              <div className="flex items-center gap-2.5 pt-1">
                <GlassButton
                  id="cam-apply"
                  type="submit"
                  size="md"
                  material="tinted"
                  disabled={controlsDisabled}
                  icon={<CheckIcon />}
                  iconPosition="start"
                  className="flex-1 bg-[#0071e3] text-white dark:bg-[#3291ff]"
                >
                  应用
                </GlassButton>
                <GlassButton
                  id="cam-save"
                  type="button"
                  size="md"
                  material="clear"
                  disabled={controlsDisabled}
                  icon={<SaveIcon />}
                  iconPosition="start"
                  onClick={handleSave}
                  className="flex-1"
                >
                  保存
                </GlassButton>
              </div>
              <p id="cam-notice" role="status" data-error={notice.error ? 'true' : 'false'} className="notice-pill">
                {notice.text}
              </p>
            </form>
          </section>

          <section className="panel-surface overflow-hidden">
            <div className="border-b border-[var(--line-subtle)] px-5 py-3.5">
              <h2 className="text-[14px] font-semibold text-[var(--text)]">状态与诊断</h2>
            </div>
            <dl className="divide-y divide-[var(--line-subtle)] px-5 py-1.5">
              {[
                { dt: '传感器', id: 'cam-sensor', val: camState.sensor ?? '—' },
                { dt: '设备', id: 'cam-device', val: camState.device ?? '—' },
                { dt: '实测帧率', id: 'cam-actual_fps', val: fpsText },
                { dt: '实测码率', id: 'cam-actual_kbps', val: kbpsText },
                { dt: '帧序号', id: 'cam-frame_seq', val: camState.frame_seq ?? '—' },
                { dt: '丢帧数', id: 'cam-dropped', val: camState.dropped ?? '—' },
                { dt: '观看人数', id: 'cam-viewers', val: camState.viewers ?? '—' },
                { dt: '配置代数', id: 'cam-generation', val: camState.generation ?? '—' },
              ].map((row) => (
                <div key={row.id} className="flex min-h-9 items-center justify-between gap-3 py-2">
                  <dt className="text-[12.5px] text-[var(--muted)]">{row.dt}</dt>
                  <dd id={row.id} className="mono text-[12.5px] font-semibold text-[var(--text)]">
                    {String(row.val)}
                  </dd>
                </div>
              ))}
            </dl>
          </section>
        </aside>
      </div>
    </section>
  )
}
