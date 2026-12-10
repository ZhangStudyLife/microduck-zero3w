"use strict";

const $ = id => document.getElementById(id);

// Cache frequently updated DOM nodes once
const dom = {
  activeLink: $("active-link"),
  padCanvas: $("pad-canvas"),
  padPressed: $("pad-pressed"),
  padPaired: $("pad-paired"),
  padTrusted: $("pad-trusted"),
  padConnected: $("pad-connected"),
  padInput: $("pad-input"),
  padError: $("pad-error"),
  padLeft: $("pad-left"),
  padRight: $("pad-right"),
  padDpad: $("pad-dpad"),
  padTrigger: $("pad-trigger"),
  padNotice: $("pad-notice"),
  imuCanvas: $("imu-canvas"),
  poseNote: $("pose-note"),
  roll: $("roll"),
  pitch: $("pitch"),
  yaw: $("yaw"),
  imuSeq: $("imu-seq"),
  sensorError: $("sensor-error"),
  uartErrors: $("uart-errors"),
  crcErrors: $("crc-errors"),
  txDropped: $("tx-dropped"),
  imuMissed: $("imu-missed"),
  dmaErrors: $("dma-errors"),
  hostOverruns: $("host-overruns"),
  hostFrameErrors: $("host-frame-errors"),
  imuDebug: $("imu-debug"),
  imuBaud: $("imu-baud"),
  imuRate: $("imu-rate"),
  configNotice: $("config-notice"),
  calState: $("cal-state"),
  calDetail: $("cal-detail"),
  calProgress: $("cal-progress"),
  calNotice: $("cal-notice"),
  calParams: $("cal-params"),
  firmwareId: $("firmware-id"),
  firmwareSize: $("firmware-size"),
  firmwareCrc: $("firmware-crc"),
  flashDrop: $("flash-drop"),
  flashFile: $("flash-file"),
  flashFileName: $("flash-file-name"),
  flashFileMeta: $("flash-file-meta"),
  flashPickTag: $("flash-pick-tag"),
  flashProgressWrap: $("flash-progress-wrap"),
  flashProgress: $("flash-progress"),
  flashPct: $("flash-pct"),
  flashState: $("flash-state"),
  flashNotice: $("flash-notice"),
  rumbleLeft: $("rumble-left"),
  rumbleRight: $("rumble-right"),
  rumbleLeftOut: $("rumble-left-out"),
  rumbleRightOut: $("rumble-right-out"),
  rumbleDuration: $("rumble-duration"),
  rumbleButtons: Array.from(document.querySelectorAll("[data-rumble]")),
  imuButtons: Array.from(document.querySelectorAll("[data-imu]")),
  calButtons: Array.from(document.querySelectorAll("[data-cal]")),
  maskInputs: Array.from(document.querySelectorAll("[data-mask]")),
  rawRows: [$("raw-gyro-row"), $("raw-accel-row")],
  filteredRows: [$("filtered-gyro-row"), $("filtered-accel-row")],
  rawCells: Array.from({ length: 6 }, (_, i) => $("raw-" + i)),
  filteredCells: Array.from({ length: 6 }, (_, i) => $("filtered-" + i))
};

const setText = (el, value) => {
  const s = String(value);
  if (el.textContent !== s) el.textContent = s;
};
const format = (value, digits = 3) => Number.isFinite(value) ? value.toFixed(digits) : "—";
const formatSigned = (value, digits = 3) => {
  if (!Number.isFinite(value)) return "—";
  const eps = 0.5 * Math.pow(10, -digits);
  const clean = Math.abs(value) < eps ? 0 : value;
  return (clean < 0 ? "" : "+") + clean.toFixed(digits);
};

const padKeys = ["A", "B", "X", "Y", "LB", "RB", "VIEW", "MENU", "L3", "R3", "LOGO"];
const allPadInputs = [...padKeys, "UP", "DOWN", "LEFT", "RIGHT"];
const idlePad = { online: false, buttons: 0, dx: 0, dy: 0, lx: 0, ly: 0, rx: 0, ry: 0, lt: 0, rt: 0 };
const padStates = {
  waiting_bluetooth: "等待蓝牙", needs_pairing: "等待配对", connecting: "连接中",
  waiting_input: "等待输入", online: "在线", unavailable: "离线"
};
const calStates = ["空闲", "等待姿态", "等待稳定", "采样中", "求解中", "校准完成", "校准失败"];
const mcuErrors = [
  "", "模块忙", "姿态不足", "检测到移动", "姿态重复", "拟合矩阵奇异", "校准质量不足",
  "校准超时", "命令顺序错误", "参数不合法", "超过串口带宽预算", "Flash 校验失败", "IMU 未就绪"
];
const errors = {
  busy: "设备忙", timeout: "应答超时", offline: "服务离线",
  origin: "请通过板端 IP 访问", protocol: "应答校验失败", serial: "串口通信失败",
  service: "板端服务无响应", arguments: "参数不合法", invalid_command: "振动参数不合法"
};

let moduleName = "gamepad";
let events = null;
let lastPacket = 0;
let watchdog = null;

// Gamepad live & smoothed animation state
let gamepadState = idlePad;
const padDisplay = { online: false, lx: 0, ly: 0, rx: 0, ry: 0, lt: 0, rt: 0 };
const btnGlow = Object.fromEntries(allPadInputs.map(name => [name, 0]));
let padRaf = 0;
let padLastTs = 0;
let padPressedKey = "";
const padSize = { w: 0, h: 0 };

// IMU live & smoothed animation state
let imuState = { online: false };
let imuReady = false;
let imuTargetQ = null;
let imuDisplayQ = null;
let imuRaf = 0;
let imuLastTs = 0;
const imuSize = { w: 0, h: 0 };
let selectedFlashFile = null;
let lastFlashKey = "";

let configKey = "";
let configDirty = false;
let lastControlSig = "";
const tabs = ["gamepad", "imu", "cam", "voice", "tof"];
const hashTab = () => tabs.includes(location.hash.slice(1)) ? location.hash.slice(1) : "gamepad";
const busy = { gamepad: false, imu: false, cam: false, voice: false, tof: false };

function setHeaderStatus(name, online) {
  dom.activeLink.classList.toggle("live", online);
  setText(dom.activeLink.lastElementChild, name);
}

function notify(el, message, error = false) {
  el.dataset.error = String(error);
  setText(el, message);
}

function activeKeys(state) {
  const list = [];
  for (let i = 0; i < padKeys.length; i++) {
    if (state.buttons & (1 << i)) list.push(padKeys[i]);
  }
  if (state.dy < 0) list.push("UP");
  if (state.dy > 0) list.push("DOWN");
  if (state.dx < 0) list.push("LEFT");
  if (state.dx > 0) list.push("RIGHT");
  return list;
}

function padFrame(now) {
  padRaf = 0;
  if (moduleName !== "gamepad" || document.hidden) {
    padLastTs = 0;
    return;
  }
  const dt = padLastTs ? Math.min((now - padLastTs) / 1000, 0.05) : 1 / 60;
  padLastTs = now;

  // Frame-rate independent exponential smoothing for buttery 60/120/144Hz stick & trigger motion
  const alpha = 1 - Math.exp(-dt * 48);
  let moving = false;

  padDisplay.online = gamepadState.online;
  for (const axis of ["lx", "ly", "rx", "ry", "lt", "rt"]) {
    const target = gamepadState[axis] || 0;
    const diff = target - padDisplay[axis];
    if (Math.abs(diff) > 0.0005) {
      padDisplay[axis] += diff * alpha;
      moving = true;
    } else {
      padDisplay[axis] = target;
    }
  }

  // Instant press lighting + crisp 90ms smooth fade-out on release (zero allocations per frame)
  const decay = dt * 11;
  const bits = gamepadState.buttons || 0;
  for (let i = 0; i < padKeys.length; i++) {
    const name = padKeys[i];
    if (bits & (1 << i)) {
      btnGlow[name] = 1;
    } else if (btnGlow[name] > 0) {
      btnGlow[name] = Math.max(0, btnGlow[name] - decay);
      if (btnGlow[name] > 0) moving = true;
    }
  }
  const dpadActive = [
    ["UP", gamepadState.dy < 0],
    ["DOWN", gamepadState.dy > 0],
    ["LEFT", gamepadState.dx < 0],
    ["RIGHT", gamepadState.dx > 0]
  ];
  for (let i = 0; i < 4; i++) {
    const [name, active] = dpadActive[i];
    if (active) {
      btnGlow[name] = 1;
    } else if (btnGlow[name] > 0) {
      btnGlow[name] = Math.max(0, btnGlow[name] - decay);
      if (btnGlow[name] > 0) moving = true;
    }
  }

  scenes.gamepad(dom.padCanvas, padDisplay, btnGlow, padSize.w ? padSize : null);

  if (moving) {
    padRaf = requestAnimationFrame(padFrame);
  } else {
    padLastTs = 0;
  }
}

function schedulePadDraw() {
  if (moduleName !== "gamepad" || document.hidden || padRaf) return;
  padRaf = requestAnimationFrame(padFrame);
}

function imuFrame(now) {
  imuRaf = 0;
  if (moduleName !== "imu" || document.hidden) {
    imuLastTs = 0;
    return;
  }
  const dt = imuLastTs ? Math.min((now - imuLastTs) / 1000, 0.05) : 1 / 60;
  imuLastTs = now;

  let moving = false;
  if (!imuTargetQ) {
    imuDisplayQ = null;
  } else if (!imuDisplayQ) {
    imuDisplayQ = imuTargetQ.slice();
  } else {
    const delta = scenes.quatDelta(imuDisplayQ, imuTargetQ);
    if (delta > 0.000004) {
      const alpha = 1 - Math.exp(-dt * 30);
      imuDisplayQ = scenes.slerpQuat(imuDisplayQ, imuTargetQ, alpha);
      moving = true;
    } else {
      imuDisplayQ = imuTargetQ.slice();
    }
  }

  scenes.imu(dom.imuCanvas, imuDisplayQ, imuSize.w ? imuSize : null);

  if (moving) {
    imuRaf = requestAnimationFrame(imuFrame);
  } else {
    imuLastTs = 0;
  }
}

function scheduleImuDraw() {
  if (moduleName !== "imu" || document.hidden || imuRaf || !imuReady) return;
  imuRaf = requestAnimationFrame(imuFrame);
}

function renderGamepad(packet) {
  const next = packet.online ? packet : idlePad;
  const pressed = activeKeys(next);
  if (!next.online) {
    for (const name of allPadInputs) btnGlow[name] = 0;
  } else {
    for (const name of pressed) btnGlow[name] = 1;
  }
  gamepadState = next;
  schedulePadDraw();

  setHeaderStatus(next.online ? "在线" : (padStates[packet.state] || "连接中"), next.online, packet.age_ms);

  const keySig = pressed.join(",");
  if (keySig !== padPressedKey) {
    padPressedKey = keySig;
    dom.padPressed.replaceChildren(...pressed.map(name => {
      const el = document.createElement("span");
      el.className = "key-tag";
      el.textContent = name;
      return el;
    }));
  }

  dom.padPaired.classList.toggle("on", packet.paired === 1);
  dom.padTrusted.classList.toggle("on", packet.trusted === 1);
  dom.padConnected.classList.toggle("on", packet.connected === 1);
  setText(dom.padInput, packet.input && packet.input !== "-" ? packet.input : "—");

  const showError = !!(packet.error && packet.error !== "-");
  dom.padError.hidden = !showError;
  if (showError) setText(dom.padError, packet.error);

  const pair = (a, b, digits) => format(a, digits) + " / " + format(b, digits);
  setText(dom.padLeft, next.online ? pair(next.lx, next.ly, 3) : "—");
  setText(dom.padRight, next.online ? pair(next.rx, next.ry, 3) : "—");
  setText(dom.padDpad, next.online ? pair(next.dx, next.dy, 0) : "—");
  setText(dom.padTrigger, next.online ? pair(next.lt, next.rt, 3) : "—");
  setControls();
}

function updateConfig(status, force = false) {
  if (!status) return;
  const key = [status.baud, status.rate, status.mask].join("/");
  if (force || (!configDirty && key !== configKey)) {
    if (Array.from(dom.imuBaud.options).some(option => Number(option.value) === status.baud))
      dom.imuBaud.value = status.baud;
    dom.imuRate.value = status.rate;
    for (const item of dom.maskInputs)
      item.checked = !!(status.mask & Number(item.dataset.mask));
    configKey = key;
    configDirty = false;
  }
}

function updateCalibration(status) {
  const mode = status?.cal_mode;
  const state = status?.cal_state;
  const label = [null, "陀螺", "加速度"][mode];
  setText(dom.calState, status ? [label, calStates[state] || "未知"].filter(Boolean).join(" · ") : "—");

  const parts = [];
  if (mode === 1) parts.push(status.samples + " / 60000");
  if (mode === 2) parts.push(status.poses + " / 12");
  if (status?.cal_error) parts.push(mcuErrors[status.cal_error] || "错误 " + status.cal_error);
  setText(dom.calDetail, parts.join(" · "));

  const pct = state === 5 ? 100 :
    mode === 1 ? 100 * status.samples / 60000 :
    mode === 2 ? 100 * status.poses / 12 : 0;
  if (dom.calProgress.value !== pct) dom.calProgress.value = pct;
}

const validFlashFile = file => !!file && file.size > 12 && file.size <= 57356;

function setFirmwareInfo(info) {
  const loaded = !!info;
  dom.firmwareId.classList.toggle("loaded", loaded);
  setText(dom.firmwareSize, loaded ? info.size + " B" : "—");
  setText(dom.firmwareCrc, loaded ? info.crc32.toString(16).padStart(8, "0") : "—");
}

function setFlashFile(file) {
  selectedFlashFile = file || null;
  const has = !!selectedFlashFile;
  const valid = validFlashFile(selectedFlashFile);
  dom.flashDrop.classList.toggle("has-file", has && valid);
  dom.flashDrop.classList.toggle("invalid", has && !valid);
  if (!has) {
    setText(dom.flashFileName, "选择 .imu 固件包");
    setText(dom.flashFileMeta, "点击或拖拽至此 · ≤ 56 KB");
    setText(dom.flashPickTag, "选择");
  } else {
    setText(dom.flashFileName, selectedFlashFile.name);
    setText(dom.flashFileMeta, `${selectedFlashFile.size} B${valid ? "" : " · 大小无效"}`);
    setText(dom.flashPickTag, "更换");
    notify(dom.flashNotice, valid ? "" : "升级包大小无效", !valid);
  }
  setControls();
}

