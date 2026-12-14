import { useThermal } from '@/lib/presence'

const labels = { NORMAL: '正常', WARM: '温热', HOT: '高温', PROTECT: '保护' }

export function ThermalReadout() {
  const reading = useThermal()
  const temperature = reading?.temperature_mc
  const frequency = reading?.frequency_khz
  const state = reading?.state
  const cooling = reading?.cooling_state
  const limit = reading?.max_khz
  const max = reading?.hardware_max_khz
  return (
    <p id="thermal-status" className="mb-3 text-right text-xs text-[var(--muted)]">
      <span className="mono">SoC {temperature == null ? '—' : `${(temperature / 1000).toFixed(1)} °C`}</span>
      {' · '}{state ? labels[state] : '温度不可用'}
      {' · '}<span className="mono">CPU {frequency == null ? '—' : `${(frequency / 1000).toFixed(0)} MHz`}</span>
      {limit != null && max != null && <span className="mono"> · 上限 {limit / 1000}/{max / 1000} MHz</span>}
      {cooling != null && cooling > 0 && <span> · 温控降频 {cooling}/{reading?.cooling_max_state}</span>}
    </p>
  )
}
