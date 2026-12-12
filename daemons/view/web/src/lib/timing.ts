import type { ModuleName } from './api'

let pending: ModuleName | undefined
let start = 0
let mode = 'cold'

export function startView(module: ModuleName, initial = false) {
  pending = module
  start = initial ? 0 : performance.now()
  mode = initial ? 'cold' : 'switch'
}

export function firstFrame(module: ModuleName, transport = '') {
  if (module !== pending || document.hidden) return
  pending = undefined
  recordTime([mode, module, transport].filter(Boolean).join('.'), start)
}

export function recordTime(key: string, from: number) {
  const name = 'microduck.' + key
  const ms = performance.measure(name, { start: from }).duration
  try {
    // Keep cold navigations across reloads in this tab. Never upload timings.
    const samples: number[] = JSON.parse(sessionStorage.getItem(name) || '[]')
    samples.push(Math.round(ms * 10) / 10)
    const last = samples.slice(-30)
    sessionStorage.setItem(name, JSON.stringify(last))
    const sorted = last.sort((a, b) => a - b)
    const percentile = (p: number) => sorted[Math.ceil(p * sorted.length) - 1]
    console.info(name, { count: sorted.length, p50: percentile(0.5), p95: percentile(0.95), max: percentile(1) })
  } catch {
    // User Timing remains available when session storage is disabled.
  }
}