function renderImu(packet) {
  imuState = packet;
  imuReady = true;
  const flash = packet.flash;
  const flashKey = flash ? `${flash.stage}|${flash.result}|${flash.errno}` : "";
  if (flashKey !== lastFlashKey) {
    lastFlashKey = flashKey;
    if (flash?.stage && flash.stage !== "idle") notify(dom.flashNotice, "");
  }
  let message = "";
  let flashStateKind = "";
  let flashPct = 0;
  let flashPctText = "";
  if (flash?.stage === "flashing") {
    setFirmwareInfo(null);
    flashStateKind = "active";
    flashPct = flash.total > 0 ? Math.min(100, Math.round(100 * flash.written / flash.total)) : 0;
    flashPctText = flash.total > 0 ? flashPct + "%" : "";
    message = `升级中 · ${flash.written} / ${flash.total} B`;
  } else if (flash?.stage === "verified") {
    flashStateKind = "ok";
    flashPct = 100;
    flashPctText = "100%";
    message = "升级完成，运行固件已核对";
  } else if (flash?.result) {
    flashStateKind = "error";
    flashPct = flash.total > 0 ? Math.min(100, Math.round(100 * flash.written / flash.total)) : 0;
    if (flash.result === 8) message = "旧固件需先通过 SWD 安装 Bootloader";
    else if (flash.errno === 110) message = `${flash.stage} 应答超时，可重新提交同一升级包`;
    else message = `${flash.stage} 失败 · ${flash.result > 0 ? "MCU " + flash.result : "errno " + flash.errno}`;
  }
  dom.flashProgressWrap.hidden = !message;
  if (message) {
    dom.flashProgressWrap.dataset.state = flashStateKind;
    setText(dom.flashState, message);
    setText(dom.flashPct, flashPctText);
    const showBar = flashStateKind !== "error" || flashPct > 0;
    dom.flashProgress.hidden = !showBar;
    if (showBar && dom.flashProgress.value !== flashPct) dom.flashProgress.value = flashPct;
  }
  const fresh = packet.online && packet.age_ms >= 0 && packet.age_ms <= 200;
  const q = fresh && packet.valid ? scenes.toQuaternion(packet) : null;
  imuTargetQ = q;
  scheduleImuDraw();

  let note = "";
  if (flash?.stage === "flashing") note = "固件升级中";
  else if (packet.pending) note = "配置待确认，请扫描";
  else if (!packet.online) note = "等待连接";
  else if (!fresh) note = "数据超时";
  else if (packet.sensor_error || (packet.flags & 32)) note = "传感器异常";
  else if (!packet.valid && (packet.flags & 64)) note = "预热中";
  else if (!packet.valid) note = "姿态无效";
  else if (!q) note = "未启用姿态输出";

  const statusText = flash?.stage === "flashing" ? "升级中" :
    !packet.online ? (packet.pending ? "待确认" : "离线") :
    !fresh ? "超时" : packet.valid ? "在线" : "姿态无效";
  setHeaderStatus(statusText, !!(fresh && packet.valid), packet.age_ms);

  dom.poseNote.hidden = !note;
  if (note) setText(dom.poseNote, note);

  const angles = q ? scenes.euler(packet, q) : null;
  setText(dom.roll, formatSigned(angles?.[0], 2));
  setText(dom.pitch, formatSigned(angles?.[1], 2));
  setText(dom.yaw, formatSigned(angles?.[2], 2));
  setText(dom.imuSeq, fresh && packet.mask ? "# " + packet.seq : "# —");

  const hasRaw = !!(fresh && packet.raw);
  const hasFiltered = !!(fresh && packet.filtered);
  for (const row of dom.rawRows) row.classList.toggle("dimmed", !hasRaw);
  for (const row of dom.filteredRows) row.classList.toggle("dimmed", !hasFiltered);
  for (let i = 0; i < 6; i++) {
    setText(dom.rawCells[i], formatSigned(hasRaw ? packet.raw[i] : undefined, 3));
    setText(dom.filteredCells[i], formatSigned(hasFiltered ? packet.filtered[i] : undefined, 3));
  }

  const s = packet.status;
  setText(dom.sensorError, s?.sensor_error ?? "—");
  setText(dom.uartErrors, s ? s.rx_errors + " / " + s.tx_errors : "—");
  setText(dom.crcErrors, s?.crc_errors ?? "—");
  setText(dom.txDropped, s?.tx_dropped ?? "—");
  setText(dom.imuMissed, s?.missed ?? "—");
  setText(dom.dmaErrors, s ? s.dma_timeouts + " / " + s.dma_errors : "—");
  setText(dom.hostOverruns, s?.host_overruns ?? "—");
  setText(dom.hostFrameErrors, s?.host_frame_errors ?? "—");
  updateConfig(s);
  updateCalibration(s);
  setControls();
}

function setControls() {
  updateTofControls();
  $("cam-apply").disabled = $("cam-save").disabled = busy.cam || !camState.presets;
  const s = imuState.status;
  const flashReady = validFlashFile(selectedFlashFile);
  const sig = `${busy.gamepad}|${gamepadState.online}|${busy.imu}|${imuState.flash?.stage}|${imuState.online}|${flashReady}|${s?.cal_mode}|${s?.cal_state}|${s?.poses}`;
  if (sig === lastControlSig) return;
  lastControlSig = sig;

  const padDisabled = busy.gamepad || !gamepadState.online;
  for (const btn of dom.rumbleButtons) btn.disabled = padDisabled;

  for (const btn of dom.imuButtons) {
    const action = btn.dataset.imu;
    btn.disabled = busy.imu || imuState.flash?.stage === "flashing" ||
      (action === "flash" ? !flashReady : (action !== "scan" && !imuState.online));
  }

  const phase = s?.cal_state;
  const working = phase >= 1 && phase <= 4;
  const ready = s?.cal_mode === 2 && phase === 1;
  const permitted = {
    gyro: !working, accel: !working, capture: ready, solve: ready && s.poses >= 12, cancel: working
  };
  for (const btn of dom.calButtons)
    btn.disabled = busy.imu || !imuState.online || !s || !permitted[btn.dataset.cal];
}

async function command(module, action, body, noticeEl, success) {
  if (busy[module]) return null;
  busy[module] = true;
  setControls();
  notify(noticeEl, "执行中…");
  try {
    const response = await fetch("/api/" + module + "/" + action, {
      method: "POST",
      headers: { "Content-Type": body instanceof File ? "application/octet-stream" : "application/json" },
      body: body instanceof File ? body : JSON.stringify(body)
    });
    const result = await response.json();
    if (!result.ok) {
      let error = result.result ? (mcuErrors[result.result] || "错误 " + result.result) :
        (errors[result.error] || result.error);
      if (action === "firmware" && result.result === 8) error = "旧固件需先通过 SWD 安装 Bootloader";
      if (result.error === "package") error = "升级包长度、板型或 CRC32 错误";
      if (result.uncertain) error += "（状态待确认）";
      notify(noticeEl, error, true);
      return null;
    }
    if (success) notify(noticeEl, success);
    return result;
  } catch {
    notify(noticeEl, "服务无响应", true);
    return null;
  } finally {
    busy[module] = false;
    setControls();
  }
}

const video = $("cam-video"), img = $("cam-img");
const transportSelect = $("cam-transport");
let camTransport = localStorage.getItem("camTransport") === "webrtc" ? "webrtc" : "fmp4";
let camState = {}, camPaused = false, camConfigDirty = false;
let player = null, retryCam = 0;

function camNote(text) {
  setText($("cam-note"), text);
  $("cam-note").hidden = !text;
}

function stopPlayer() {
  clearTimeout(retryCam);
  retryCam = 0;
  if (player) {
    player.abort();
    player.pc?.close();
    video.srcObject = null;
    player = null;
    img.removeAttribute("src");
    if (video.hasAttribute("src")) {
      const url = video.src;
      video.removeAttribute("src");
      video.load();
      URL.revokeObjectURL(url);
    }
  }
  img.hidden = video.hidden = true;
  $("cam-shot").disabled = true;
}

function catchUp() {
  const ranges = video.buffered;
  if (ranges.length && ranges.end(ranges.length - 1) - video.currentTime > 0.35)
    video.currentTime = ranges.end(ranges.length - 1) - 0.08;
}

async function syncPlayer() {
  const { codec, generation, online, hflip, vflip } = camState;
  if (moduleName !== "cam" || document.hidden || !events || camPaused || online !== true) {
    stopPlayer();
    camNote(camPaused ? "已暂停" : (camState.error && camState.error !== "-" ? camState.error : "等待连接"));
    return;
  }
  const jpeg = codec === "mjpeg", transport = jpeg ? "http" : camTransport;
  const key = codec + "/" + transport + "/" + generation;
  img.style.transform = jpeg ? `scale(${hflip ? -1 : 1}, ${vflip ? -1 : 1})` : "";
  if (player?.key === key || retryCam) return;
  stopPlayer();
  const session = new AbortController();
  const { signal } = session;
  player = session;
  session.key = key;
  camNote("等待画面…");
  function retry() {
    if (player !== session) return;
    stopPlayer();
    camNote("连接中断，正在重连…");
    retryCam = setTimeout(() => { retryCam = 0; syncPlayer(); }, 1000);
  }
  function ready() {
    if (player !== session) return;
    camNote("");
    $("cam-shot").disabled = false;
  }
  if (jpeg) {
    img.hidden = false;
    img.addEventListener("load", ready, { signal });
    img.addEventListener("error", retry, { signal });
    img.src = "/api/cam/stream.mjpeg?g=" + generation;
    return;
  }
  video.hidden = false;
  video.style.transform = "";
  video.addEventListener("loadeddata", ready, { signal });
  if (transport === "webrtc") {
    try {
      if (!window.RTCPeerConnection) throw Error("当前浏览器不支持 WebRTC");
      const pc = session.pc = new RTCPeerConnection();
      pc.addTransceiver("video", { direction: "recvonly" });
      pc.ontrack = e => {
        if (signal.aborted) return;
        video.srcObject = e.streams[0] || new MediaStream([e.track]);
        video.play().catch(() => {});
      };
      pc.onconnectionstatechange = () => {
        if (["failed", "disconnected", "closed"].includes(pc.connectionState)) retry();
      };
      const offer = await pc.createOffer();
      await pc.setLocalDescription(offer);
      const response = await fetch("/api/cam/webrtc/offer", {
        method: "POST", headers: { "Content-Type": "application/json" }, signal,
        body: JSON.stringify({ sdp: offer.sdp, codec })
      });
      const res = await response.json();
      if (!response.ok || !res.ok) {
        const messages = { browser_no_h265: "当前浏览器 WebRTC 不支持 H.265，请切回 fMP4 或 H.264",
          webrtc_sdp: "浏览器没有可用的 WebRTC 视频格式", viewers: "观看人数已达上限" };
        throw Error(messages[res.error] || "WebRTC 连接协商失败");
      }
      if (!signal.aborted) await pc.setRemoteDescription({ type: "answer", sdp: res.sdp });
    } catch (err) {
      if (signal.aborted) return;
      if (session.pc) { session.pc.onconnectionstatechange = null; session.pc.close(); }
      camNote(err.message || "WebRTC 连接失败");
    }
    return;
  }
  const codecs = codec === "h265" ? ["hvc1.1.6.L120.80", "hvc1.1.6.L120.90", "hev1.1.6.L120.80"] : ["avc1.4d4028"];
  const camMime = codecs.map(c => 'video/mp4; codecs="' + c + '"').find(m => window.MediaSource?.isTypeSupported(m));
  if (!camMime) {
    camNote(codec === "h265" ? "当前浏览器不支持 H.265 播放，请切换 H.264 或 MJPEG" :
      "浏览器不支持 H.264 实时播放，请切换到 MJPEG 并应用");
    return;
  }
  const media = new MediaSource();
  video.addEventListener("error", retry, { signal });
  video.addEventListener("timeupdate", catchUp, { signal });
  media.addEventListener("sourceopen", async () => {
    try {
      const buffer = media.addSourceBuffer(camMime);
      const response = await fetch("/api/cam/stream.mp4?g=" + generation, { signal });
      if (!response.ok) throw Error();
      const reader = response.body.getReader();
      // Read one chunk per updateend so pending browser data stays bounded.
      async function pump() {
        if (signal.aborted) return;
        try {
          catchUp();
          if (buffer.buffered.length && video.currentTime - buffer.buffered.start(0) > 4) {
            buffer.remove(0, video.currentTime - 1.5);
            return;
          }
          const { value, done } = await reader.read();
          if (done) return retry();
          if (!signal.aborted) buffer.appendBuffer(value);
        } catch { retry(); }
      }
      buffer.addEventListener("error", retry, { signal });
      buffer.addEventListener("updateend", pump, { signal });
      pump();
    } catch { retry(); }
  }, { once: true, signal });
  video.src = URL.createObjectURL(media);
  video.play().catch(() => {});
}

function camFields() {
  const jpeg = $("cam-codec").value === "mjpeg";
  transportSelect.disabled = jpeg;
  transportSelect.value = jpeg ? "http" : camTransport;
  $("cam-h264-opts").hidden = jpeg;
  $("cam-mjpeg-opts").hidden = !jpeg;
  setText($("cam-bitrate-out"), $("cam-bitrate").value + " kbps");
  setText($("cam-quality-out"), $("cam-quality").value);
}

function renderCam(s) {
  camState = s;
  setHeaderStatus(s.online ? "在线" : "离线", !!s.online, s.age_ms);
  const fps = s.actual_fps == null ? "—" : s.actual_fps + " fps";
  const kbps = s.actual_kbps == null ? "—" : Math.round(s.actual_kbps) + " kbps";
  for (const key of ["sensor", "device", "generation", "frame_seq", "dropped", "viewers"])
    setText($("cam-" + key), s[key] ?? "—");
  setText($("cam-actual_fps"), fps);
  setText($("cam-actual_kbps"), kbps);
  const res = s.width + "x" + s.height;
  setText($("cam-hud"), s.codec ? [res, s.codec.toUpperCase(), s.codec === "mjpeg" ? "HTTP" : camTransport === "webrtc" ? "WebRTC" : "MSE", fps, kbps, "丢帧 " + s.dropped].join(" · ") : "");
  if (s.presets && !busy.cam && !camConfigDirty) {
    const select = $("cam-res");
    const sizes = s.presets.includes(res) ? s.presets : [...s.presets, res];
    if (Array.from(select.options, o => o.value).join() !== sizes.join())
      select.replaceChildren(...sizes.map(size => new Option(size, size)));
    select.value = res;
    for (const key of ["fps", "gop"]) {
      const el = $("cam-" + key);
      if (!Array.from(el.options).some(o => Number(o.value) === s[key])) addOptions(el, [s[key]], "");
      el.value = s[key];
    }
    $("cam-codec").value = s.codec;
    for (const [id, value] of [["cam-bitrate", s.bitrate_kbps], ["cam-quality", s.quality]]) {
      const slider = $(id);
      slider.value = value;
      slider.defaultValue = slider.value;
    }
    $("cam-hflip").checked = s.hflip;
    $("cam-vflip").checked = s.vflip;
    camFields();
  }
  syncPlayer();
  // Multipart images can display frames before the browser fires load.
  if (player && !img.hidden && img.naturalWidth) {
    camNote("");
    $("cam-shot").disabled = false;
  }
  setControls();
}

$("cam-pause").onclick = () => {
  camPaused = !camPaused;
  setText($("cam-pause"), camPaused ? "继续" : "暂停");
  syncPlayer();
};
$("cam-full").onclick = async () => {
  try {
    if (document.fullscreenElement) await document.exitFullscreen();
    else await $("cam-viewport").requestFullscreen();
  } catch { notify($("cam-notice"), "无法进入全屏", true); }
};
$("cam-shot").onclick = () => {
  const jpeg = !img.hidden, canvas = document.createElement("canvas");
  canvas.width = jpeg ? img.naturalWidth : video.videoWidth;
  canvas.height = jpeg ? img.naturalHeight : video.videoHeight;
  if (!canvas.width || !canvas.height) return;
  const ctx = canvas.getContext("2d");
  if (jpeg) {
    ctx.translate(camState.hflip ? canvas.width : 0, camState.vflip ? canvas.height : 0);
    ctx.scale(camState.hflip ? -1 : 1, camState.vflip ? -1 : 1);
  }
  ctx.drawImage(jpeg ? img : video, 0, 0);
  canvas.toBlob(blob => {
    if (!blob) return;
    const a = document.createElement("a");
    a.href = URL.createObjectURL(blob);
    a.download = "microduck-cam-" + Date.now() + ".png";
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 1000);
  }, "image/png");
};
addOptions($("cam-fps"), [10, 15, 20, 25, 30], " fps");
addOptions($("cam-gop"), [15, 30, 60], "");
$("cam-fps").value = $("cam-gop").value = 30;
camFields();
transportSelect.onchange = () => {
  camTransport = transportSelect.value;
  localStorage.setItem("camTransport", camTransport);
  stopPlayer();
  renderCam(camState);
};
$("cam-form").oninput = e => {
  if (e.target !== transportSelect) { camConfigDirty = true; camFields(); }
};
$("cam-form").onsubmit = async event => {
  event.preventDefault();
  const [width, height] = $("cam-res").value.split("x").map(Number);
  const settings = { width, height, fps: Number($("cam-fps").value), codec: $("cam-codec").value,
    hflip: $("cam-hflip").checked, vflip: $("cam-vflip").checked };
  const jpeg = settings.codec === "mjpeg";
  const slider = $(jpeg ? "cam-quality" : "cam-bitrate");
  if (slider.value !== slider.defaultValue) settings[jpeg ? "quality" : "bitrate_kbps"] = Number(slider.value);
  if (!jpeg) settings.gop = Number($("cam-gop").value);
  camConfigDirty = false;
  const result = await command("cam", "set", settings, $("cam-notice"), "已应用");
  if (!result) camConfigDirty = true;
  else if (moduleName === "cam" && events && result.status) renderCam(result.status);
};
$("cam-save").onclick = () => command("cam", "save", {}, $("cam-notice"), "已保存当前运行参数");

