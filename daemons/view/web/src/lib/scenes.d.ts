export interface GamepadSceneState {
  online: boolean
  lx: number
  ly: number
  rx: number
  ry: number
  lt: number
  rt: number
}

export interface ImuSceneState {
  euler?: number[]
  quaternion?: number[]
}

export interface TofSceneState {
  valid?: boolean
  grid?: number
  min_mm?: number
  distance_mm?: number[]
  status?: number[]
}

export interface TofRenderOptions {
  mode: '2d' | '3d'
  max: number
  numbers: boolean
  selected: number
  azimuth: number
  pitch: number
  levels: number[]
}

export interface ScenesApi {
  gamepad: (
    canvas: HTMLCanvasElement,
    state: GamepadSceneState,
    glow: Record<string, number>,
    dims: { w: number; h: number } | null,
  ) => void
  imu: (
    canvas: HTMLCanvasElement,
    quat: number[] | null,
    dims: { w: number; h: number } | null,
  ) => void
  tof: (
    canvas: HTMLCanvasElement,
    state: TofSceneState,
    options: TofRenderOptions,
  ) => (x: number, y: number) => number
  toQuaternion: (state: ImuSceneState) => number[] | null
  slerpQuat: (a: number[], b: number[], t: number) => number[]
  quatDelta: (a: number[] | null, b: number[] | null) => number
  euler: (state: ImuSceneState, q: number[] | null) => number[] | null
}

declare global {
  interface Window {
    scenes: ScenesApi
  }
}

export {}
