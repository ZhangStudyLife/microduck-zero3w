import { useSyncExternalStore } from 'react'

type ThermalReading = {
  temperature_mc: number | null
  frequency_khz: number | null
  max_khz: number | null
  hardware_max_khz: number | null
  cooling_state: number | null
  cooling_max_state: number | null
  state: 'NORMAL' | 'WARM' | 'HOT' | 'PROTECT' | null
}

declare global {
  interface Window {
    microduckPresence: {
      id: string
      first: Promise<ThermalReading | null> | null
      send: (visible: boolean, camera: boolean, signal?: AbortSignal) => Promise<ThermalReading | null>
    }
  }
}

const page = window.microduckPresence
export const pageId = page.id
const listeners = new Set<() => void>()
let thermal: ThermalReading | null = null
let camera = true
let cameraConfirmed = false
let visible = false
let hidden = false
let heartbeat = 0
let lastAck = -Infinity
let pending: AbortController | null = null

function subscribe(listener: () => void) {
  listeners.add(listener)
  return () => listeners.delete(listener)
}

export const useThermal = () => useSyncExternalStore(subscribe, () => thermal)
export const usePageReady = () => useSyncExternalStore(subscribe, () => thermal !== null)
export const useCameraReady = () => useSyncExternalStore(subscribe, () => cameraConfirmed)

function publish(reading: ThermalReading | null) {
  thermal = reading
  cameraConfirmed = camera && !!reading
  for (const listener of listeners) listener()
}

async function renew() {
  pending?.abort()
  if (performance.now() - lastAck >= 3000 && thermal) publish(null)
  const controller = new AbortController()
  pending = controller
  const request = page.first ?? page.send(true, camera, controller.signal)
  page.first = null
  const reading = await request
  if (controller.signal.aborted) return
  if (reading) {
    lastAck = performance.now()
    publish(reading)
  }
}

function syncVisibility() {
  const next = !hidden && !document.hidden
  // The tab may have been hidden while the initial bundle was downloading.
  if (next === visible && !page.first) return
  visible = next
  if (visible) {
    void renew()
    heartbeat = window.setInterval(renew, 1000)
  } else {
    window.clearInterval(heartbeat)
    page.first = null
    pending?.abort()
    publish(null)
    void page.send(false, false)
  }
}

export function setCameraDemand(wanted: boolean) {
  camera = wanted
  cameraConfirmed = false
  for (const listener of listeners) listener()
  if (visible) void renew()
}

document.addEventListener('visibilitychange', syncVisibility)
window.addEventListener('pagehide', () => {
  hidden = true
  syncVisibility()
})
window.addEventListener('pageshow', () => {
  hidden = false
  syncVisibility()
})
syncVisibility()