const KWS_META = [
  { id: "sherpa-en-int8", label: "sherpa-en-int8 (英文推荐)", group: "Sherpa Zipformer（0 误触推荐）", family: "sherpa", recThresh: 0.25, mem_mb: 55, continuous_score: false, keywords: ["Hey Friday"] },
  { id: "sherpa-zhen-c16-int8", label: "sherpa-zhen-c16-int8 (中英 C16)", group: "Sherpa Zipformer（0 误触推荐）", family: "sherpa", recThresh: 0.20, mem_mb: 55, continuous_score: false, keywords: ["Hey Friday", "天猫精灵"] },
  { id: "sherpa-zhen-c8-int8", label: "sherpa-zhen-c8-int8 (中英 C8)", group: "Sherpa Zipformer（0 误触推荐）", family: "sherpa", recThresh: 0.18, mem_mb: 52, continuous_score: false, keywords: ["Hey Friday", "天猫精灵"] },
  { id: "sherpa-en-fp32", label: "sherpa-en-fp32 (英文 FP32)", group: "Sherpa Zipformer（0 误触推荐）", family: "sherpa", recThresh: 0.25, mem_mb: 62, continuous_score: false, keywords: ["Hey Friday"] },
  { id: "sherpa-zhen-c16-fp32", label: "sherpa-zhen-c16-fp32 (中英 FP32)", group: "Sherpa Zipformer（0 误触推荐）", family: "sherpa", recThresh: 0.20, mem_mb: 61, continuous_score: false, keywords: ["Hey Friday", "天猫精灵"] },
  { id: "sherpa-zhen-c8-fp32", label: "sherpa-zhen-c8-fp32 (中英 C8 FP32)", group: "Sherpa Zipformer（0 误触推荐）", family: "sherpa", recThresh: 0.18, mem_mb: 58, continuous_score: false, keywords: ["Hey Friday", "天猫精灵"] },
  { id: "tcn-friday", label: "tcn-friday (极轻 ~30MB)", group: "Causal TCN（极轻专词 · 建议开校验）", family: "tcn", recThresh: 0.80, mem_mb: 30, continuous_score: true, keywords: ["Hey Friday"] }
];

const ASR_META = [
  { id: "doubao-2.0", label: "doubao-2.0 (豆包流式 2.0)", group: "云端流式", mode: "cloud", modeLabel: "云端流式", streaming: true, supports_verify: true, uses_threads: false, mem_mb: 5, loadSec: 0 },
  { id: "cloud-aliyun", label: "cloud-aliyun (阿里云流式)", group: "云端流式", mode: "cloud", modeLabel: "云端流式", streaming: true, supports_verify: false, uses_threads: false, mem_mb: 5, loadSec: 0 },
  { id: "cloud-doubao", label: "cloud-doubao (豆包 v1)", group: "云端流式", mode: "cloud", modeLabel: "云端流式", streaming: true, supports_verify: false, uses_threads: false, mem_mb: 5, loadSec: 0 },
  { id: "cpu-zipformer-small", label: "cpu-zipformer-small (~106MB)", group: "本地流式（CPU · 实时出字）", mode: "cpu-stream", modeLabel: "CPU 流式", streaming: true, supports_verify: false, uses_threads: true, mem_mb: 106, loadSec: 10 },
  { id: "cpu-zipformer", label: "cpu-zipformer (~290MB)", group: "本地流式（CPU · 实时出字）", mode: "cpu-stream", modeLabel: "CPU 流式", streaming: true, supports_verify: false, uses_threads: true, mem_mb: 290, loadSec: 28 },
  { id: "cpu-paraformer", label: "cpu-paraformer (~315MB)", group: "本地流式（CPU · 实时出字）", mode: "cpu-stream", modeLabel: "CPU 流式", streaming: true, supports_verify: false, uses_threads: true, mem_mb: 315, loadSec: 21 },
  { id: "vad-paraformer", label: "vad-paraformer (~172MB)", group: "本地断句（VAD · 停顿出整句）", mode: "cpu-vad", modeLabel: "CPU 断句", streaming: false, supports_verify: false, uses_threads: true, mem_mb: 172, loadSec: 16 },
  { id: "vad-sensevoice", label: "vad-sensevoice (~337MB)", group: "本地断句（VAD · 停顿出整句）", mode: "cpu-vad", modeLabel: "CPU 断句", streaming: false, supports_verify: false, uses_threads: true, mem_mb: 337, loadSec: 22 },
  { id: "rknn-paraformer", label: "rknn-paraformer (NPU ~749MB)", group: "本地断句（VAD · 停顿出整句）", mode: "npu-vad", modeLabel: "NPU 断句", streaming: false, supports_verify: false, uses_threads: false, mem_mb: 749, loadSec: 23 },
  { id: "rknn-sensevoice", label: "rknn-sensevoice (NPU)", group: "本地断句（VAD · 停顿出整句）", mode: "npu-vad", modeLabel: "NPU 断句", streaming: false, supports_verify: false, uses_threads: false, mem_mb: 360, loadSec: 20 }
];

const VOICE_DEFAULT_CFG = {
  kws_engine: "sherpa-zhen-c16-int8",
  thresh: 0.20,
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
  asr_primary: "doubao-2.0",
  asr_secondary: "",
  asr_threads: 2
};

const VOICE_PRESETS = {
  cloud: {
    name: "主力·豆包",
    patch: { kws_engine: "sherpa-zhen-c16-int8", thresh: 0.20, boost: 1.5, threads: 1, asr_primary: "doubao-2.0", asr_secondary: "", verify: false, agc: true, gain: 16, hot: 6000 }
  },
  local: {
    name: "纯本地离线",
    patch: { kws_engine: "sherpa-zhen-c16-int8", thresh: 0.20, boost: 1.5, threads: 1, asr_primary: "cpu-zipformer-small", asr_secondary: "", asr_threads: 2, verify: false, agc: true, gain: 16, hot: 6000 }
  },
  ab: {
    name: "云端 vs 本地",
    patch: { kws_engine: "sherpa-zhen-c16-int8", thresh: 0.20, boost: 1.5, threads: 1, asr_primary: "doubao-2.0", asr_secondary: "cpu-zipformer-small", asr_threads: 2, verify: false, agc: true, gain: 16, hot: 6000 }
  }
};

let voiceServerCfg = null;
let voiceDraft = { ...VOICE_DEFAULT_CFG };
let voiceLastSecondary = "cpu-zipformer-small";
let voiceOnline = false;
let voiceRuntimeState = "IDLE";
let voiceConnecting = false;
let voiceLastDb = null;
let voiceHitTimer = 0;
let voiceLogFilter = "all";
let voiceInspectorView = "log";
let voiceCaps = {
  mem_avail_mb: -1,
  kws: Object.fromEntries(KWS_META.map(m => [m.id, { ...m, available: true, reason: "" }])),
  asr: Object.fromEntries(ASR_META.map(m => [m.id, { ...m, available: true, reason: "" }]))
};
const voiceLogs = [];
const voiceComparisons = [];
const voiceLiveSession = {
  pConnect: -1, pTtft: -1, pText: "", pPartial: false,
  sConnect: -1, sTtft: -1, sText: "", sPartial: false,
  active: false
};
const voiceSlotLoad = {
  kws: { state: "ready", backend: "sherpa-zhen-c16-int8", elapsed_ms: 0, load_ms: 0, error: "" },
  primary: { state: "ready", backend: VOICE_DEFAULT_CFG.asr_primary, elapsed_ms: 0, load_ms: 0, error: "" },
  secondary: { state: "idle", backend: "", elapsed_ms: 0, load_ms: -1, error: "" }
};
const voiceStateLabels = {
  IDLE: "待机", VERIFYING: "云端校验", LISTENING: "聆听中",
  HOT_WINDOW: "连续热窗", unavailable: "语音离线"
};

function fmtClock(ts) {
  const d = new Date(ts || Date.now());
  return d.toTimeString().slice(0, 8);
}

function getKwsCap(id) {
  return voiceCaps.kws[id] || KWS_META.find(m => m.id === id) || KWS_META[0];
}

function getAsrCap(id) {
  return voiceCaps.asr[id] || ASR_META.find(m => m.id === id) || ASR_META[0];
}

function secondaryDisableReason(primaryId, candidateId) {
  const cand = getAsrCap(candidateId);
  if (!cand.available) return cand.reason || "模型不可用";
  if (candidateId === primaryId) return "已作为主引擎";
  const prim = getAsrCap(primaryId);
  if (prim.mode !== "cloud" && cand.mode !== "cloud" && (prim.mem_mb + cand.mem_mb > 350)) {
    return "双本地超内存";
  }
  return "";
}

function isVoicePreloading() {
  const pLoading = voiceSlotLoad.primary.state === "loading";
  const sLoading = Boolean(voiceServerCfg?.asr_secondary) && voiceSlotLoad.secondary.state === "loading";
  return pLoading || sLoading;
}

function activePreloadElapsedSec() {
  const msVal = voiceSlotLoad.primary.state === "loading"
    ? voiceSlotLoad.primary.elapsed_ms
    : voiceSlotLoad.secondary.elapsed_ms;
  return (Math.max(0, msVal || 0) / 1000).toFixed(1);
}

function pickValidSecondary(primaryId, preferredId) {
  const candidates = [preferredId, voiceLastSecondary, "cpu-zipformer-small", "doubao-2.0", "vad-paraformer", ...ASR_META.map(m => m.id)];
  for (const id of candidates) {
    if (id && !secondaryDisableReason(primaryId, id)) return id;
  }
  return "";
}

function voiceConfigDiffs() {
  if (!voiceServerCfg) return [];
  const diffs = [];
  const a = voiceServerCfg;
  const b = voiceDraft;
  const effA = Boolean(a.verify && getAsrCap(a.asr_primary).supports_verify);
  const effB = Boolean(b.verify && getAsrCap(b.asr_primary).supports_verify);
  if (effA !== effB) diffs.push(effB ? "开启云端校验(4步)" : "关闭云端校验(3步)");
  if (a.asr_primary !== b.asr_primary) diffs.push("主引擎→" + b.asr_primary);
  if ((a.asr_secondary || "") !== (b.asr_secondary || "")) {
    diffs.push(b.asr_secondary ? ("开启对比→" + b.asr_secondary) : "关闭 A/B 对比");
  }
  if (a.kws_engine !== b.kws_engine) diffs.push("唤醒→" + b.kws_engine);
  if (Math.abs((a.thresh ?? 0.25) - b.thresh) > 0.004) diffs.push("阈值→" + b.thresh.toFixed(2));
  if (Math.abs((a.boost ?? 1.5) - b.boost) > 0.04 && getKwsCap(b.kws_engine).family === "sherpa") {
    diffs.push("Boost→" + b.boost.toFixed(1));
  }
  if ((a.cons ?? 3) !== b.cons && getKwsCap(b.kws_engine).family === "tcn") diffs.push("连续帧→" + b.cons);
  if ((a.cooldown_ms ?? 1200) !== b.cooldown_ms) diffs.push("冷却→" + b.cooldown_ms + "ms");
  if ((a.threads ?? 1) !== b.threads) diffs.push("KWS核→" + b.threads);
  if ((a.asr_threads ?? 2) !== b.asr_threads) diffs.push("ASR核→" + b.asr_threads);
  if (Boolean(a.agc) !== Boolean(b.agc)) diffs.push(b.agc ? "开启AGC" : "关闭AGC");
  if (Math.round(a.gain ?? 16) !== Math.round(b.gain)) diffs.push("增益→" + Math.round(b.gain) + "x");
  if (Boolean(a.ding) !== Boolean(b.ding)) diffs.push(b.ding ? "开启提示音" : "关闭提示音");
  if (effB && (a.preroll ?? 2000) !== b.preroll) diffs.push("预卷→" + b.preroll + "ms");
  if ((a.hot ?? 6000) !== b.hot) diffs.push("热窗→" + (b.hot / 1000).toFixed(1) + "s");
  return diffs;
}

function buildSelectGroups(selectEl, items, currentValue, optionStateFn) {
  const groups = new Map();
  for (const item of items) {
    if (!groups.has(item.group)) groups.set(item.group, []);
    groups.get(item.group).push(item);
  }
  const frag = document.createDocumentFragment();
  for (const [groupName, list] of groups.entries()) {
    const og = document.createElement("optgroup");
    og.label = groupName;
    for (const item of list) {
      const st = optionStateFn(item);
      const opt = document.createElement("option");
      opt.value = item.id;
      opt.disabled = st.disabled;
      opt.textContent = st.disabled ? (item.id + " · [不可选: " + st.reason + "]") : item.label;
      og.appendChild(opt);
    }
    frag.appendChild(og);
  }
  selectEl.replaceChildren(frag);
  if (currentValue) selectEl.value = currentValue;
}

function renderVoicePlaceholder(el, isSecondary) {
  el.textContent = "";
  el.classList.remove("partial", "live-cursor");
  const wrap = document.createElement("div");
  wrap.className = "v-placeholder";
  const targetId = isSecondary ? voiceDraft.asr_secondary : voiceDraft.asr_primary;
  const cap = getAsrCap(targetId);
  const slot = isSecondary ? voiceSlotLoad.secondary : voiceSlotLoad.primary;
  const serverMatches = voiceServerCfg && (isSecondary ? voiceServerCfg.asr_secondary : voiceServerCfg.asr_primary) === targetId;

  if (serverMatches && slot.state === "loading") {
    const line = document.createElement("div");
    const est = cap.loadSec ? ("（约 " + cap.loadSec + "s）") : "";
    line.textContent = "正在预加载本地模型 " + targetId + " " + est + "…";
    const sub = document.createElement("small");
    sub.textContent = "首次加载后将常驻内存，后续唤醒可即刻响应";
    wrap.append(line, sub);
  } else if (serverMatches && slot.state === "error") {
    const line = document.createElement("div");
    line.textContent = "模型加载失败：" + (slot.error || "请切换引擎或检查内存");
    wrap.appendChild(line);
  } else if (voiceLiveSession.active) {
    const line = document.createElement("div");
    line.textContent = voiceConnecting
      ? (cap.mode === "cloud" ? "正在建立云端连接…" : "准备就绪，等待同步开始…")
      : (cap.streaming ? "正在聆听，请直接说话…" : "正在拾音，停顿约 0.5 秒后输出整句…");
    wrap.appendChild(line);
    el.classList.add("live-cursor");
  } else if (isSecondary) {
    const line = document.createElement("div");
    line.textContent = serverMatches
      ? "模型已就绪，唤醒后同步接收同源音频"
      : "点击「应用」后预加载并开启 A/B 并发对比";
    wrap.appendChild(line);
  } else {
    const kwsCap = getKwsCap(voiceDraft.kws_engine);
    const kwsList = kwsCap.keywords?.length ? kwsCap.keywords : ["Hey Friday"];
    const line = document.createElement("div");
    line.append("说 ");
    kwsList.forEach((kw, idx) => {
      if (idx) line.append(" 或 ");
      const kbd = document.createElement("kbd");
      kbd.textContent = kw;
      line.appendChild(kbd);
    });
    line.append(" 唤醒，或点击「手动唤醒」");
    wrap.appendChild(line);
  }
  el.appendChild(wrap);
}

