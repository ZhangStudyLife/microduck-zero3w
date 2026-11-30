"use strict";

const scenes = (() => {
  const TAU = 2 * Math.PI;
  const RAD = Math.PI / 180;
  const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  const valid = (values, count) => Array.isArray(values) && values.length === count && values.every(Number.isFinite);
  const clamp = (v, lo, hi) => v < lo ? lo : v > hi ? hi : v;
  const lerp = (a, b, t) => a + (b - a) * t;

  function mixHex(a, b, t) {
    if (t <= 0) return a;
    if (t >= 1) return b;
    const pa = parseInt(a.slice(1), 16);
    const pb = parseInt(b.slice(1), 16);
    const r = Math.round(lerp((pa >> 16) & 255, (pb >> 16) & 255, t));
    const g = Math.round(lerp((pa >> 8) & 255, (pb >> 8) & 255, t));
    const bl = Math.round(lerp(pa & 255, pb & 255, t));
    return `rgb(${r},${g},${bl})`;
  }

  // Pre-parsed controller silhouette path (created once, never per frame)
  const BODY_PATH = new Path2D(
    "M 138 80 C 106 83 85 102 76 141 L 43 272 C 31 323 45 354 73 359 " +
    "C 105 365 126 340 149 315 L 205 264 C 221 249 244 246 279 247 " +
    "L 421 247 C 456 246 479 249 495 264 L 551 315 C 574 340 595 365 627 359 " +
    "C 655 354 669 323 657 272 L 624 141 C 615 102 594 83 562 80 " +
    "C 506 74 455 93 421 93 L 279 93 C 245 93 194 74 138 80 Z"
  );

  // Offscreen static chassis cache so per-frame draw has zero shadowBlur overhead
  const padCache = { canvas: null, w: 0, h: 0, dpr: 0, ox: 0, oy: 0, scale: 1 };

  function prepareCanvas(canvas, dims) {
    const width = dims ? dims.w : canvas.clientWidth;
    const height = dims ? dims.h : canvas.clientHeight;
    if (!width || !height) return null;
    const dpr = Math.min(devicePixelRatio || 1, 2);
    const pw = Math.round(width * dpr);
    const ph = Math.round(height * dpr);
    if (canvas.width !== pw || canvas.height !== ph) {
      canvas.width = pw;
      canvas.height = ph;
    }
    const ctx = canvas.getContext("2d", { alpha: true });
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    return { ctx, width, height, dpr, pw, ph };
  }

  function circle(ctx, x, y, r, fill, stroke, lineWidth = 1) {
    ctx.beginPath();
    ctx.arc(x, y, r, 0, TAU);
    if (fill) { ctx.fillStyle = fill; ctx.fill(); }
    if (stroke) { ctx.strokeStyle = stroke; ctx.lineWidth = lineWidth; ctx.stroke(); }
  }

  function rounded(ctx, x, y, w, h, r, fill, stroke, lineWidth = 1.2) {
    ctx.beginPath();
    ctx.roundRect(x, y, w, h, r);
    if (fill) { ctx.fillStyle = fill; ctx.fill(); }
    if (stroke) { ctx.strokeStyle = stroke; ctx.lineWidth = lineWidth; ctx.stroke(); }
  }

  function label(ctx, text, x, y, color, size = 14, weight = 600) {
    ctx.fillStyle = color;
    ctx.font = `${weight} ${size}px "Inter", "JetBrains Mono", -apple-system, sans-serif`;
    ctx.textBaseline = "middle";
    ctx.textAlign = "center";
    ctx.fillText(text, x, y);
  }

  function buildPadCache(width, height, dpr) {
    const off = padCache.canvas || document.createElement("canvas");
    off.width = Math.round(width * dpr);
    off.height = Math.round(height * dpr);
    const ctx = off.getContext("2d");
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, width, height);

    const scale = Math.min(width / 748, height / 402);
    const ox = (width - 700 * scale) / 2;
    const oy = (height - 374 * scale) / 2;

    ctx.save();
    ctx.translate(ox, oy);
    ctx.scale(scale, scale);

    // Trigger track housings (static shell)
    rounded(ctx, 112, 12, 116, 28, 9, "#111419", "rgba(255,255,255,0.1)", 1.1);
    rounded(ctx, 472, 12, 116, 28, 9, "#111419", "rgba(255,255,255,0.1)", 1.1);

    // Controller body with soft ambient shadow (computed ONCE on offscreen cache!)
    const bodyGrad = ctx.createLinearGradient(0, 74, 0, 364);
    bodyGrad.addColorStop(0, "#242933");
    bodyGrad.addColorStop(0.42, "#191d24");
    bodyGrad.addColorStop(1, "#12151a");

    ctx.save();
    ctx.shadowColor = "rgba(0, 0, 0, 0.72)";
    ctx.shadowBlur = 32;
    ctx.shadowOffsetY = 14;
    ctx.fillStyle = bodyGrad;
    ctx.fill(BODY_PATH);
    ctx.restore();

    // Subtle metallic rim stroke
    const rimGrad = ctx.createLinearGradient(0, 76, 0, 360);
    rimGrad.addColorStop(0, "rgba(255,255,255,0.22)");
    rimGrad.addColorStop(0.4, "rgba(255,255,255,0.08)");
    rimGrad.addColorStop(1, "rgba(255,255,255,0.03)");
    ctx.strokeStyle = rimGrad;
    ctx.lineWidth = 1.6;
    ctx.stroke(BODY_PATH);

    // Subtle micro-grip texture clipped to lower handles
    ctx.save();
    ctx.clip(BODY_PATH);
    ctx.beginPath();
    for (let i = 0; i < 14; i++) {
      ctx.moveTo(38, 240 + i * 8);
      ctx.lineTo(138, 304 + i * 7);
      ctx.moveTo(662, 240 + i * 8);
      ctx.lineTo(562, 304 + i * 7);
    }
    ctx.strokeStyle = "rgba(255,255,255,0.032)";
    ctx.lineWidth = 1.6;
    ctx.stroke();
    ctx.restore();

    // Recessed center panel
    rounded(ctx, 294, 122, 112, 92, 18, "#13161c", "rgba(255,255,255,0.06)", 1.1);

    // Stick wells (L & R)
    for (const [sx, sy] of [[163, 150], [438, 222]]) {
      circle(ctx, sx, sy, 52, "#0f1217", "rgba(255,255,255,0.11)", 1.5);
      circle(ctx, sx, sy, 43, "#151921", "rgba(0,0,0,0.45)", 1.4);
      ctx.beginPath();
      ctx.moveTo(sx - 34, sy);
      ctx.lineTo(sx + 34, sy);
      ctx.moveTo(sx, sy - 34);
      ctx.lineTo(sx, sy + 34);
      ctx.strokeStyle = "rgba(255,255,255,0.055)";
      ctx.lineWidth = 1;
      ctx.stroke();
    }

    // D-pad recessed circular dish
    circle(ctx, 242, 226, 46, "#11141a", "rgba(255,255,255,0.085)", 1.4);
    circle(ctx, 242, 226, 36, "#151920", null);

    // Face button subtle recessed wells
    for (const [bx, by] of [[546, 124], [511, 159], [581, 159], [546, 194]]) {
      circle(ctx, bx, by + 2, 19.5, "#0d1015");
    }

    ctx.restore();

    padCache.canvas = off;
    padCache.w = width;
    padCache.h = height;
    padCache.dpr = dpr;
    padCache.ox = ox;
    padCache.oy = oy;
    padCache.scale = scale;
  }

  function gamepad(canvas, state, glow, dims) {
    const target = prepareCanvas(canvas, dims);
    if (!target) return;
    const { ctx, width, height, dpr } = target;

    if (!padCache.canvas || padCache.w !== width || padCache.h !== height || padCache.dpr !== dpr) {
      buildPadCache(width, height, dpr);
    }

    ctx.clearRect(0, 0, width, height);
    ctx.drawImage(padCache.canvas, 0, 0, width, height);

    ctx.save();
    ctx.translate(padCache.ox, padCache.oy);
    ctx.scale(padCache.scale, padCache.scale);

    const g = name => glow[name] || 0;

    // Triggers (smooth proportional fill)
    function drawTrigger(x, name, value) {
      const v = clamp(value || 0, 0, 1);
      if (v > 0.004) {
        const fw = Math.max(6, 108 * v);
        rounded(ctx, x + 4, 16, fw, 20, 6, `rgba(59, 227, 174, ${(0.28 + 0.62 * v).toFixed(3)})`);
      }
      label(ctx, name, x + 58, 26.5, v > 0.62 ? "#071913" : mixHex("#8b93a1", "#f0fff9", Math.min(1, v * 1.6)), 12.5, 650);
    }
    drawTrigger(112, "LT", state.lt);
    drawTrigger(472, "RT", state.rt);

    // Bumpers (LB / RB)
    function drawBumper(x, name, t) {
      const fill = mixHex("#181c23", "#3be3ae", t);
      const stroke = t > 0.02 ? `rgba(94, 240, 193, ${(0.25 + 0.65 * t).toFixed(3)})` : "rgba(255,255,255,0.12)";
      rounded(ctx, x, 48, 136, 28, 9, fill, stroke, 1.25);
      label(ctx, name, x + 68, 62.5, t > 0.45 ? "#071913" : mixHex("#8b93a1", "#e9fff7", t), 12.5, 650);
    }
    drawBumper(99, "LB", g("LB"));
    drawBumper(465, "RB", g("RB"));

    // Center buttons (VIEW / MENU / LOGO)
    function drawMiniBtn(x, y, glyph, t) {
      rounded(ctx, x, y, 34, 21, 7, mixHex("#1c2028", "#3be3ae", t),
        t > 0.02 ? "rgba(94, 240, 193, 0.7)" : "rgba(255,255,255,0.1)", 1.1);
      label(ctx, glyph, x + 17, y + 11, t > 0.45 ? "#071913" : "#8b93a1", 12, 600);
    }
    drawMiniBtn(309, 136, "▣", g("VIEW"));
    drawMiniBtn(357, 136, "≡", g("MENU"));

    const logoG = g("LOGO");
    if (state.online) {
      circle(ctx, 350, 188, 22, "rgba(59, 227, 174, 0.08)");
    }
    circle(ctx, 350, 188, 18.5, "#11141a", state.online ? "rgba(59, 227, 174, 0.72)" : "rgba(255,255,255,0.14)", 1.6);
    circle(ctx, 350, 188, 12.5, mixHex("#1d222b", "#3be3ae", logoG));
    label(ctx, "M", 350, 189, logoG > 0.45 ? "#071913" : (state.online ? "#d9f7ed" : "#6c7482"), 12, 700);

    // Analog sticks with deflection trail & smooth 3D cap
    function drawStick(x, y, dx, dy, t, name) {
      const cx = clamp(dx || 0, -1, 1);
      const cy = clamp(dy || 0, -1, 1);
      const mag = Math.min(1, Math.hypot(cx, cy));
      const sx = x + cx * 21;
      const sy = y + cy * 21;

      if (mag > 0.025) {
        // Subtle live deflection line from center to stick
        ctx.beginPath();
        ctx.moveTo(x, y);
        ctx.lineTo(sx, sy);
        ctx.strokeStyle = `rgba(59, 227, 174, ${(0.18 + 0.45 * mag).toFixed(3)})`;
        ctx.lineWidth = 2;
        ctx.lineCap = "round";
        ctx.stroke();

        // Outer ring illumination proportional to deflection
        circle(ctx, x, y, 52, null, `rgba(59, 227, 174, ${(0.12 + 0.35 * mag).toFixed(3)})`, 1.6);
      }

      // Cap drop shadow (fast circle, zero shadowBlur)
      circle(ctx, sx, sy + 3.5, 26.5, "rgba(0, 0, 0, 0.52)");

      // Outer cap
      const capFill = mixHex("#282e39", "#3be3ae", t);
      const capRim = t > 0.02 ? "#9ef9dc" : (mag > 0.05 ? mixHex("#4f5869", "#3be3ae", mag * 0.65) : "#4a5363");
      circle(ctx, sx, sy, 25.5, capFill, capRim, 1.5);

      // Concave inner dish
      circle(ctx, sx, sy, 18.5, mixHex("#1d222b", "#2ac998", t),
        t > 0.02 ? "rgba(7, 25, 19, 0.25)" : "rgba(255, 255, 255, 0.07)", 1.1);

      label(ctx, name, sx, sy + 0.5, t > 0.45 ? "#071913" : "#9aa3b2", 11.5, 650);
    }
    drawStick(163, 150, state.lx, state.ly, g("L3"), "L3");
    drawStick(438, 222, state.rx, state.ry, g("R3"), "R3");

    // Sculpted D-Pad
    const dcx = 242, dcy = 226;
    rounded(ctx, dcx - 11, dcy - 33, 22, 66, 6, "#1c212a", "rgba(255,255,255,0.09)", 1.1);
    rounded(ctx, dcx - 33, dcy - 11, 66, 22, 6, "#1c212a", "rgba(255,255,255,0.09)", 1.1);
    circle(ctx, dcx, dcy, 9, "#171b22");

    for (const [ox, oy, glyph, name] of [
      [0, -21, "▲", "UP"], [-21, 0, "◀", "LEFT"], [21, 0, "▶", "RIGHT"], [0, 21, "▼", "DOWN"]
    ]) {
      const t = g(name);
      if (t > 0.01) {
        rounded(ctx, dcx + ox - 10, dcy + oy - 10, 20, 20, 5,
          `rgba(59, 227, 174, ${(0.88 * t).toFixed(3)})`);
      }
      label(ctx, glyph, dcx + ox, dcy + oy + 0.5, t > 0.45 ? "#071913" : "#767f8f", 10, 700);
    }

    // Face buttons (A, B, X, Y) with crisp jewel glow
    for (const [bx, by, name, tint] of [
      [546, 124, "Y", "#f6c15c"],
      [511, 159, "X", "#68b0ff"],
      [581, 159, "B", "#f47c7c"],
      [546, 194, "A", "#3be3ae"]
    ]) {
      const t = g(name);
      if (t > 0.01) {
        ctx.save();
        ctx.globalAlpha = 0.24 * t;
        circle(ctx, bx, by, 24.5, tint);
        ctx.restore();
      }
      circle(ctx, bx, by, 17, mixHex("#181c23", tint, t), tint, 1.3 + t * 0.9);
      label(ctx, name, bx, by + 0.8, t > 0.45 ? "#0b0f13" : tint, 16, 700);
    }

    ctx.restore();
  }

  // Quaternion & Rotation utilities for smooth IMU SLERP
  function toQuaternion(state) {
    const q = state.quaternion;
    if (valid(q, 4)) {
      const norm = Math.hypot(q[0], q[1], q[2], q[3]);
      if (norm > 0.001) return [q[0] / norm, q[1] / norm, q[2] / norm, q[3] / norm];
    }
    if (!valid(state.euler, 3)) return null;
    const hr = state.euler[0] * RAD * 0.5;
    const hp = state.euler[1] * RAD * 0.5;
    const hy = state.euler[2] * RAD * 0.5;
    const [cr, sr] = [Math.cos(hr), Math.sin(hr)];
    const [cp, sp] = [Math.cos(hp), Math.sin(hp)];
    const [cy, sy] = [Math.cos(hy), Math.sin(hy)];
    // ZYX intrinsic Euler to unit quaternion [w, x, y, z]
    return [
      cy * cp * cr + sy * sp * sr,
      cy * cp * sr - sy * sp * cr,
      cy * sp * cr + sy * cp * sr,
      sy * cp * cr - cy * sp * sr
    ];
  }

  function quatToMatrix(q) {
    if (!q) return null;
    const [w, x, y, z] = q;
    return [
      [1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
      [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
      [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)]
    ];
  }

  function slerpQuat(a, b, t) {
    let bx = b[0], by = b[1], bz = b[2], bw = b[3];
    let d = a[0] * bx + a[1] * by + a[2] * bz + a[3] * bw;
    if (d < 0) { d = -d; bx = -bx; by = -by; bz = -bz; bw = -bw; }
    const w = a[0] + (bx - a[0]) * t;
    const x = a[1] + (by - a[1]) * t;
    const y = a[2] + (bz - a[2]) * t;
    const z = a[3] + (bw - a[3]) * t;
    const norm = Math.hypot(w, x, y, z) || 1;
    return [w / norm, x / norm, y / norm, z / norm];
  }

  function quatDelta(a, b) {
    if (!a || !b) return 1;
    const d = Math.abs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
    return 1 - Math.min(1, d);
  }

  function euler(state, q) {
    if (valid(state.euler, 3)) return state.euler;
    const m = quatToMatrix(q);
    if (!m) return null;
    const pitch = Math.asin(clamp(-m[2][0], -1, 1));
    const roll = Math.atan2(m[2][1], m[2][2]);
    const yaw = Math.atan2(m[1][0], m[0][0]);
    return [roll / RAD, pitch / RAD, yaw / RAD];
  }

  const LIGHT = [0.42, 0.35, 0.84];
  const CAM_RIGHT = [0.819, -0.574, 0];
  const CAM_UP = [0.287, 0.410, 0.866];
  const CAM_DEPTH = [-0.497, -0.709, 0.5];

  function shadeColor(rgb, nDotL) {
    const k = 0.58 + 0.46 * clamp(nDotL * 0.5 + 0.5, 0, 1);
    return `rgb(${Math.round(rgb[0] * k)},${Math.round(rgb[1] * k)},${Math.round(rgb[2] * k)})`;
  }

  function imu(canvas, quat, dims) {
    const target = prepareCanvas(canvas, dims);
    if (!target) return;
    const { ctx, width, height } = target;
    ctx.clearRect(0, 0, width, height);

    const cx = width / 2;
    const cy = height * 0.5;
    const scale = Math.min(width, height * 1.48) / 7.2;
    const project = p => [cx + dot(CAM_RIGHT, p) * scale, cy - dot(CAM_UP, p) * scale];

    function line(a, b, color, w = 1) {
      const [x1, y1] = project(a);
      const [x2, y2] = project(b);
      ctx.beginPath();
      ctx.moveTo(x1, y1);
      ctx.lineTo(x2, y2);
      ctx.lineWidth = w;
      ctx.strokeStyle = color;
      ctx.stroke();
    }

    // Minimalist reference floor grid
    for (let i = -3; i <= 3; i++) {
      const col = i === 0 ? "rgba(255,255,255,0.1)" : "rgba(255,255,255,0.045)";
      line([i, -3, -1.15], [i, 3, -1.15], col, 1);
      line([-3, i, -1.15], [3, i, -1.15], col, 1);
    }
    line([0, 0, -1.15], [3.15, 0, -1.15], "rgba(245,138,120,0.28)", 1.4);
    line([0, 0, -1.15], [0, 3.15, -1.15], "rgba(92,224,168,0.28)", 1.4);

    const basis = quatToMatrix(quat) || [[1, 0, 0], [0, 1, 0], [0, 0, 1]];
    const transform = p => [dot(basis[0], p), dot(basis[1], p), dot(basis[2], p)];
    const faces = [];

    function poly(points, normal, baseRgb, outline) {
      const wn = transform(normal);
      const world = points.map(transform);
      let depthSum = 0;
      for (const p of world) depthSum += dot(CAM_DEPTH, p);
      faces.push({
        world,
        distance: depthSum / world.length,
        color: shadeColor(baseRgb, dot(wn, LIGHT)),
        outline
      });
    }

    function box(x1, x2, y1, y2, z1, z2, rgb, outline) {
      poly([[x1, y1, z1], [x2, y1, z1], [x2, y2, z1], [x1, y2, z1]], [0, 0, -1], rgb, outline);
      poly([[x1, y1, z2], [x2, y1, z2], [x2, y2, z2], [x1, y2, z2]], [0, 0, 1], rgb, outline);
      poly([[x1, y1, z1], [x2, y1, z1], [x2, y1, z2], [x1, y1, z2]], [0, -1, 0], rgb, outline);
      poly([[x1, y2, z1], [x2, y2, z1], [x2, y2, z2], [x1, y2, z2]], [0, 1, 0], rgb, outline);
      poly([[x1, y1, z1], [x1, y2, z1], [x1, y2, z2], [x1, y1, z2]], [-1, 0, 0], rgb, outline);
      poly([[x2, y1, z1], [x2, y2, z1], [x2, y2, z2], [x2, y1, z2]], [1, 0, 0], rgb, outline);
    }

    // Matte dark PCB + MCU package + 4 gold header pads
    box(-1.5, 1.5, -1.05, 1.05, -0.2, 0.1, [36, 74, 72], "rgba(130, 210, 195, 0.28)");
    box(-0.42, 0.48, -0.4, 0.4, 0.105, 0.25, [30, 36, 44], "rgba(255, 255, 255, 0.14)");
    for (let i = 0; i < 4; i++) {
      const x = -0.98 + i * 0.58;
      box(x, x + 0.2, -0.88, -0.62, 0.105, 0.14, [196, 162, 102], "rgba(245, 218, 160, 0.35)");
    }

    faces.sort((a, b) => a.distance - b.distance);
    ctx.save();
    if (!quat) ctx.globalAlpha = 0.34;

    for (const face of faces) {
      const verts = face.world.map(project);
      ctx.beginPath();
      ctx.moveTo(verts[0][0], verts[0][1]);
      for (let i = 1; i < verts.length; i++) ctx.lineTo(verts[i][0], verts[i][1]);
      ctx.closePath();
      ctx.fillStyle = face.color;
      ctx.fill();
      ctx.strokeStyle = face.outline;
      ctx.lineWidth = 0.9;
      ctx.stroke();
    }

    for (const [name, vec, color] of [
      ["X", [2.35, 0, 0], "#f58a78"],
      ["Y", [0, 2.35, 0], "#5ce0a8"],
      ["Z", [0, 0, 2.1], "#78b4ff"]
    ]) {
      const start = transform([0, 0, 0.26]);
      const end = transform([vec[0], vec[1], vec[2] + 0.26]);
      line(start, end, color, 1.9);
      const [x, y] = project(end);
      circle(ctx, x, y, 3, color);
      label(ctx, name, x + 9, y - 9, color, 12.5, 650);
    }

    ctx.restore();
  }

  return { gamepad, imu, toQuaternion, slerpQuat, quatDelta, euler };
})();
