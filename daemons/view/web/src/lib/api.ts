import { useEffect, useRef } from 'react'

export type ModuleName = 'gamepad' | 'imu' | 'cam' | 'voice' | 'tof'

export const TABS: readonly { id: ModuleName; label: string }[] = [
  { id: 'gamepad', label: '手柄' },
  { id: 'imu', label: 'IMU' },
  { id: 'cam', label: '摄像头' },
  { id: 'voice', label: '语音' },
  { id: 'tof', label: 'ToF' },
]

export const MCU_ERRORS = [
  '',
  '模块忙',
  '姿态不足',
  '检测到移动',
  '姿态重复',
  '拟合矩阵奇异',
  '校准质量不足',
  '校准超时',
  '命令顺序错误',
  '参数不合法',
  '超过串口带宽预算',
  'Flash 校验失败',
  'IMU 未就绪',
]

const ERRORS: Record<string, string> = {
  busy: '设备忙',
  timeout: '应答超时',
  offline: '服务离线',
  origin: '请通过板端 IP 访问',
  protocol: '应答校验失败',
  serial: '串口通信失败',
  service: '板端服务无响应',
  arguments: '参数不合法',
  invalid_command: '振动参数不合法',
}

export interface NoticeState {
  text: string
  error: boolean
}

export async function postCommand<T = Record<string, unknown>>(
  module: ModuleName,
  action: string,
  body: Record<string, unknown> | File,
): Promise<{ ok: true; data: T } | { ok: false; error: string }> {
  try {
    const response = await fetch(`/api/${module}/${action}`, {
      method: 'POST',
      headers: {
        'Content-Type': body instanceof File ? 'application/octet-stream' : 'application/json',
      },
      body: body instanceof File ? body : JSON.stringify(body),
    })
    const result = (await response.json()) as Record<string, unknown> & {
      ok?: boolean
      result?: number
      error?: string
      uncertain?: boolean
    }
    if (!result.ok) {
      let msg = result.result
        ? MCU_ERRORS[result.result] || `错误 ${result.result}`
        : ERRORS[result.error || ''] || result.error || '请求失败'
      if (action === 'firmware' && result.result === 8) msg = '旧固件需先通过 SWD 安装 Bootloader'
      if (result.error === 'package') msg = '升级包长度、板型或 CRC32 错误'
      if (result.uncertain) msg += '（状态待确认）'
      return { ok: false, error: msg }
    }
    return { ok: true, data: result as unknown as T }
  } catch {
    return { ok: false, error: '服务无响应' }
  }
}

export function useModuleStream<T = Record<string, unknown>>(
  module: ModuleName,
  active: boolean,
  onPacket: (packet: T) => void,
) {
  const onPacketRef = useRef(onPacket)
  onPacketRef.current = onPacket

  useEffect(() => {
    if (!active) return
    let source: EventSource | null = null
    let watchdog = 0
    let lastPacket = performance.now()
    let disposed = false

    const teardown = () => {
      if (source) {
        source.close()
        source = null
      }
      if (watchdog) {
        window.clearInterval(watchdog)
        watchdog = 0
      }
    }

    const start = () => {
      teardown()
      if (disposed || document.hidden) return
      lastPacket = performance.now()
      const current = new EventSource(`/api/events?module=${module}`)
      source = current
      current.onmessage = (event) => {
        if (source !== current || disposed) return
        lastPacket = performance.now()
        try {
          onPacketRef.current(JSON.parse(event.data) as T)
        } catch {
          // ignore malformed event payload
        }
      }
      current.onerror = () => {
        if (source === current && !disposed) {
          onPacketRef.current({ online: false, state: 'unavailable' } as unknown as T)
        }
      }
      const limit = module === 'gamepad' ? 350 : 1500
      watchdog = window.setInterval(() => {
        if (performance.now() - lastPacket > limit) {
          onPacketRef.current({ online: false, state: 'unavailable' } as unknown as T)
        }
      }, 150)
    }

    const onVisibility = () => {
      if (document.hidden) teardown()
      else start()
    }
    const onPageShow = (e: PageTransitionEvent) => {
      if (e.persisted) start()
    }

    start()
    document.addEventListener('visibilitychange', onVisibility)
    window.addEventListener('pagehide', teardown)
    window.addEventListener('pageshow', onPageShow)

    return () => {
      disposed = true
      teardown()
      document.removeEventListener('visibilitychange', onVisibility)
      window.removeEventListener('pagehide', teardown)
      window.removeEventListener('pageshow', onPageShow)
    }
  }, [module, active])
}

export function formatFixed(value: number | undefined | null, digits = 3): string {
  return typeof value === 'number' && Number.isFinite(value) ? value.toFixed(digits) : '—'
}

export function formatSigned(value: number | undefined | null, digits = 3): string {
  if (typeof value !== 'number' || !Number.isFinite(value)) return '—'
  const eps = 0.5 * Math.pow(10, -digits)
  const clean = Math.abs(value) < eps ? 0 : value
  return (clean < 0 ? '' : '+') + clean.toFixed(digits)
}