function renderSlotStatusBadge(el, isSecondary) {
  if (!el) return;
  const targetId = isSecondary ? voiceDraft.asr_secondary : voiceDraft.asr_primary;
  const slot = isSecondary ? voiceSlotLoad.secondary : voiceSlotLoad.primary;
  const serverMatches = voiceServerCfg && (isSecondary ? voiceServerCfg.asr_secondary : voiceServerCfg.asr_primary) === targetId;
  const conn = isSecondary ? voiceLiveSession.sConnect : voiceLiveSession.pConnect;
  const ttft = isSecondary ? voiceLiveSession.sTtft : voiceLiveSession.pTtft;

  el.classList.remove("loading", "ready", "error");
  if (serverMatches && slot.state === "loading") {
    el.classList.add("loading");
    setText(el, "预加载 " + (Math.max(0, slot.elapsed_ms || 0) / 1000).toFixed(1) + "s…");
    return;
  }
  if (serverMatches && slot.state === "error") {
    el.classList.add("error");
    setText(el, "加载失败");
    return;
  }
  if (voiceLiveSession.active || conn >= 0 || ttft >= 0) {
    const parts = [];
    if (conn >= 0) parts.push("连 " + conn + "ms");
    if (ttft >= 0) parts.push("首字 " + ttft + "ms");
    setText(el, parts.length ? parts.join(" · ") : (voiceConnecting ? "连接中…" : "聆听中"));
    return;
  }
  if (!serverMatches) {
    setText(el, "待应用");
    return;
  }
  if (slot.state === "ready") {
    el.classList.add("ready");
    setText(el, slot.load_ms > 500 ? ("已就绪 · 预热 " + (slot.load_ms / 1000).toFixed(1) + "s") : "已就绪");
    return;
  }
  setText(el, "—");
}

function renderVoiceStageText() {
  const pEl = $("voice-p-text");
  const sEl = $("voice-s-text");
  if (!pEl || !sEl) return;

  if (voiceLiveSession.pText) {
    pEl.textContent = voiceLiveSession.pText;
    pEl.classList.toggle("partial", voiceLiveSession.pPartial);
    pEl.classList.toggle("live-cursor", voiceLiveSession.active);
  } else {
    renderVoicePlaceholder(pEl, false);
  }

  if (voiceDraft.asr_secondary) {
    if (voiceLiveSession.sText) {
      sEl.textContent = voiceLiveSession.sText;
      sEl.classList.toggle("partial", voiceLiveSession.sPartial);
      sEl.classList.toggle("live-cursor", voiceLiveSession.active);
    } else {
      renderVoicePlaceholder(sEl, true);
    }
  }

  renderSlotStatusBadge($("voice-p-lat"), false);
  if (voiceDraft.asr_secondary) renderSlotStatusBadge($("voice-s-lat"), true);

  const deltaEl = $("voice-ab-delta");
  if (deltaEl) {
    const hasBoth = Boolean(voiceDraft.asr_secondary) && voiceLiveSession.pTtft >= 0 && voiceLiveSession.sTtft >= 0;
    deltaEl.hidden = !hasBoth;
    if (hasBoth) {
      const diff = voiceLiveSession.sTtft - voiceLiveSession.pTtft;
      deltaEl.classList.toggle("b-win", diff < -15);
      if (Math.abs(diff) < 15) setText(deltaEl, "首字持平");
      else if (diff < 0) setText(deltaEl, "B 快 " + Math.abs(diff) + "ms");
      else setText(deltaEl, "A 快 " + diff + "ms");
    }
  }
}

function renderVoicePipeline(vstate, connecting = false) {
  const pCap = getAsrCap(voiceDraft.asr_primary);
  const showVerify = Boolean(voiceDraft.verify && pCap.supports_verify);
  const verifyNode = $("v-step-verify");
  const verifyConn = document.querySelector('#voice-pipeline [data-conn-for="VERIFYING"]');
  if (verifyNode) verifyNode.hidden = !showVerify;
  if (verifyConn) verifyConn.hidden = !showVerify;

  const order = showVerify ? ["IDLE", "VERIFYING", "LISTENING", "HOT_WINDOW"] : ["IDLE", "LISTENING", "HOT_WINDOW"];
  const effectiveState = (!showVerify && vstate === "VERIFYING") ? "LISTENING" : vstate;
  const activeIdx = order.indexOf(effectiveState);

  let visibleNum = 0;
  for (const node of document.querySelectorAll("#voice-pipeline .v-node")) {
    if (node.hidden) {
      node.classList.remove("active", "passed", "connecting");
      continue;
    }
    visibleNum += 1;
    const idxEl = node.querySelector(".v-node-idx");
    if (idxEl) idxEl.textContent = String(visibleNum);
    const st = node.dataset.vstate;
    const pos = order.indexOf(st);
    const isActive = st === effectiveState;
    node.classList.toggle("active", isActive);
    node.classList.toggle("passed", activeIdx > 0 && pos >= 0 && pos < activeIdx);
    node.classList.toggle("connecting", isActive && connecting);
  }

  let connIdx = 0;
  for (const conn of document.querySelectorAll("#voice-pipeline .v-conn")) {
    if (conn.hidden) continue;
    conn.classList.toggle("passed", activeIdx > connIdx);
    connIdx += 1;
  }

  const listenLabel = $("v-listen-label");
  if (listenLabel) {
    setText(listenLabel, (effectiveState === "LISTENING" && connecting) ? "连接中…" : "聆听");
  }

  const wakeBtn = $("voice-wake");
  const stopBtn = $("voice-stop");
  if (wakeBtn && stopBtn) {
    const inSession = voiceOnline && vstate !== "IDLE" && vstate !== "";
    const preloading = voiceOnline && isVoicePreloading();
    wakeBtn.disabled = !voiceOnline || busy.voice || inSession || preloading;
    setText(wakeBtn, preloading ? ("模型预加载中 " + activePreloadElapsedSec() + "s…") : "手动唤醒");
    stopBtn.disabled = !voiceOnline || busy.voice || !inSession;
    stopBtn.classList.toggle("danger-soft", inSession);
  }
}

function updateVoicePulseLabel(hitKeyword) {
  const pulse = $("voice-kws-pulse");
  const txt = $("voice-kws-pulse-text");
  if (!pulse || !txt) return;
  const kwsCap = getKwsCap(voiceDraft.kws_engine);
  const kwsStr = (kwsCap.keywords?.length ? kwsCap.keywords : ["Hey Friday"]).join(" / ");
  if (hitKeyword) {
    pulse.classList.add("hit");
    pulse.classList.remove("paused");
    setText(txt, "已命中唤醒词 · " + hitKeyword);
    clearTimeout(voiceHitTimer);
    voiceHitTimer = setTimeout(() => updateVoicePulseLabel(""), 2400);
    return;
  }
  pulse.classList.remove("hit");
  if (voiceSlotLoad.kws.state === "loading") {
    pulse.classList.add("paused");
    setText(txt, "加载唤醒模型 " + (Math.max(0, voiceSlotLoad.kws.elapsed_ms || 0) / 1000).toFixed(1) + "s…");
    return;
  }
  const paused = voiceRuntimeState !== "IDLE";
  pulse.classList.toggle("paused", paused);
  setText(txt, paused ? "会话进行中（唤醒词检测暂停）" : ("监听中 · " + kwsStr));
}

function refreshVoiceUI() {
  const pCap = getAsrCap(voiceDraft.asr_primary);
  const canVerify = Boolean(pCap.supports_verify);
  if (!canVerify) voiceDraft.verify = false;
  const effVerify = Boolean(voiceDraft.verify && canVerify);

  if (voiceDraft.asr_secondary) {
    const reason = secondaryDisableReason(voiceDraft.asr_primary, voiceDraft.asr_secondary);
    if (reason) {
      const replacement = pickValidSecondary(voiceDraft.asr_primary, "");
      voiceDraft.asr_secondary = replacement;
    }
    if (voiceDraft.asr_secondary) voiceLastSecondary = voiceDraft.asr_secondary;
  }
  const isCompare = Boolean(voiceDraft.asr_secondary);
  const sCap = isCompare ? getAsrCap(voiceDraft.asr_secondary) : null;
  const kCap = getKwsCap(voiceDraft.kws_engine);
  const isTcn = Boolean(kCap.continuous_score);

  // 1. Rebuild selects with exact availability & constraint labels
  buildSelectGroups($("voice-asr-primary"), ASR_META, voiceDraft.asr_primary, item => {
    const cap = getAsrCap(item.id);
    return { disabled: !cap.available, reason: cap.reason || "未安装" };
  });
  buildSelectGroups($("voice-asr-secondary"), ASR_META, voiceDraft.asr_secondary, item => {
    const reason = secondaryDisableReason(voiceDraft.asr_primary, item.id);
    return { disabled: Boolean(reason), reason };
  });
  buildSelectGroups($("voice-kws-engine"), KWS_META, voiceDraft.kws_engine, item => {
    const cap = getKwsCap(item.id);
    return { disabled: !cap.available, reason: cap.reason || "缺少模型" };
  });

  // 2. Mode switch & Compare box
  $("v-mode-single").classList.toggle("active", !isCompare);
  $("v-mode-compare").classList.toggle("active", isCompare);
  $("voice-compare-box").hidden = !isCompare;

  const availAsrCount = ASR_META.filter(m => getAsrCap(m.id).available).length;
  setText($("voice-asr-avail"), "可用 " + availAsrCount + "/" + ASR_META.length);
  if (voiceCaps.mem_avail_mb > 0) {
    setText($("voice-mem-badge"), "可用 RAM " + voiceCaps.mem_avail_mb + " MB");
  }

  setText($("voice-asr-primary-hint"),
    pCap.modeLabel + " · ~" + pCap.mem_mb + " MB" +
    (pCap.loadSec ? (" · 首次预加载约 " + pCap.loadSec + "s") : ""));

  if (isCompare && sCap) {
    const estMb = kCap.mem_mb + pCap.mem_mb + sCap.mem_mb;
    const guard = $("voice-mem-guard");
    guard.className = "v-mem-guard" + (estMb > 360 ? " tight" : "");
    setText(guard, "预估内存 ~" + estMb + " MB" +
      (voiceCaps.mem_avail_mb > 0 ? (" / 可用 " + voiceCaps.mem_avail_mb + " MB") : "") +
      (sCap.loadSec ? (" · 首次预热约 " + sCap.loadSec + "s") : ""));
  }

  // 3. KWS & Verify toggle card
  const kwText = (kCap.keywords?.length ? kCap.keywords : ["Hey Friday"]).join(" · ");
  setText($("voice-kws-kw-tag"), kwText);

  const verifyCard = $("voice-verify-card");
  const verifyInput = $("voice-verify");
  verifyInput.checked = effVerify;
  verifyInput.disabled = !canVerify;
  verifyCard.classList.toggle("locked", !canVerify);
  verifyCard.classList.toggle("on", effVerify);
  setText($("voice-verify-desc"), !canVerify
    ? "仅主引擎为豆包 2.0 时可用"
    : effVerify
      ? "开启 · 主流程显示「云端校验」(4 步)"
      : "关闭 · 主流程无校验节点 (3 步)");

  // 4. Threshold & Advanced dynamic fields
  const recThresh = (KWS_META.find(m => m.id === voiceDraft.kws_engine) || KWS_META[0]).recThresh;
  setText($("voice-thresh-rec"), "推荐 " + recThresh.toFixed(2));
  $("voice-thresh").value = voiceDraft.thresh;
  setText($("voice-thresh-out"), Number(voiceDraft.thresh).toFixed(2));
  $("voice-kws-thresh").style.left = Math.min(99, Math.max(1, voiceDraft.thresh * 100)) + "%";
  setText($("voice-kws-thresh-label"), "阈值 " + Number(voiceDraft.thresh).toFixed(2));

  $("voice-boost-row").hidden = isTcn;
  $("voice-cons-row").hidden = !isTcn;
  $("voice-boost").value = voiceDraft.boost;
  setText($("voice-boost-out"), Number(voiceDraft.boost).toFixed(1));
  $("voice-cons").value = voiceDraft.cons;
  $("voice-cooldown").value = voiceDraft.cooldown_ms;
  $("voice-kws-threads").value = String(voiceDraft.threads);

  const needsAsrThreads = pCap.uses_threads || Boolean(sCap && sCap.uses_threads);
  $("voice-asr-threads-row").hidden = !needsAsrThreads;
  $("voice-asr-threads-note").hidden = needsAsrThreads;
  $("voice-asr-threads").value = String(voiceDraft.asr_threads);

  $("voice-agc").checked = Boolean(voiceDraft.agc);
  $("voice-ding").checked = Boolean(voiceDraft.ding);
  $("voice-gain").value = Math.round(voiceDraft.gain);
  setText($("voice-gain-out"), Math.round(voiceDraft.gain) + "x");
  setText($("voice-gain-label"), voiceDraft.agc ? "静默基础增益 (AGC 开)" : "固定麦克风增益 (AGC 关)");

  $("voice-preroll").value = voiceDraft.preroll;
  $("voice-preroll").disabled = !effVerify;
  $("voice-preroll-hint").hidden = effVerify;
  $("voice-hot").value = voiceDraft.hot;

  setText($("voice-adv-summary"),
    (voiceDraft.agc ? "AGC开" : ("固定" + Math.round(voiceDraft.gain) + "x")) +
    " · 热窗" + (voiceDraft.hot / 1000).toFixed(voiceDraft.hot % 1000 ? 1 : 0) + "s");

  // 5. Transform Main Hero Stage immediately to reflect selections!
  $("voice-rejects-chip").hidden = !effVerify;
  const modePill = $("voice-mode-pill");
  modePill.classList.toggle("compare", isCompare);
  setText(modePill, isCompare ? "A/B 对比" : "单引擎");

  $("voice-stage").dataset.mode = isCompare ? "compare" : "single";
  $("voice-s-card").hidden = !isCompare;
  setText($("voice-p-badge"), (isCompare ? "A · " : "") + voiceDraft.asr_primary);
  setText($("voice-p-mode"), pCap.modeLabel);
  if (isCompare && sCap) {
    setText($("voice-s-badge"), "B · " + voiceDraft.asr_secondary);
    setText($("voice-s-mode"), sCap.modeLabel);
  }

  $("voice-kws-meter-cell").hidden = !isTcn;
  $("voice-kws-pulse-cell").hidden = isTcn;
  updateVoicePulseLabel("");
  renderVoicePipeline(voiceRuntimeState, voiceConnecting);
  renderVoiceStageText();

  // 6. Pending diff bar & preview indicator
  const diffs = voiceConfigDiffs();
  const isDirty = diffs.length > 0;
  $("voice-dirty-bar").hidden = !isDirty;
  $("voice-preview-pill").hidden = !isDirty;
  $("voice-apply").classList.toggle("pulse-apply", isDirty);
  if (isDirty) {
    setText($("voice-dirty-text"), "待应用：" + diffs.slice(0, 3).join(" · ") + (diffs.length > 3 ? " 等 " + diffs.length + " 项" : ""));
  }
}

function appendVoiceLog(ts, tag, level, msg) {
  voiceLogs.push({ ts: ts || Date.now(), tag, level: level || "info", msg });
  if (voiceLogs.length > 200) voiceLogs.shift();
  renderVoiceLogs();
}

function renderVoiceLogs() {
  const box = $("voice-log-box");
  if (!box) return;
  const nearBottom = box.scrollHeight - box.scrollTop - box.clientHeight < 36;
  box.textContent = "";
  const frag = document.createDocumentFragment();
  let shown = 0;
  for (const item of voiceLogs) {
    if (voiceLogFilter !== "all" && item.tag !== voiceLogFilter) continue;
    shown += 1;
    const row = document.createElement("div");
    row.className = "log-line " + item.level;
    const tsEl = document.createElement("span");
    tsEl.className = "log-ts";
    tsEl.textContent = fmtClock(item.ts);
    const tagEl = document.createElement("span");
    tagEl.className = "log-tag " + item.tag;
    tagEl.textContent = item.tag;
    const msgEl = document.createElement("span");
    msgEl.className = "log-msg";
    msgEl.textContent = item.msg;
    row.append(tsEl, tagEl, msgEl);
    frag.appendChild(row);
  }
  if (!shown) {
    const empty = document.createElement("div");
    empty.className = "v-empty";
    empty.textContent = "暂无运行日志，唤醒测试或应用参数后将在此实时显示";
    frag.appendChild(empty);
  }
  box.appendChild(frag);
  if (nearBottom) box.scrollTop = box.scrollHeight;
}

function renderVoiceComparisons() {
  const list = $("voice-cmp-list");
  const countEl = $("voice-cmp-count");
  if (countEl) setText(countEl, voiceComparisons.length);
  if (!list) return;
  list.textContent = "";
  if (!voiceComparisons.length) {
    const empty = document.createElement("div");
    empty.className = "v-empty";
    empty.textContent = "暂无识别记录，唤醒说一句话后将自动沉淀在此（开启 A/B 对比时将并排展示首字延迟差）";
    list.appendChild(empty);
    return;
  }
  const frag = document.createDocumentFragment();
  for (const row of voiceComparisons) {
    const card = document.createElement("article");
    card.className = "v-sess-card";

    const meta = document.createElement("div");
    meta.className = "v-sess-meta";
    const leftMeta = document.createElement("span");
    leftMeta.className = "mono";
    leftMeta.textContent = fmtClock(row.ts) + " · " + (row.manual ? "手动唤醒" : (row.kws_engine + " (" + (row.wake_keyword || "KWS") + ")"));
    const rightMeta = document.createElement("span");
    rightMeta.className = "mono dim";
    const totalS = row.primary?.total_ms >= 0 ? (row.primary.total_ms / 1000).toFixed(1) + "s" : "";
    rightMeta.textContent = (row.verify_used ? "云端校验" : "直通") + (totalS ? " · " + totalS : "");
    meta.append(leftMeta, rightMeta);
    card.appendChild(meta);

    const p = row.primary || {};
    const s = row.secondary;
    const cols = document.createElement("div");
    cols.className = "v-sess-cols" + (s ? " dual" : "");

    const makeSlot = (slot, isSec, deltaEl) => {
      const box = document.createElement("div");
      box.className = "v-sess-slot " + (isSec ? "secondary" : "primary");
      const head = document.createElement("div");
      head.className = "v-sess-slot-head";
      const badge = document.createElement("span");
      badge.className = "badge " + (isSec ? "secondary" : "primary");
      badge.textContent = (isSec ? "B · " : (s ? "A · " : "")) + (slot.backend || "—");
      const lat = document.createElement("span");
      lat.className = "mono dim";
      const parts = [];
      if (Number.isFinite(slot.connect_ms) && slot.connect_ms >= 0) parts.push("连 " + slot.connect_ms + "ms");
      if (Number.isFinite(slot.ttft_ms) && slot.ttft_ms >= 0) parts.push("TTFT " + slot.ttft_ms + "ms");
      lat.textContent = parts.join(" · ") || "—";
      head.append(badge, lat);
      if (deltaEl) head.appendChild(deltaEl);
      const text = document.createElement("div");
      text.className = "v-sess-text";
      text.textContent = slot.text || "(无有效识别文本)";
      if (!slot.text) text.classList.add("dim");
      box.append(head, text);
      return box;
    };

    let deltaBadge = null;
    if (s && Number.isFinite(p.ttft_ms) && p.ttft_ms >= 0 && Number.isFinite(s.ttft_ms) && s.ttft_ms >= 0) {
      const diff = s.ttft_ms - p.ttft_ms;
      if (Math.abs(diff) >= 15) {
        deltaBadge = document.createElement("span");
        deltaBadge.className = "v-delta mono " + (diff < 0 ? "faster" : "slower");
        deltaBadge.textContent = (diff < 0 ? "快 " : "慢 ") + Math.abs(diff) + "ms";
      }
    }

    cols.appendChild(makeSlot(p, false, null));
    if (s) cols.appendChild(makeSlot(s, true, deltaBadge));
    card.appendChild(cols);
    frag.appendChild(card);
  }
  list.appendChild(frag);
}

function setVoiceInspectorView(view) {
  voiceInspectorView = view;
  $("voice-view-log").hidden = view !== "log";
  $("voice-view-cmp").hidden = view !== "cmp";
  $("voice-log-tools").hidden = view !== "log";
  $("voice-cmp-tools").hidden = view !== "cmp";
  for (const tab of document.querySelectorAll("[data-vview]")) {
    const active = tab.dataset.vview === view;
    tab.classList.toggle("active", active);
    tab.setAttribute("aria-selected", String(active));
  }
}

function applyCapabilities(caps) {
  if (!caps) return;
  if (Number.isFinite(caps.mem_avail_mb)) voiceCaps.mem_avail_mb = caps.mem_avail_mb;
  if (Array.isArray(caps.kws)) {
    for (const item of caps.kws) {
      const base = KWS_META.find(m => m.id === item.id) || {};
      voiceCaps.kws[item.id] = { ...base, ...item };
    }
  }
  if (Array.isArray(caps.asr)) {
    for (const item of caps.asr) {
      const base = ASR_META.find(m => m.id === item.id) || {};
      voiceCaps.asr[item.id] = { ...base, ...item };
    }
  }
}

function syncVoiceServerConfig(cfg, force = false) {
  if (!cfg) return;
  const wasDirty = voiceConfigDiffs().length > 0;
  voiceServerCfg = { ...VOICE_DEFAULT_CFG, ...cfg };
  if (force || !wasDirty) {
    voiceDraft = { ...voiceServerCfg };
    if (voiceDraft.asr_secondary) voiceLastSecondary = voiceDraft.asr_secondary;
  }
  refreshVoiceUI();
}

function applySlotLoad(data) {
  if (data.kws_load) voiceSlotLoad.kws = { ...voiceSlotLoad.kws, ...data.kws_load };
  if (data.primary_load) voiceSlotLoad.primary = { ...voiceSlotLoad.primary, ...data.primary_load };
  if (data.secondary_load) voiceSlotLoad.secondary = { ...voiceSlotLoad.secondary, ...data.secondary_load };
}

function renderVoice(data) {
  if (moduleName !== "voice") return;
  if (data.online === false || data.state === "unavailable") {
    voiceOnline = false;
    voiceRuntimeState = "";
    voiceConnecting = false;
    setHeaderStatus("语音离线", false, "—");
    renderVoicePipeline("", false);
    return;
  }
  voiceOnline = true;
  const ev = data.ev || "";
  if (ev === "status") {
    if (data.capabilities) applyCapabilities(data.capabilities);
    applySlotLoad(data);
    voiceRuntimeState = data.state || "IDLE";
    voiceConnecting = Boolean(data.connecting);
    voiceLiveSession.active = voiceRuntimeState !== "IDLE";
    if (Number.isFinite(data.rms_db)) voiceLastDb = data.rms_db;
    const headerMetric = voiceLastDb !== null ? (voiceLastDb.toFixed(1) + " dBFS") : "—";
    setHeaderStatus(isVoicePreloading() ? "模型预加载" : (voiceStateLabels[voiceRuntimeState] || voiceRuntimeState), true, headerMetric);
    setText($("voice-wakes"), data.wakes ?? 0);
    setText($("voice-rejects"), data.rejects ?? 0);
    setText($("voice-peak-mb"), Number.isFinite(data.peak_mb) ? data.peak_mb.toFixed(1) + " MB" : "—");
    if (data.config) syncVoiceServerConfig(data.config, false);
    else {
      renderVoicePipeline(voiceRuntimeState, voiceConnecting);
      renderVoiceStageText();
    }
  } else if (ev === "telemetry") {
    voiceRuntimeState = data.state || "IDLE";
    voiceConnecting = Boolean(data.connecting);
    if (data.k_load) {
      voiceSlotLoad.kws.state = data.k_load;
      if (data.k_load === "loading") voiceSlotLoad.kws.elapsed_ms = data.k_load_ms || 0;
      else if (Number.isFinite(data.k_load_ms)) voiceSlotLoad.kws.load_ms = data.k_load_ms;
      if (data.k_load === "loading") updateVoicePulseLabel("");
    }
    if (data.p_load) {
      voiceSlotLoad.primary.state = data.p_load;
      if (data.p_load === "loading") voiceSlotLoad.primary.elapsed_ms = data.p_load_ms || 0;
      else if (Number.isFinite(data.p_load_ms)) voiceSlotLoad.primary.load_ms = data.p_load_ms;
    }
    if (data.s_load) {
      voiceSlotLoad.secondary.state = data.s_load;
      if (data.s_load === "loading") voiceSlotLoad.secondary.elapsed_ms = data.s_load_ms || 0;
      else if (Number.isFinite(data.s_load_ms)) voiceSlotLoad.secondary.load_ms = data.s_load_ms;
    }
    const db = Number.isFinite(data.rms_db) ? data.rms_db : -60;
    voiceLastDb = db;
    setHeaderStatus(isVoicePreloading() ? "模型预加载" : (voiceStateLabels[voiceRuntimeState] || voiceRuntimeState), true, db.toFixed(1) + " dBFS");
    renderVoicePipeline(voiceRuntimeState, voiceConnecting);
    if (isVoicePreloading()) renderVoiceStageText();
    const pct = Math.max(0, Math.min(100, ((db + 60) / 60) * 100));
    $("voice-rms-bar").style.width = pct.toFixed(1) + "%";
    setText($("voice-rms-text"), db.toFixed(1) + " dBFS");
    const gainText = Number.isFinite(data.gain) ? data.gain.toFixed(1) + "x" : "—";
    setText($("voice-agc-live"), (voiceServerCfg?.agc ?? voiceDraft.agc ? "AGC " : "固定 ") + gainText);
    const score = Number.isFinite(data.kws_score) ? data.kws_score : 0;
    $("voice-kws-bar").style.width = Math.min(100, score * 100).toFixed(1) + "%";
    setText($("voice-kws-text"), score.toFixed(3) + " / " + Number(voiceDraft.thresh).toFixed(2));
  } else if (ev === "state") {
    voiceRuntimeState = data.v || "IDLE";
    voiceConnecting = Boolean(data.connecting);
    if (voiceRuntimeState === "IDLE") {
      voiceLiveSession.active = false;
      voiceConnecting = false;
      if (data.reason === "asr_error") {
        notify($("voice-notice"), "本次识别异常中断，请查看下方日志", true);
      }
    } else {
      if (!voiceLiveSession.active) {
        voiceLiveSession.pConnect = voiceLiveSession.pTtft = -1;
        voiceLiveSession.sConnect = voiceLiveSession.sTtft = -1;
        voiceLiveSession.pText = voiceLiveSession.sText = "";
        voiceLiveSession.pPartial = voiceLiveSession.sPartial = false;
      }
      voiceLiveSession.active = true;
    }
    setHeaderStatus(isVoicePreloading() ? "模型预加载" : (voiceStateLabels[voiceRuntimeState] || voiceRuntimeState), true,
      voiceLastDb !== null ? (voiceLastDb.toFixed(1) + " dBFS") : "—");
    renderVoicePipeline(voiceRuntimeState, voiceConnecting);
    updateVoicePulseLabel("");
    renderVoiceStageText();
    appendVoiceLog(data.ts, "STATE", data.reason === "asr_error" ? "error" : "info",
      "状态 -> " + voiceRuntimeState + (data.reason ? " (" + data.reason + ")" : ""));
  } else if (ev === "kws_hit") {
    updateVoicePulseLabel(data.keyword || "KWS");
    appendVoiceLog(data.ts, "KWS", "info",
      "唤醒词命中 [" + (data.keyword || "") + "] score=" + (data.score ?? 0).toFixed(3) + " (" + (data.engine || "") + ")");
  } else if (ev === "wake_ok") {
    voiceConnecting = false;
    voiceLiveSession.active = true;
    voiceLiveSession.pConnect = Number.isFinite(data.connect_ms) ? data.connect_ms : -1;
    voiceLiveSession.sConnect = Number.isFinite(data.secondary_connect_ms) ? data.secondary_connect_ms : -1;
    voiceLiveSession.pTtft = Number.isFinite(data.ttft_ms) ? data.ttft_ms : -1;
    voiceLiveSession.sTtft = -1;
    voiceLiveSession.pText = "";
    voiceLiveSession.sText = "";
    renderVoicePipeline(voiceRuntimeState, false);
    renderVoiceStageText();
    appendVoiceLog(data.ts, "KWS", "info",
      (data.manual ? "手动唤醒就绪" : "唤醒确认") + " (" + (data.backend || "") + ") connect=" +
      data.connect_ms + "ms" + (Number.isFinite(data.secondary_connect_ms) ? (" / B=" + data.secondary_connect_ms + "ms") : ""));
  } else if (ev === "wake_rejected") {
    appendVoiceLog(data.ts, "KWS", "warn", "云端校验拦截误触: " + (data.text || "超时无有效唤醒词"));
  } else if (ev === "asr_partial" || ev === "asr_final") {
    const isSec = data.role === "secondary";
    if (isSec) {
      voiceLiveSession.sText = data.text || "";
      voiceLiveSession.sPartial = ev === "asr_partial";
      if (Number.isFinite(data.ttft_ms) && data.ttft_ms >= 0) voiceLiveSession.sTtft = data.ttft_ms;
    } else {
      voiceLiveSession.pText = data.text || "";
      voiceLiveSession.pPartial = ev === "asr_partial";
      if (Number.isFinite(data.ttft_ms) && data.ttft_ms >= 0) voiceLiveSession.pTtft = data.ttft_ms;
    }
    renderVoiceStageText();
    if (ev === "asr_final") {
      appendVoiceLog(data.ts, "ASR", "info", "[" + (data.backend || "") + "] " + (data.text || ""));
    }
  } else if (ev === "asr_session") {
    voiceComparisons.unshift(data);
    if (voiceComparisons.length > 24) voiceComparisons.pop();
    renderVoiceComparisons();
  } else if (ev === "log") {
    appendVoiceLog(data.ts, data.tag || "SYS", data.level || "info", data.msg || "");
  }
}


const tofCanvas = $("tof-canvas"), tofForm = $("tof-form"), tofNotice = $("tof-notice");
const tofFields = [...tofForm.querySelectorAll("input[name],select[name]")];
const tofViewButtons = [...document.querySelectorAll("[data-tof-view]")];
const tofActions = [...document.querySelectorAll("[data-tof-action]")];
const tofStateNames = {
  ranging: "在线", initializing: "初始化中", power_saved: "硬件休眠",
  sleeping: "等待接入", debouncing: "确认接入", offline: "服务离线", unavailable: "服务离线"
};
const tofStatusNames = {
  0: "数据尚未更新", 1: "SPAD 信号过低", 2: "目标相位异常", 3: "标准差过大",
  4: "目标一致性失败", 5: "有效", 6: "尚未做距离折返校正", 7: "信号率一致性失败",
  8: "目标信号率过低", 9: "有效（大脉冲）", 10: "本帧有效，上帧无目标",
  11: "测量一致性失败", 12: "目标受锐化影响而模糊", 13: "目标数据不一致", 255: "无目标"
};
const tofDefaultAngle = -0.6, tofDefaultPitch = 0.64;
let tofState = { state: "unavailable" }, tofDirty = false;
let tofMode = "2d", tofAngle = tofDefaultAngle, tofPitch = tofDefaultPitch;
let tofRaf = 0, tofLastDraw = 0, tofLevels = [], tofProbe = -1, tofLocked = false, tofDrag = null;
let tofHit = () => -1;

function updateTofControls() {
  const unavailable = tofState.state === "unavailable";
  const blocked = unavailable || busy.tof || tofState.state === "initializing";
  $("tof-apply").disabled = blocked;
  $("tof-save").disabled = blocked || tofDirty;
  for (const button of tofActions) {
    const act = button.dataset.tofAction;
    button.disabled = blocked || (act === "sleep" && tofState.state !== "ranging") ||
      (act === "reset" && !tofState.online);
  }
}

function tofFpsLimit() {
  const freq = tofForm.elements.namedItem("freq_hz");
  freq.max = tofForm.elements.namedItem("resolution").value === "64" ? 15 : 60;
  if (Number(freq.value) > Number(freq.max)) freq.value = freq.max;
}

function tofZone(index) {
  tofProbe = index;
  const grid = tofState.grid, detected = tofState.valid && index >= 0 && index < grid * grid;
  const name = detected ? "(" + (Math.floor(index / grid) + 1) + ", " + (index % grid + 1) + ")" : "—";
  const code = detected ? tofState.status[index] : null;
  const mm = detected ? tofState.distance_mm[index] : -1;
  const distance = mm >= 0 ? mm + " mm" : "—";
  const badge = $("tof-zone-badge");
  badge.hidden = !detected;
  if (detected) setText(badge, (tofLocked ? "已锁定 " : "Zone ") + name + " · " + distance);
  setText($("tof-zone-index"), name);
  setText($("tof-zone-distance"), distance);
  setText($("tof-zone-status"), code === null ? "—" : code + " · " + (tofStatusNames[code] || "无效"));
  setText($("tof-zone-signal"), detected ? tofState.signal[index] : "—");
  setText($("tof-zone-sigma"), detected ? tofState.sigma_mm[index] : "—");
}

function scheduleTofDraw() {
  if (moduleName !== "tof" || document.hidden || tofRaf) return;
  tofRaf = requestAnimationFrame(drawTof);
}

function drawTof(timestamp) {
  tofRaf = 0;
  const max = Number($("tof-scale").value);
  const distances = tofState.valid ? tofState.distance_mm : [];
  let moving = false;
  if (tofMode === "3d") {
    const blend = 1 - Math.exp(-Math.min(50, timestamp - tofLastDraw || 16) / 40);
    if (tofLevels.length !== distances.length) tofLevels = distances.map(() => 0.04);
    distances.forEach((mm, i) => {
      const height = mm < 0 ? 0.04 : 0.04 + 3.15 * (1 - Math.min(mm / max, 1));
      const difference = height - tofLevels[i];
      if (Math.abs(difference) > 0.015) {
        tofLevels[i] += blend * difference;
        moving = true;
      } else {
        tofLevels[i] = height;
      }
    });
  }
  tofLastDraw = timestamp;
  tofHit = scenes.tof(tofCanvas, tofState, {
    mode: tofMode, max, numbers: $("tof-values").checked, selected: tofProbe,
    azimuth: tofAngle, pitch: tofPitch, levels: tofLevels
  });
  if (moving) scheduleTofDraw();
}

function renderTof(state) {
  if (moduleName !== "tof") return;
  if (tofState.grid !== state.grid || !state.valid) {
    tofLocked = false;
    tofProbe = -1;
    tofLevels = [];
  }
  tofState = state;
  const label = tofStateNames[state.state] || "等待状态";
  setHeaderStatus(label, state.state === "ranging", state.age_ms);
  const meters = state.valid;
  setText($("tof-grid-label"), (state.grid || 8) + " × " + (state.grid || 8) + " 区域");
  setText($("tof-min"), meters && state.min_mm >= 0 ? state.min_mm + " mm" : "—");
  setText($("tof-center"), meters && state.center_mm >= 0 ? state.center_mm + " mm" : "—");
  setText($("tof-valid"), meters ? state.valid_count + " / " + state.resolution : "—");
  setText($("tof-fps"), meters ? Number(state.actual_fps).toFixed(1) + " fps" : "—");
  setText($("tof-spi"), meters ? (state.spi_read_us / 1000).toFixed(2) + " ms" : "—");
  setText($("tof-counts"), state.reconnects === undefined ? "—" : [state.reconnects, state.disconnects, state.spi_errors].join(" / "));
  $("tof-plot-message").hidden = !!meters;
  setText($("tof-plot-message"), state.state === "ranging" ? "等待测距帧" : (state.error && state.error !== "-" ? "传感器通信异常" : label));
  if (!tofDirty && !busy.tof && state.resolution) {
    for (const field of tofFields) {
      if (field.type === "checkbox") field.checked = !!state[field.name];
      else field.value = state[field.name];
    }
    tofFpsLimit();
  }
  tofZone(tofProbe);
  updateTofControls();
  scheduleTofDraw();
}

for (const button of tofViewButtons) {
  button.addEventListener("click", () => {
    tofMode = button.dataset.tofView;
    tofCanvas.dataset.mode = tofMode;
    for (const option of tofViewButtons) option.setAttribute("aria-pressed", String(button === option));
    scheduleTofDraw();
  });
}

function tofPointer(event) {
  const rect = tofCanvas.getBoundingClientRect();
  return tofHit(event.clientX - rect.left, event.clientY - rect.top);
}
tofCanvas.addEventListener("pointerdown", event => {
  tofCanvas.setPointerCapture(event.pointerId);
  tofDrag = { x: event.clientX, y: event.clientY, angle: tofAngle, pitch: tofPitch, moved: false };
});
tofCanvas.addEventListener("pointermove", event => {
  if (tofDrag && tofMode === "3d") {
    const x = event.clientX - tofDrag.x, y = event.clientY - tofDrag.y;
    if (Math.hypot(x, y) > 4) tofDrag.moved = true;
    if (tofDrag.moved) {
      tofAngle = tofDrag.angle + x * 0.012;
      tofPitch = Math.max(0.25, Math.min(1.35, tofDrag.pitch + y * 0.008));
    }
  } else if (!tofLocked && !tofDrag) {
    tofZone(tofPointer(event));
  }
  scheduleTofDraw();
});
tofCanvas.addEventListener("pointerup", event => {
  if (tofDrag && !tofDrag.moved) {
    const zone = tofPointer(event);
    tofLocked = zone >= 0 && (!tofLocked || tofProbe !== zone);
    tofZone(zone);
  }
  tofDrag = null;
  scheduleTofDraw();
});
tofCanvas.addEventListener("pointercancel", () => { tofDrag = null; });
tofCanvas.addEventListener("pointerleave", () => {
  if (!tofLocked && !tofDrag) tofZone(-1);
  scheduleTofDraw();
});
tofCanvas.addEventListener("dblclick", () => {
  if (tofMode !== "3d") return;
  tofAngle = tofDefaultAngle;
  tofPitch = tofDefaultPitch;
  scheduleTofDraw();
});
tofCanvas.addEventListener("keydown", event => {
  if (!tofState.valid) return;
  const grid = tofState.grid;
  const steps = {ArrowLeft: -1, ArrowRight: 1, ArrowUp: -grid, ArrowDown: grid};
  if (!(event.key in steps) && event.key !== "Escape") return;
  event.preventDefault();
  tofLocked = event.key !== "Escape";
  tofZone(tofLocked ? Math.max(0, Math.min(grid * grid - 1, tofProbe < 0 ? 0 : tofProbe + steps[event.key])) : -1);
  scheduleTofDraw();
});
new ResizeObserver(scheduleTofDraw).observe(tofCanvas);

$("tof-scale").addEventListener("input", event => {
  setText($("tof-scale-label"), event.target.value + " mm");
  scheduleTofDraw();
});
$("tof-values").addEventListener("change", scheduleTofDraw);
tofForm.addEventListener("input", () => {
  tofDirty = true;
  tofFpsLimit();
  updateTofControls();
  notify(tofNotice, "参数待应用");
});
tofForm.addEventListener("submit", async event => {
  event.preventDefault();
  const values = Object.fromEntries(tofFields.map(field => [
    field.name, field.type === "checkbox" ? field.checked :
      field.name === "target_order" || field.name === "ranging_mode" ? field.value : Number(field.value)
  ]));
  // Lock the submitted fields until the response to keep edits made during a request from being lost.
  for (const field of tofFields) field.disabled = true;
  try {
    const result = await command("tof", "set", values, tofNotice, "参数已提交");
    if (result?.status) {
      tofDirty = false;
      renderTof(result.status);
    }
  } finally {
    for (const field of tofFields) field.disabled = false;
  }
});
$("tof-save").addEventListener("click", () => command("tof", "save", {}, tofNotice, "参数已保存"));
for (const button of tofActions) {
  button.addEventListener("click", async () => {
    const result = await command("tof", button.dataset.tofAction, {}, tofNotice, "指令已提交");
    if (result?.status) renderTof(result.status);
  });
}

function stopStream() {
  stopPlayer();
  camState = {};
  if (events) events.close();
  events = null;
  clearInterval(watchdog);
  watchdog = null;
  cancelAnimationFrame(padRaf);
  cancelAnimationFrame(imuRaf);
  cancelAnimationFrame(tofRaf);
  tofRaf = tofLastDraw = 0;
  tofDrag = null;
  padRaf = imuRaf = padLastTs = imuLastTs = 0;
  imuDisplayQ = null;
}

function startStream() {
  stopStream();
  if (document.hidden) return;
  lastPacket = performance.now();
  const module = moduleName;
  if (module === "voice") {
    voiceLogs.length = 0;
    voiceComparisons.length = 0;
    renderVoiceLogs();
    renderVoiceComparisons();
    refreshVoiceUI();
  }
  const render = module === "gamepad" ? renderGamepad
    : module === "cam" ? renderCam
    : module === "voice" ? renderVoice
    : module === "tof" ? renderTof
    : renderImu;
  const stream = new EventSource("/api/events?module=" + module);
  events = stream;
  stream.onmessage = event => {
    if (events !== stream) return;
    lastPacket = performance.now();
    render(JSON.parse(event.data));
  };
  stream.onerror = () => {
    if (events === stream) render({ online: false, state: "unavailable" });
  };
  watchdog = setInterval(() => {
    const limit = module === "gamepad" ? 350 : 1500;
    if (performance.now() - lastPacket > limit)
      render({ online: false, state: "unavailable" });
  }, 150);
  if (module === "gamepad") schedulePadDraw();
  else if (module === "imu") scheduleImuDraw();
  else if (module === "tof") scheduleTofDraw();
}

let liquidNav = null;
let liquidInitialized = false;

function choose(module, focus = false) {
  moduleName = module;
  for (const name of tabs) {
    const active = name === module;
    const tab = $("tab-" + name);
    tab.setAttribute("aria-selected", String(active));
    tab.tabIndex = active ? 0 : -1;
    $("page-" + name).hidden = !active;
    if (active && focus) tab.focus();
  }
  if (liquidNav) {
    liquidNav.setActive(tabs.indexOf(module), !liquidInitialized);
  }
  liquidInitialized = true;
  history.replaceState(null, "", "#" + module);
  startStream();
}

for (const tab of document.querySelectorAll("[data-tab]")) {
  tab.addEventListener("click", () => choose(tab.dataset.tab));
  tab.addEventListener("keydown", event => {
    if (!["ArrowLeft", "ArrowRight", "Home", "End"].includes(event.key)) return;
    event.preventDefault();
    const index = tabs.indexOf(moduleName) + (event.key === "ArrowLeft" ? -1 : 1);
    choose(event.key === "Home" ? "gamepad" : event.key === "End" ? tabs[tabs.length - 1] : tabs[(index + tabs.length) % tabs.length], true);
  });
}

document.addEventListener("visibilitychange", startStream);
window.addEventListener("pagehide", stopStream);
window.addEventListener("pageshow", event => { if (event.persisted) startStream(); });
window.addEventListener("hashchange", () => {
  const next = hashTab();
  if (next !== moduleName) choose(next);
});

dom.rumbleLeft.addEventListener("input", () => setText(dom.rumbleLeftOut, dom.rumbleLeft.value + "%"));
dom.rumbleRight.addEventListener("input", () => setText(dom.rumbleRightOut, dom.rumbleRight.value + "%"));

$("rumble-form").addEventListener("submit", event => {
  event.preventDefault();
  command("gamepad", "rumble", {
    left: Number(dom.rumbleLeft.value),
    right: Number(dom.rumbleRight.value),
    duration: Number(dom.rumbleDuration.value)
  }, dom.padNotice, "已发送");
});

$("rumble-stop").addEventListener("click", () =>
  command("gamepad", "rumble", { left: 0, right: 0, duration: 0 }, dom.padNotice, "已停止"));

function addOptions(select, values, suffix) {
  for (const value of values) select.add(new Option(value + suffix, value));
}
addOptions(dom.imuBaud, [1000000, 2000000, 3000000, 6000000], "");
addOptions(dom.imuRate, [10, 25, 50, 100, 200, 250, 500, 1000], " Hz");

$("config-form").addEventListener("change", () => { configDirty = true; });
$("config-form").addEventListener("submit", async event => {
  event.preventDefault();
  const mask = dom.maskInputs.reduce((acc, item) => item.checked ? (acc | Number(item.dataset.mask)) : acc, 0);
  if (!mask) {
    notify(dom.configNotice, "至少选择一组数据", true);
    return;
  }
  const result = await command("imu", "set", {
    mask,
    baud: Number(dom.imuBaud.value),
    rate: Number(dom.imuRate.value)
  }, dom.configNotice, "已应用");
  if (result?.status) updateConfig(result.status, true);
});

document.querySelector('[data-imu="firmware"]').addEventListener("click", async () => {
  const result = await command("imu", "firmware", {}, dom.flashNotice, "已读取运行固件");
  setFirmwareInfo(result);
});
dom.flashFile.addEventListener("click", () => { dom.flashFile.value = ""; });
dom.flashFile.addEventListener("change", () => setFlashFile(dom.flashFile.files[0]));
dom.flashDrop.addEventListener("dragover", event => {
  event.preventDefault();
  dom.flashDrop.classList.add("dragging");
});
dom.flashDrop.addEventListener("dragleave", event => {
  if (!dom.flashDrop.contains(event.relatedTarget))
    dom.flashDrop.classList.remove("dragging");
});
dom.flashDrop.addEventListener("drop", event => {
  event.preventDefault();
  dom.flashDrop.classList.remove("dragging");
  const file = event.dataTransfer?.files?.[0];
  if (file) setFlashFile(file);
});
$("flash-form").addEventListener("submit", async event => {
  event.preventDefault();
  const file = selectedFlashFile || dom.flashFile.files[0];
  if (!file) return notify(dom.flashNotice, "请先选择 .imu 升级包", true);
  if (!validFlashFile(file)) return notify(dom.flashNotice, "升级包大小无效", true);
  setFirmwareInfo(null);
  await command("imu", "flash", file, dom.flashNotice, "升级请求已受理");
});

document.querySelector('[data-imu="scan"]').addEventListener("click", async () => {
  const result = await command("imu", "scan", {}, dom.configNotice, "扫描完成");
  if (result?.status) updateConfig(result.status, true);
});

document.querySelector('[data-imu="debug"]').addEventListener("click", async () => {
  const result = await command("imu", "debug", {}, dom.configNotice, "诊断已刷新");
  if (result) {
    dom.imuDebug.hidden = false;
    setText(dom.imuDebug, Object.entries(result.diagnostic).map(([k, v]) => k + " = " + v).join("\n"));
  }
});

document.querySelector('[data-imu="params"]').addEventListener("click", async () => {
  const result = await command("imu", "params", {}, dom.calNotice, "参数已读取");
  if (result) {
    dom.calParams.hidden = false;
    const row = group => group.map(v => format(v, 6)).join("  ");
    setText(dom.calParams, [
      "Flags  0x" + result.flags.toString(16),
      "Gyro   " + row(result.gyro_bias_dps),
      "Accel  " + row(result.accel_bias_g),
      "Matrix " + row(result.matrix.slice(0, 3)),
      "       " + row(result.matrix.slice(3, 6)),
      "       " + row(result.matrix.slice(6))
    ].join("\n"));
  }
});

for (const btn of dom.calButtons) {
  btn.addEventListener("click", () =>
    command("imu", "cal", { action: btn.dataset.cal }, dom.calNotice, "已发送"));
}

const saveDialog = $("save-dialog");
document.querySelector('[data-imu="save"]').addEventListener("click", () => {
  saveDialog.returnValue = "";
  saveDialog.showModal();
});
saveDialog.addEventListener("close", () => {
  if (saveDialog.returnValue === "save")
    command("imu", "save", { confirm: true }, dom.configNotice, "已保存");
});

// Cache canvas dimensions on resize so rAF never triggers layout reflow
new ResizeObserver(entries => {
  const rect = entries[0]?.contentRect;
  if (rect && rect.width && rect.height) {
    padSize.w = rect.width;
    padSize.h = rect.height;
    schedulePadDraw();
  }
}).observe(dom.padCanvas);

new ResizeObserver(entries => {
  const rect = entries[0]?.contentRect;
  if (rect && rect.width && rect.height) {
    imuSize.w = rect.width;
    imuSize.h = rect.height;
    scheduleImuDraw();
  }
}).observe(dom.imuCanvas);

// Voice module controls & live UI linkage
for (const btn of document.querySelectorAll("[data-vmode]")) {
  btn.addEventListener("click", () => {
    const compare = btn.dataset.vmode === "compare";
    if (compare) {
      const nextSec = pickValidSecondary(voiceDraft.asr_primary, voiceDraft.asr_secondary || voiceLastSecondary);
      if (!nextSec) {
        notify($("voice-notice"), "当前主引擎下暂无可用对比引擎", true);
        return;
      }
      voiceDraft.asr_secondary = nextSec;
      voiceLastSecondary = nextSec;
    } else {
      if (voiceDraft.asr_secondary) voiceLastSecondary = voiceDraft.asr_secondary;
      voiceDraft.asr_secondary = "";
    }
    notify($("voice-notice"), "");
    refreshVoiceUI();
  });
}

for (const btn of document.querySelectorAll("[data-preset]")) {
  btn.addEventListener("click", () => {
    const preset = VOICE_PRESETS[btn.dataset.preset];
    if (!preset) return;
    const next = { ...voiceDraft, ...preset.patch };
    if (!getAsrCap(next.asr_primary).available) {
      notify($("voice-notice"), "该方案所需主引擎在板端未就绪", true);
      return;
    }
    if (next.asr_secondary && secondaryDisableReason(next.asr_primary, next.asr_secondary)) {
      next.asr_secondary = pickValidSecondary(next.asr_primary, "");
    }
    voiceDraft = next;
    if (voiceDraft.asr_secondary) voiceLastSecondary = voiceDraft.asr_secondary;
    refreshVoiceUI();
    notify($("voice-notice"), "已预填「" + preset.name + "」，点击「应用参数」下发生效");
  });
}

$("voice-asr-primary").addEventListener("change", () => {
  voiceDraft.asr_primary = $("voice-asr-primary").value;
  if (!getAsrCap(voiceDraft.asr_primary).supports_verify) {
    voiceDraft.verify = false;
  }
  refreshVoiceUI();
});

$("voice-asr-secondary").addEventListener("change", () => {
  voiceDraft.asr_secondary = $("voice-asr-secondary").value;
  if (voiceDraft.asr_secondary) voiceLastSecondary = voiceDraft.asr_secondary;
  refreshVoiceUI();
});

$("voice-kws-engine").addEventListener("change", () => {
  const prevFamily = getKwsCap(voiceDraft.kws_engine).family;
  const nextId = $("voice-kws-engine").value;
  const nextMeta = KWS_META.find(m => m.id === nextId) || KWS_META[0];
  voiceDraft.kws_engine = nextId;
  if (nextMeta.family !== prevFamily) {
    voiceDraft.thresh = nextMeta.recThresh;
    notify($("voice-notice"), "已切换至 " + nextId + "，阈值已自动适配推荐值 " + nextMeta.recThresh.toFixed(2));
  }
  refreshVoiceUI();
});

$("voice-verify").addEventListener("change", () => {
  voiceDraft.verify = $("voice-verify").checked;
  refreshVoiceUI();
});

$("voice-thresh-rec").addEventListener("click", () => {
  const meta = KWS_META.find(m => m.id === voiceDraft.kws_engine) || KWS_META[0];
  voiceDraft.thresh = meta.recThresh;
  refreshVoiceUI();
});

$("voice-thresh").addEventListener("input", () => {
  voiceDraft.thresh = Number($("voice-thresh").value);
  refreshVoiceUI();
});

$("voice-boost").addEventListener("input", () => {
  voiceDraft.boost = Number($("voice-boost").value);
  refreshVoiceUI();
});

$("voice-cons").addEventListener("input", () => {
  voiceDraft.cons = Math.max(1, Math.min(20, Number($("voice-cons").value) || 3));
  refreshVoiceUI();
});

$("voice-cooldown").addEventListener("input", () => {
  voiceDraft.cooldown_ms = Math.max(100, Math.min(10000, Number($("voice-cooldown").value) || 1200));
  refreshVoiceUI();
});

$("voice-kws-threads").addEventListener("change", () => {
  voiceDraft.threads = Number($("voice-kws-threads").value) || 1;
  refreshVoiceUI();
});

$("voice-asr-threads").addEventListener("change", () => {
  voiceDraft.asr_threads = Number($("voice-asr-threads").value) || 2;
  refreshVoiceUI();
});

$("voice-agc").addEventListener("change", () => {
  voiceDraft.agc = $("voice-agc").checked;
  refreshVoiceUI();
});

$("voice-ding").addEventListener("change", () => {
  voiceDraft.ding = $("voice-ding").checked;
  refreshVoiceUI();
});

$("voice-gain").addEventListener("input", () => {
  voiceDraft.gain = Number($("voice-gain").value) || 16;
  refreshVoiceUI();
});

$("voice-preroll").addEventListener("input", () => {
  voiceDraft.preroll = Math.max(0, Math.min(3800, Number($("voice-preroll").value) || 0));
  refreshVoiceUI();
});

$("voice-hot").addEventListener("input", () => {
  voiceDraft.hot = Math.max(500, Math.min(30000, Number($("voice-hot").value) || 6000));
  refreshVoiceUI();
});

$("voice-revert").addEventListener("click", () => {
  if (!voiceServerCfg) return;
  voiceDraft = { ...voiceServerCfg };
  refreshVoiceUI();
  notify($("voice-notice"), "已还原为板端当前运行配置");
});

$("voice-form").addEventListener("submit", async event => {
  event.preventDefault();
  const pCap = getAsrCap(voiceDraft.asr_primary);
  const payload = {
    kws_engine: voiceDraft.kws_engine,
    thresh: Number(voiceDraft.thresh),
    boost: Number(voiceDraft.boost),
    cons: Number(voiceDraft.cons),
    cooldown_ms: Number(voiceDraft.cooldown_ms),
    threads: Number(voiceDraft.threads),
    asr_primary: voiceDraft.asr_primary,
    asr_secondary: voiceDraft.asr_secondary || "",
    asr_threads: Number(voiceDraft.asr_threads),
    agc: Boolean(voiceDraft.agc),
    gain: Number(voiceDraft.gain),
    verify: Boolean(voiceDraft.verify && pCap.supports_verify),
    ding: Boolean(voiceDraft.ding),
    preroll: Number(voiceDraft.preroll),
    hot: Number(voiceDraft.hot)
  };
  const result = await command("voice", "set", payload, $("voice-notice"), "参数已应用");
  if (result) {
    if (result.capabilities) applyCapabilities(result.capabilities);
    applySlotLoad(result);
    if (result.config) syncVoiceServerConfig(result.config, true);
    if (isVoicePreloading()) {
      notify($("voice-notice"), "配置已应用，正在后台预加载本地模型（完成后自动就绪）");
    }
  }
});

$("voice-save").addEventListener("click", async () => {
  if (voiceConfigDiffs().length > 0) {
    notify($("voice-notice"), "请先点击「应用参数」生效，再保存为默认配置", true);
    return;
  }
  await command("voice", "save", {}, $("voice-notice"), "已保存为默认配置 (friday.conf)");
});

for (const btn of document.querySelectorAll("[data-voice-act]")) {
  btn.addEventListener("click", async () => {
    const act = btn.dataset.voiceAct;
    const msg = act === "wake" ? "已触发手动唤醒" : act === "stop" ? "已停止本次识别" : "状态已刷新";
    await command("voice", act, {}, $("voice-notice"), msg);
    renderVoicePipeline(voiceRuntimeState, voiceConnecting);
  });
}

for (const tab of document.querySelectorAll("[data-vview]")) {
  tab.addEventListener("click", () => setVoiceInspectorView(tab.dataset.vview));
}

for (const chip of document.querySelectorAll("[data-log-filter]")) {
  chip.addEventListener("click", () => {
    voiceLogFilter = chip.dataset.logFilter;
    for (const c of document.querySelectorAll("[data-log-filter]")) {
      c.classList.toggle("active", c === chip);
    }
    renderVoiceLogs();
  });
}

$("voice-log-clear").addEventListener("click", async () => {
  voiceLogs.length = 0;
  renderVoiceLogs();
  await command("voice", "clear", {}, $("voice-notice"), "日志已清空");
});

$("voice-cmp-clear").addEventListener("click", async () => {
  voiceComparisons.length = 0;
  renderVoiceComparisons();
  await command("voice", "clear_sessions", {}, $("voice-notice"), "对比记录已清空");
});

/* ==========================================================================
   Apple Liquid Glass Subsystem:
   1) WebGL2 Segmented Capsule (1.12 / 1.00 / 0.88 RGB Chromatic Dispersion)
   2) Light / Dark System Theme Manager (syncs Canvas, WebGL2 & meta theme)
   3) Precision Range Slider Fill Synchronization
   ========================================================================== */

function createLiquidGlassNav() {
  const nav = $("liquid-nav");
  const track = $("liquid-nav-track");
  const canvas = $("liquid-nav-canvas");
  if (!nav || !track || !canvas) return null;

  const LABELS = ["手柄", "IMU", "摄像头", "语音", "ToF"];
  const SEG_XS = [0.1, 0.3, 0.5, 0.7, 0.9];
  const SANS_FONT = '-apple-system, BlinkMacSystemFont, "SF Pro Display", "SF Pro Text", "PingFang SC", "Hiragino Sans GB", "Microsoft YaHei", sans-serif';

  const clamp = (v, lo, hi) => Math.max(lo, Math.min(hi, v));
  const lerp = (a, b, t) => a + (b - a) * t;
  const dampFactor = (k, dt) => 1 - Math.exp(-k * Math.min(dt, 0.05));
  const isDarkTheme = () => document.documentElement.dataset.theme === "dark";
  const reducedMotion = () => window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;

  function drawRoundedRect(ctx, x, y, w, h, r) {
    const rad = Math.min(r, w * 0.5, h * 0.5);
    ctx.beginPath();
    ctx.moveTo(x + rad, y);
    ctx.arcTo(x + w, y, x + w, y + h, rad);
    ctx.arcTo(x + w, y + h, x, y + h, rad);
    ctx.arcTo(x, y + h, x, y, rad);
    ctx.arcTo(x, y, x + w, y, rad);
    ctx.closePath();
  }

  let activeIdx = Math.max(0, tabs.indexOf(hashTab()));
  let curX = SEG_XS[activeIdx];
  let targetX = SEG_XS[activeIdx];
  let curVel = 0;

  let pointerDown = false;
  let dragging = false;
  let suppressClick = false;
  let downClientX = 0;
  let manualX = curX;

  let width = 2, height = 2, dpr = 1;
  let trackX = 0, trackY = 0, trackW = 2, trackH = 2, trackCx = 1, trackCy = 1;
  let rafId = 0;
  let lastMs = 0;
  let fallback = reducedMotion();

  let gl = null;
  let program = null;
  let vao = null;
  let bgTex = null;
  let uTex, uRes, uTrackCenter, uTrackHalf, uCenter, uHalfSize, uVel, uScale, uDark;

  const FULLSCREEN_VS = `#version 300 es
    const vec2 POS[3] = vec2[3](
      vec2(-1.0, -1.0),
      vec2( 3.0, -1.0),
      vec2(-1.0,  3.0)
    );
    out vec2 v_uv;
    void main() {
      vec2 p = POS[gl_VertexID];
      v_uv = p * 0.5 + 0.5;
      gl_Position = vec4(p, 0.0, 1.0);
    }
  `;

  const LIQUID_FS = `#version 300 es
    precision highp float;
    in vec2 v_uv;
    out vec4 outColor;

    uniform sampler2D u_tex;
    uniform vec2 u_res;
    uniform vec2 u_trackCenter;
    uniform vec2 u_trackHalf;
    uniform vec2 u_center;
    uniform vec2 u_halfSize;
    uniform float u_vel;
    uniform float u_scale;
    uniform float u_dark;

    float sdRoundedBox(vec2 p, vec2 b, float r) {
      vec2 q = abs(p) - b + vec2(r);
      return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
    }

    vec2 gradCapsule(vec2 p, float halfLen) {
      vec2 q = p;
      q.x -= clamp(q.x, -halfLen, halfLen);
      float len = length(q);
      return len > 1e-4 ? (q / len) : vec2(0.0, 1.0);
    }

    // Soft diffused sky-blue radial aura behind active lens position
    vec3 sampleWithAura(vec2 uv) {
      vec3 base = texture(u_tex, uv).rgb;
      vec2 px = uv * u_res;
      vec2 rel = (px - u_center) / vec2(u_halfSize.x * 1.9, u_halfSize.y * 2.5);
      float aura = exp(-dot(rel, rel) * 1.15);
      vec3 skyTint = mix(vec3(0.376, 0.647, 0.980), vec3(0.220, 0.741, 0.973), 0.55);
      float lum = dot(base, vec3(0.299, 0.587, 0.114));
      if (u_dark < 0.5) {
        return mix(base, mix(base, skyTint, 0.24), aura * smoothstep(0.18, 0.88, lum));
      } else {
        float darkSurface = 1.0 - smoothstep(0.32, 0.82, lum);
        return base + skyTint * (aura * 0.14 * darkSurface);
      }
    }

    void main() {
      vec2 px = v_uv * u_res;
      float aa = max(1.0, 1.15 * u_scale);

      // Outer floating dock pill SDF & ambient drop shadow
      vec2 pt = px - u_trackCenter;
      float dTrack = sdRoundedBox(pt, u_trackHalf, u_trackHalf.y);
      float trackMask = 1.0 - smoothstep(-aa, aa, dTrack);

      vec2 dockShift = vec2(0.0, -5.0 * u_scale);
      float dDockSh = sdRoundedBox(pt - dockShift, u_trackHalf * vec2(0.99, 0.96), u_trackHalf.y * 0.96);
      float dockShAlpha = (1.0 - smoothstep(-2.0 * u_scale, 18.0 * u_scale, dDockSh)) * mix(0.16, 0.48, u_dark);
      vec3 dockShCol = mix(vec3(0.06, 0.10, 0.18), vec3(0.0, 0.0, 0.0), u_dark);

      // Moving liquid glass capsule SDF
      vec2 p = px - u_center;
      float r = min(u_halfSize.x, u_halfSize.y);
      float halfLen = max(0.0, u_halfSize.x - r);
      float d = sdRoundedBox(p, u_halfSize, r);
      float inside = 1.0 - smoothstep(-aa, aa, d);

      // Early exit for transparent exterior pixels
      if (trackMask <= 0.001 && inside <= 0.001) {
        if (dockShAlpha <= 0.002) {
          outColor = vec4(0.0);
          return;
        }
        outColor = vec4(dockShCol, dockShAlpha);
        return;
      }

      vec3 bg = sampleWithAura(v_uv);

      // Soft diffused floating lens shadow cast inside the track
      float speedAmt = clamp(abs(u_vel), 0.0, 1.0);
      vec2 shadowShift = vec2(2.0, -10.0 - speedAmt * 4.5) * u_scale;
      float dShadow = sdRoundedBox(p - shadowShift, u_halfSize * vec2(0.97, 0.94), r * 0.94);
      float softShadow = 1.0 - smoothstep(-6.0 * u_scale, (28.0 + speedAmt * 10.0) * u_scale, dShadow);
      float contactShadow = 1.0 - smoothstep(-2.0 * u_scale, 9.0 * u_scale, dShadow + 3.0 * u_scale);

      vec3 shadowTint = mix(vec3(0.76, 0.85, 0.95), vec3(0.45, 0.50, 0.62), u_dark);
      vec3 shadowedBg = mix(bg, bg * shadowTint, softShadow * 0.34 + contactShadow * 0.14);

      vec3 surfaceCol = shadowedBg;
      if (inside > 0.001) {
        vec2 grad = gradCapsule(p, halfLen);
        float bezelW = r * 0.56;
        float edgeT = clamp(1.0 + d / bezelW, 0.0, 1.0);

        // True optical convex rim refraction (full horizontal dome dispersion, gentle vertical pull so centered text stays crystal-clear)
        float rimProfile = pow(edgeT, 2.55);
        vec2 rimDir = vec2(grad.x, grad.y * (0.20 + 0.18 * speedAmt));
        vec2 rimRefract = -rimDir * rimProfile * (20.0 * u_scale) / u_res;
        vec2 coreMag = -p * 0.048 / u_res;
        vec2 baseDisp = rimRefract + coreMag;

        // Exact RGB chromatic dispersion: 1.12 / 1.00 / 0.88
        vec2 uvR = clamp(v_uv + baseDisp * 1.12, 0.001, 0.999);
        vec2 uvG = clamp(v_uv + baseDisp * 1.00, 0.001, 0.999);
        vec2 uvB = clamp(v_uv + baseDisp * 0.88, 0.001, 0.999);

        vec3 refracted;
        refracted.r = sampleWithAura(uvR).r;
        refracted.g = sampleWithAura(uvG).g;
        refracted.b = sampleWithAura(uvB).b;

        vec2 normP = p / max(u_halfSize, vec2(1.0));
        float topSheen = smoothstep(0.85, -0.55, normP.x * 0.35 - normP.y * 0.95) * (1.0 - edgeT * 0.45);
        float rimBand = pow(edgeT, 2.8);
        vec2 dirA = normalize(vec2(-0.60, 0.80));
        vec2 dirB = normalize(vec2( 0.60, -0.80));
        float fresnelA = pow(max(0.0, dot(grad, dirA)), 1.45) * rimBand;
        float fresnelB = pow(max(0.0, dot(grad, dirB)), 1.75) * rimBand;

        vec3 glass;
        if (u_dark < 0.5) {
          glass = mix(refracted, refracted * vec3(0.96, 0.99, 1.03) + vec3(0.015, 0.042, 0.072), 0.25);
          glass = mix(glass, vec3(1.0), topSheen * 0.20);
          glass = mix(glass, vec3(0.99, 0.995, 1.0), clamp(fresnelA * 0.94, 0.0, 1.0));
          glass += vec3(0.220, 0.741, 0.973) * fresnelB * 0.56;
          float strokeBand = smoothstep(0.88, 0.99, edgeT);
          float lightBias = clamp(dot(grad, dirA) * 0.5 + 0.5, 0.0, 1.0);
          vec3 contourCol = mix(vec3(0.58, 0.74, 0.92), vec3(1.0), lightBias);
          glass = mix(glass, contourCol, strokeBand * 0.60);
        } else {
          glass = mix(refracted, refracted * vec3(0.96, 1.01, 1.08) + vec3(0.06, 0.085, 0.13), 0.30);
          glass = mix(glass, vec3(0.90, 0.96, 1.0), topSheen * 0.13);
          glass = mix(glass, vec3(0.96, 0.985, 1.0), clamp(fresnelA * 0.78, 0.0, 1.0));
          glass += vec3(0.220, 0.741, 0.973) * fresnelB * 0.48;
          float strokeBand = smoothstep(0.88, 0.99, edgeT);
          float lightBias = clamp(dot(grad, dirA) * 0.5 + 0.5, 0.0, 1.0);
          vec3 contourCol = mix(vec3(0.26, 0.40, 0.58), vec3(0.88, 0.94, 1.0), lightBias);
          glass = mix(glass, contourCol, strokeBand * 0.54);
        }

        surfaceCol = mix(shadowedBg, clamp(glass, 0.0, 1.0), inside);
      }

      float solidMask = max(trackMask, inside);
      float finalAlpha = solidMask + dockShAlpha * (1.0 - solidMask);
      vec3 finalCol = finalAlpha > 1e-4
        ? (surfaceCol * solidMask + dockShCol * dockShAlpha * (1.0 - solidMask)) / finalAlpha
        : vec3(0.0);

      outColor = vec4(clamp(finalCol, 0.0, 1.0), clamp(finalAlpha, 0.0, 1.0));
    }
  `;

  function createShader(ctxGl, type, src) {
    const s = ctxGl.createShader(type);
    ctxGl.shaderSource(s, src);
    ctxGl.compileShader(s);
    if (!ctxGl.getShaderParameter(s, ctxGl.COMPILE_STATUS)) {
      ctxGl.deleteShader(s);
      return null;
    }
    return s;
  }

  function createProgram(ctxGl, vsSrc, fsSrc) {
    const vs = createShader(ctxGl, ctxGl.VERTEX_SHADER, vsSrc);
    const fs = createShader(ctxGl, ctxGl.FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) return null;
    const p = ctxGl.createProgram();
    ctxGl.attachShader(p, vs);
    ctxGl.attachShader(p, fs);
    ctxGl.linkProgram(p);
    if (!ctxGl.getProgramParameter(p, ctxGl.LINK_STATUS)) {
      ctxGl.deleteProgram(p);
      return null;
    }
    return p;
  }

  function uploadStaticTexture(ctxGl, sourceCanvas, oldTex) {
    if (oldTex) ctxGl.deleteTexture(oldTex);
    const tex = ctxGl.createTexture();
    ctxGl.bindTexture(ctxGl.TEXTURE_2D, tex);
    ctxGl.pixelStorei(ctxGl.UNPACK_FLIP_Y_WEBGL, true);
    ctxGl.texParameteri(ctxGl.TEXTURE_2D, ctxGl.TEXTURE_WRAP_S, ctxGl.CLAMP_TO_EDGE);
    ctxGl.texParameteri(ctxGl.TEXTURE_2D, ctxGl.TEXTURE_WRAP_T, ctxGl.CLAMP_TO_EDGE);
    ctxGl.texParameteri(ctxGl.TEXTURE_2D, ctxGl.TEXTURE_MIN_FILTER, ctxGl.LINEAR);
    ctxGl.texParameteri(ctxGl.TEXTURE_2D, ctxGl.TEXTURE_MAG_FILTER, ctxGl.LINEAR);
    ctxGl.texImage2D(ctxGl.TEXTURE_2D, 0, ctxGl.RGBA, ctxGl.RGBA, ctxGl.UNSIGNED_BYTE, sourceCanvas);
    return tex;
  }

  function enableFallback() {
    fallback = true;
    nav.classList.remove("webgl-ready");
    nav.classList.add("fallback-mode");
    nav.style.setProperty("--active-idx", String(activeIdx));
    if (rafId) {
      cancelAnimationFrame(rafId);
      rafId = 0;
    }
  }

  function buildBackdrop() {
    const off = document.createElement("canvas");
    off.width = width;
    off.height = height;
    const ctx = off.getContext("2d");
    const dark = isDarkTheme();

    // Base fill matches track surround so convex rim UV refraction never samples dark fringes
    ctx.fillStyle = dark ? "#181b22" : "#ffffff";
    ctx.fillRect(0, 0, width, height);

    const sc = trackH / 86.0;
    const r = trackH * 0.5;
    drawRoundedRect(ctx, trackX, trackY, trackW, trackH, r);
    ctx.fillStyle = dark ? "rgba(255, 255, 255, 0.042)" : "rgba(15, 23, 42, 0.036)";
    ctx.fill();
    ctx.lineWidth = Math.max(1, 1.3 * sc);
    ctx.strokeStyle = dark ? "rgba(255, 255, 255, 0.13)" : "rgba(15, 23, 42, 0.085)";
    ctx.stroke();

    const fontSz = Math.round(trackH * 0.30);
    ctx.font = `600 ${fontSz}px ${SANS_FONT}`;
    ctx.fillStyle = dark ? "#f5f5f7" : "#0b0c10";
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    const textY = trackCy + 0.4 * sc;
    for (let i = 0; i < LABELS.length; i++) {
      const lx = trackX + SEG_XS[i] * trackW;
      ctx.fillText(LABELS[i], lx, textY);
    }

    return off;
  }

  function renderOnce() {
    if (fallback || !gl || !program || !bgTex) return;
    const sc = trackH / 86.0;
    const absV = clamp(Math.abs(curVel), 0, 1.0);
    const segW = trackW / LABELS.length;
    const halfW = segW * 0.475 * (1.0 + 0.20 * absV);
    const halfH = trackH * 0.455 * (1.0 - 0.05 * absV);
    const lensX = trackX + curX * trackW;
    const lensY = height - trackCy;

    gl.viewport(0, 0, width, height);
    gl.clearColor(0, 0, 0, 0);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.useProgram(program);
    gl.bindVertexArray(vao);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, bgTex);
    gl.uniform1i(uTex, 0);
    gl.uniform2f(uRes, width, height);
    gl.uniform2f(uTrackCenter, trackCx, height - trackCy);
    gl.uniform2f(uTrackHalf, trackW * 0.5, trackH * 0.5);
    gl.uniform2f(uCenter, lensX, lensY);
    gl.uniform2f(uHalfSize, halfW, halfH);
    gl.uniform1f(uVel, curVel);
    gl.uniform1f(uScale, sc);
    gl.uniform1f(uDark, isDarkTheme() ? 1.0 : 0.0);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
  }

  function step(now) {
    rafId = 0;
    if (fallback || !gl) return;
    const dt = lastMs ? Math.min(0.05, Math.max(0.001, (now - lastMs) * 0.001)) : 1 / 60;
    lastMs = now;

    const goal = dragging ? manualX : targetX;
    const prev = curX;
    const k = dragging ? 22.0 : 14.5;
    curX = lerp(curX, goal, dampFactor(k, dt));
    const instVel = clamp(((curX - prev) / Math.max(dt, 0.004)) * 0.65, -1.0, 1.0);
    curVel = lerp(curVel, instVel, dampFactor(16.0, dt));

    const settled = !dragging && Math.abs(curX - targetX) < 0.0005 && Math.abs(curVel) < 0.002;
    if (settled) {
      curX = targetX;
      curVel = 0;
      lastMs = 0;
      renderOnce();
      return;
    }

    renderOnce();
    rafId = requestAnimationFrame(step);
  }

  function wake() {
    if (fallback || !gl) return;
    if (!rafId) {
      lastMs = 0;
      rafId = requestAnimationFrame(step);
    }
  }

  function resize() {
    const navRect = nav.getBoundingClientRect();
    const trkRect = track.getBoundingClientRect();
    if (navRect.width < 2 || navRect.height < 2 || trkRect.width < 2 || trkRect.height < 2) return;
    dpr = Math.min(window.devicePixelRatio || 1, 2);
    width = Math.max(2, Math.round(navRect.width * dpr));
    height = Math.max(2, Math.round(navRect.height * dpr));
    trackX = (trkRect.left - navRect.left) * dpr;
    trackY = (trkRect.top - navRect.top) * dpr;
    trackW = trkRect.width * dpr;
    trackH = trkRect.height * dpr;
    trackCx = trackX + trackW * 0.5;
    trackCy = trackY + trackH * 0.5;

    if (!fallback && gl) {
      canvas.width = width;
      canvas.height = height;
      bgTex = uploadStaticTexture(gl, buildBackdrop(), bgTex);
      renderOnce();
    }
  }

  function clientToNorm(clientX) {
    const r = track.getBoundingClientRect();
    if (r.width <= 0) return SEG_XS[activeIdx];
    return clamp((clientX - r.left) / r.width, SEG_XS[0], SEG_XS[SEG_XS.length - 1]);
  }

  function nearestIndex(normX) {
    let best = 0, bestD = 9;
    for (let i = 0; i < SEG_XS.length; i++) {
      const d = Math.abs(normX - SEG_XS[i]);
      if (d < bestD) { bestD = d; best = i; }
    }
    return best;
  }

  if (!fallback) {
    try {
      gl = canvas.getContext("webgl2", {
        alpha: true,
        antialias: true,
        premultipliedAlpha: false,
        powerPreference: "low-power"
      });
    } catch (_) {
      gl = null;
    }

    if (gl) {
      program = createProgram(gl, FULLSCREEN_VS, LIQUID_FS);
      if (program) {
        uTex = gl.getUniformLocation(program, "u_tex");
        uRes = gl.getUniformLocation(program, "u_res");
        uTrackCenter = gl.getUniformLocation(program, "u_trackCenter");
        uTrackHalf = gl.getUniformLocation(program, "u_trackHalf");
        uCenter = gl.getUniformLocation(program, "u_center");
        uHalfSize = gl.getUniformLocation(program, "u_halfSize");
        uVel = gl.getUniformLocation(program, "u_vel");
        uScale = gl.getUniformLocation(program, "u_scale");
        uDark = gl.getUniformLocation(program, "u_dark");
        vao = gl.createVertexArray();
        nav.classList.add("webgl-ready");
        canvas.addEventListener("webglcontextlost", e => {
          e.preventDefault();
          enableFallback();
        });
      } else {
        enableFallback();
      }
    } else {
      enableFallback();
    }
  } else {
    enableFallback();
  }

  // Interactive scrubbing / dragging across segments (mouse + touch)
  track.addEventListener("pointerdown", e => {
    if (e.button !== undefined && e.button !== 0) return;
    pointerDown = true;
    dragging = false;
    suppressClick = false;
    downClientX = e.clientX;
    manualX = clientToNorm(e.clientX);
  });

  track.addEventListener("pointermove", e => {
    if (!pointerDown) return;
    if (!dragging && Math.abs(e.clientX - downClientX) > 7) {
      dragging = true;
      suppressClick = true;
      nav.classList.add("dragging");
      try { track.setPointerCapture(e.pointerId); } catch (_) {}
    }
    if (dragging) {
      manualX = clientToNorm(e.clientX);
      if (fallback) {
        const idx = nearestIndex(manualX);
        nav.style.setProperty("--active-idx", String(idx));
      } else {
        wake();
      }
    }
  });

  const finishDrag = e => {
    if (!pointerDown) return;
    const wasDragging = dragging;
    pointerDown = false;
    dragging = false;
    nav.classList.remove("dragging");
    if (wasDragging) {
      const idx = nearestIndex(clientToNorm(e.clientX));
      activeIdx = idx;
      targetX = SEG_XS[idx];
      nav.style.setProperty("--active-idx", String(idx));
      if (tabs[idx] !== moduleName) choose(tabs[idx]);
      wake();
      setTimeout(() => { suppressClick = false; }, 60);
    }
  };

  track.addEventListener("pointerup", finishDrag);
  track.addEventListener("pointercancel", () => {
    pointerDown = false;
    dragging = false;
    nav.classList.remove("dragging");
    wake();
  });

  track.addEventListener("click", e => {
    if (suppressClick) {
      e.preventDefault();
      e.stopImmediatePropagation();
      suppressClick = false;
    }
  }, true);

  new ResizeObserver(() => resize()).observe(nav);
  if (document.fonts && document.fonts.ready) {
    document.fonts.ready.then(() => resize());
  }
  resize();

  return {
    setActive(idx, instant = false) {
      const clamped = clamp(idx, 0, SEG_XS.length - 1);
      activeIdx = clamped;
      targetX = SEG_XS[clamped];
      nav.style.setProperty("--active-idx", String(clamped));
      if (instant || fallback) {
        curX = targetX;
        curVel = 0;
        renderOnce();
      } else {
        wake();
      }
    },
    refreshTheme() {
      if (!fallback && gl) {
        bgTex = uploadStaticTexture(gl, buildBackdrop(), bgTex);
        renderOnce();
      }
    }
  };
}

function updateRangeFill(input) {
  if (!input) return;
  const min = Number(input.min || 0);
  const max = Number(input.max || 100);
  const val = Number(input.value || 0);
  const pct = max > min ? ((val - min) / (max - min)) * 100 : 0;
  input.style.setProperty("--pct", Math.max(0, Math.min(100, pct)).toFixed(2) + "%");
}

function syncAllSliders() {
  for (const el of document.querySelectorAll('input[type="range"]')) {
    updateRangeFill(el);
  }
}

document.addEventListener("input", event => {
  if (event.target && event.target.type === "range") updateRangeFill(event.target);
});

// Observe programmatic slider value changes cleanly (voice & cam sync)
const origRangeDesc = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value");
if (origRangeDesc && origRangeDesc.set) {
  for (const slider of document.querySelectorAll('input[type="range"]')) {
    Object.defineProperty(slider, "value", {
      get() { return origRangeDesc.get.call(this); },
      set(v) {
        origRangeDesc.set.call(this, v);
        updateRangeFill(this);
      }
    });
  }
}

function initThemeToggle() {
  const btn = $("theme-toggle");
  const meta = $("theme-color-meta");
  if (!btn) return;
  const applyTheme = theme => {
    document.documentElement.dataset.theme = theme;
    if (meta) meta.content = theme === "dark" ? "#0b0c0f" : "#f5f5f7";
    try { localStorage.setItem("microduck-theme", theme); } catch (_) {}
    if (liquidNav) liquidNav.refreshTheme();
    if (moduleName === "gamepad") schedulePadDraw();
    else if (moduleName === "imu") scheduleImuDraw();
    else if (moduleName === "tof") scheduleTofDraw();
  };
  btn.addEventListener("click", () => {
    const next = document.documentElement.dataset.theme === "dark" ? "light" : "dark";
    applyTheme(next);
  });
}

liquidNav = createLiquidGlassNav();
initThemeToggle();
syncAllSliders();
refreshVoiceUI();
setControls();
choose(hashTab());

