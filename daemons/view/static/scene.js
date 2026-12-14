"use strict";

const scenes = (() => {
  const TAU = 2 * Math.PI;
  const RAD = Math.PI / 180;
  const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  const valid = (values, count) => Array.isArray(values) && values.length === count && values.every(Number.isFinite);
  const clamp = (v, lo, hi) => v < lo ? lo : v > hi ? hi : v;
  const lerp = (a, b, t) => a + (b - a) * t;
  const isDark = () => document.documentElement.dataset.theme === "dark";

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
  const padCache = { canvas: null, w: 0, h: 0, dpr: 0, ox: 0, oy: 0, scale: 1, theme: "" };

  const PALETTES = {
    light: {
      accent: "#0071e3",
      accentRgb: "0, 113, 227",
      accentRim: "#5aa9ff",
      accentInk: "#ffffff",
      triggerShell: "#e7eaf1",
      triggerBorder: "rgba(15, 23, 42, 0.10)",
      bodyStops: ["#ffffff", "#f3f5f9", "#e4e8f0"],
      bodyShadow: "rgba(15, 23, 42, 0.16)",
      rimStops: ["rgba(255, 255, 255, 0.98)", "rgba(15, 23, 42, 0.08)", "rgba(15, 23, 42, 0.15)"],
      gripStroke: "rgba(15, 23, 42, 0.045)",
      centerWell: "#e9ecf3",
      centerBorder: "rgba(15, 23, 42, 0.08)",
      stickWellOuter: "#dde1eb",
      stickWellOuterBorder: "rgba(15, 23, 42, 0.11)",
      stickWellInner: "#ebeef5",
      stickWellInnerBorder: "rgba(15, 23, 42, 0.08)",
      crosshair: "rgba(15, 23, 42, 0.09)",
      dpadWell: "#e0e4ee",
      dpadWellBorder: "rgba(15, 23, 42, 0.10)",
      dpadDish: "#ebeef5",
      faceRecess: "#dce0ea",
      bumperIdle: "#f4f6fa",
      bumperBorder: "rgba(15, 23, 42, 0.12)",
      miniIdle: "#f4f6fa",
      miniBorder: "rgba(15, 23, 42, 0.11)",
      logoOuter: "#f4f6fa",
      logoInnerIdle: "#e5e9f2",
      logoTextIdle: "#6e6e73",
      logoTextOnline: "#0071e3",
      stickShadow: "rgba(15, 23, 42, 0.20)",
      stickCapIdle: "#ffffff",
      stickCapRimIdle: "#c5cbd8",
      stickDishIdle: "#eef1f7",
      stickDishActive: "#005ec4",
      stickDishBorder: "rgba(15, 23, 42, 0.08)",
      dpadCross: "#f7f8fc",
      dpadCrossBorder: "rgba(15, 23, 42, 0.12)",
      dpadCenter: "#e8ecf4",
      labelIdle: "#6e6e73",
      labelDpadIdle: "#7c8391",
      faceIdle: "#ffffff",
      facePressedInk: "#ffffff",
      faceColors: [
        [546, 124, "Y", "#e59200"],
        [511, 159, "X", "#0071e3"],
        [581, 159, "B", "#e03127"],
        [546, 194, "A", "#249c45"]
      ],
      gridMajor: "rgba(15, 23, 42, 0.16)",
      gridMinor: "rgba(15, 23, 42, 0.065)",
      gridX: "rgba(255, 59, 48, 0.34)",
      gridY: "rgba(52, 199, 89, 0.34)",
      pcbRgb: [28, 108, 98],
      pcbOutline: "rgba(12, 60, 54, 0.35)",
      mcuRgb: [46, 52, 64],
      mcuOutline: "rgba(255, 255, 255, 0.26)",
      pinRgb: [212, 168, 84],
      pinOutline: "rgba(130, 96, 36, 0.35)",
      axisColors: [
        ["X", [2.35, 0, 0], "#ff3b30"],
        ["Y", [0, 2.35, 0], "#28a745"],
        ["Z", [0, 0, 2.1], "#0071e3"]
      ]
    },
    dark: {
      accent: "#0a84ff",
      accentRgb: "10, 132, 255",
      accentRim: "#70b7ff",
      accentInk: "#ffffff",
      triggerShell: "#13161d",
      triggerBorder: "rgba(255, 255, 255, 0.10)",
      bodyStops: ["#282d38", "#1b1f27", "#12151b"],
      bodyShadow: "rgba(0, 0, 0, 0.68)",
      rimStops: ["rgba(255, 255, 255, 0.24)", "rgba(255, 255, 255, 0.08)", "rgba(255, 255, 255, 0.03)"],
      gripStroke: "rgba(255, 255, 255, 0.035)",
      centerWell: "#13161d",
      centerBorder: "rgba(255, 255, 255, 0.07)",
      stickWellOuter: "#0f1218",
      stickWellOuterBorder: "rgba(255, 255, 255, 0.12)",
      stickWellInner: "#161a23",
      stickWellInnerBorder: "rgba(0, 0, 0, 0.45)",
      crosshair: "rgba(255, 255, 255, 0.06)",
      dpadWell: "#11141b",
      dpadWellBorder: "rgba(255, 255, 255, 0.09)",
      dpadDish: "#161a22",
      faceRecess: "#0d1015",
      bumperIdle: "#1b2029",
      bumperBorder: "rgba(255, 255, 255, 0.12)",
      miniIdle: "#1d222c",
      miniBorder: "rgba(255, 255, 255, 0.11)",
      logoOuter: "#11141a",
      logoInnerIdle: "#1e232e",
      logoTextIdle: "#6e7685",
      logoTextOnline: "#7ec2ff",
      stickShadow: "rgba(0, 0, 0, 0.54)",
      stickCapIdle: "#2b313e",
      stickCapRimIdle: "#505a6d",
      stickDishIdle: "#1e232d",
      stickDishActive: "#0069d9",
      stickDishBorder: "rgba(255, 255, 255, 0.08)",
      dpadCross: "#1f2430",
      dpadCrossBorder: "rgba(255, 255, 255, 0.10)",
      dpadCenter: "#181c25",
      labelIdle: "#949cac",
      labelDpadIdle: "#7d8698",
      faceIdle: "#181d26",
      facePressedInk: "#090b0f",
      faceColors: [
        [546, 124, "Y", "#ffd60a"],
        [511, 159, "X", "#389bff"],
        [581, 159, "B", "#ff5e57"],
        [546, 194, "A", "#30d158"]
      ],
      gridMajor: "rgba(255, 255, 255, 0.12)",
      gridMinor: "rgba(255, 255, 255, 0.048)",
      gridX: "rgba(255, 105, 97, 0.30)",
      gridY: "rgba(48, 209, 88, 0.30)",
      pcbRgb: [36, 92, 88],
      pcbOutline: "rgba(130, 220, 205, 0.30)",
      mcuRgb: [32, 38, 48],
      mcuOutline: "rgba(255, 255, 255, 0.16)",
      pinRgb: [204, 168, 102],
      pinOutline: "rgba(250, 224, 165, 0.38)",
      axisColors: [
        ["X", [2.35, 0, 0], "#ff6961"],
        ["Y", [0, 2.35, 0], "#30d158"],
        ["Z", [0, 0, 2.1], "#5ac8fa"]
      ]
    }
  };

  function getPalette() {
    return isDark() ? PALETTES.dark : PALETTES.light;
  }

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
    if (stroke) { ctx.strokeStyle = stroke; ctx.stroke(); ctx.lineWidth = lineWidth; }
  }

  function circleEx(ctx, x, y, r, fill, stroke, lineWidth = 1) {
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
    ctx.font = `${weight} ${size}px -apple-system, BlinkMacSystemFont, "SF Pro Text", "SF Mono", sans-serif`;
    ctx.textBaseline = "middle";
    ctx.textAlign = "center";
    ctx.fillText(text, x, y);
  }

  function buildPadCache(width, height, dpr, themeName) {
    const pal = PALETTES[themeName] || PALETTES.light;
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
    rounded(ctx, 112, 12, 116, 28, 10, pal.triggerShell, pal.triggerBorder, 1.1);
    rounded(ctx, 472, 12, 116, 28, 10, pal.triggerShell, pal.triggerBorder, 1.1);

    // Controller body with soft ambient studio shadow (computed once on offscreen cache)
    const bodyGrad = ctx.createLinearGradient(0, 74, 0, 364);
    bodyGrad.addColorStop(0, pal.bodyStops[0]);
    bodyGrad.addColorStop(0.45, pal.bodyStops[1]);
    bodyGrad.addColorStop(1, pal.bodyStops[2]);

    ctx.save();
    ctx.shadowColor = pal.bodyShadow;
    ctx.shadowBlur = 30;
    ctx.shadowOffsetY = 12;
    ctx.fillStyle = bodyGrad;
    ctx.fill(BODY_PATH);
    ctx.restore();

    // Specular metallic rim stroke
    const rimGrad = ctx.createLinearGradient(0, 76, 0, 360);
    rimGrad.addColorStop(0, pal.rimStops[0]);
    rimGrad.addColorStop(0.45, pal.rimStops[1]);
    rimGrad.addColorStop(1, pal.rimStops[2]);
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
    ctx.strokeStyle = pal.gripStroke;
    ctx.lineWidth = 1.6;
    ctx.stroke();
    ctx.restore();

    // Recessed center panel
    rounded(ctx, 294, 122, 112, 92, 18, pal.centerWell, pal.centerBorder, 1.1);

    // Stick wells (L & R)
    for (const [sx, sy] of [[163, 150], [438, 222]]) {
      circleEx(ctx, sx, sy, 52, pal.stickWellOuter, pal.stickWellOuterBorder, 1.4);
      circleEx(ctx, sx, sy, 43, pal.stickWellInner, pal.stickWellInnerBorder, 1.2);
      ctx.beginPath();
      ctx.moveTo(sx - 34, sy);
      ctx.lineTo(sx + 34, sy);
      ctx.moveTo(sx, sy - 34);
      ctx.lineTo(sx, sy + 34);
      ctx.strokeStyle = pal.crosshair;
      ctx.lineWidth = 1;
      ctx.stroke();
    }

    // D-pad recessed circular dish
    circleEx(ctx, 242, 226, 46, pal.dpadWell, pal.dpadWellBorder, 1.4);
    circleEx(ctx, 242, 226, 36, pal.dpadDish, null);

    // Face button subtle recessed wells
    for (const [bx, by] of [[546, 124], [511, 159], [581, 159], [546, 194]]) {
      circleEx(ctx, bx, by + 2, 19.5, pal.faceRecess);
    }

    ctx.restore();

    padCache.canvas = off;
    padCache.w = width;
    padCache.h = height;
    padCache.dpr = dpr;
    padCache.ox = ox;
    padCache.oy = oy;
    padCache.scale = scale;
    padCache.theme = themeName;
  }

  function gamepad(canvas, state, glow, dims) {
    const target = prepareCanvas(canvas, dims);
    if (!target) return;
    const { ctx, width, height, dpr } = target;
    const themeName = isDark() ? "dark" : "light";
    const pal = PALETTES[themeName];

    if (!padCache.canvas || padCache.w !== width || padCache.h !== height || padCache.dpr !== dpr || padCache.theme !== themeName) {
      buildPadCache(width, height, dpr, themeName);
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
        const fw = Math.max(8, 108 * v);
        rounded(ctx, x + 4, 16, fw, 20, 7, `rgba(${pal.accentRgb}, ${(0.28 + 0.68 * v).toFixed(3)})`);
      }
      label(ctx, name, x + 58, 26.5, v > 0.52 ? pal.accentInk : pal.labelIdle, 12.5, 650);
    }
    drawTrigger(112, "LT", state.lt);
    drawTrigger(472, "RT", state.rt);

    // Bumpers (LB / RB)
    function drawBumper(x, name, t) {
      const fill = mixHex(pal.bumperIdle, pal.accent, t);
      const stroke = t > 0.02 ? `rgba(${pal.accentRgb}, ${(0.35 + 0.6 * t).toFixed(3)})` : pal.bumperBorder;
      rounded(ctx, x, 48, 136, 28, 10, fill, stroke, 1.25);
      label(ctx, name, x + 68, 62.5, t > 0.45 ? pal.accentInk : pal.labelIdle, 12.5, 650);
    }
    drawBumper(99, "LB", g("LB"));
    drawBumper(465, "RB", g("RB"));

    // Center buttons (VIEW / MENU / LOGO)
    function drawMiniBtn(x, y, glyph, t) {
      rounded(ctx, x, y, 34, 21, 7, mixHex(pal.miniIdle, pal.accent, t),
        t > 0.02 ? `rgba(${pal.accentRgb}, 0.72)` : pal.miniBorder, 1.1);
      label(ctx, glyph, x + 17, y + 11, t > 0.45 ? pal.accentInk : pal.labelIdle, 12, 600);
    }
    drawMiniBtn(309, 136, "▣", g("VIEW"));
    drawMiniBtn(357, 136, "≡", g("MENU"));

    const logoG = g("LOGO");
    if (state.online) {
      circleEx(ctx, 350, 188, 22, `rgba(${pal.accentRgb}, 0.12)`);
    }
    circleEx(ctx, 350, 188, 18.5, pal.logoOuter, state.online ? `rgba(${pal.accentRgb}, 0.78)` : pal.miniBorder, 1.6);
    circleEx(ctx, 350, 188, 12.5, mixHex(pal.logoInnerIdle, pal.accent, logoG));
    label(ctx, "M", 350, 189, logoG > 0.45 ? pal.accentInk : (state.online ? pal.logoTextOnline : pal.logoTextIdle), 12, 700);

    // Analog sticks with deflection trail & smooth 3D cap
    function drawStick(x, y, dx, dy, t, name) {
      const cx = clamp(dx || 0, -1, 1);
      const cy = clamp(dy || 0, -1, 1);
      const mag = Math.min(1, Math.hypot(cx, cy));
      const sx = x + cx * 21;
      const sy = y + cy * 21;

      if (mag > 0.025) {
        ctx.beginPath();
        ctx.moveTo(x, y);
        ctx.lineTo(sx, sy);
        ctx.strokeStyle = `rgba(${pal.accentRgb}, ${(0.22 + 0.55 * mag).toFixed(3)})`;
        ctx.lineWidth = 2.2;
        ctx.lineCap = "round";
        ctx.stroke();

        circleEx(ctx, x, y, 52, null, `rgba(${pal.accentRgb}, ${(0.16 + 0.42 * mag).toFixed(3)})`, 1.7);
      }

      circleEx(ctx, sx, sy + 3.5, 26.2, pal.stickShadow);

      const capFill = mixHex(pal.stickCapIdle, pal.accent, t);
      const capRim = t > 0.02 ? pal.accentRim : (mag > 0.05 ? mixHex(pal.stickCapRimIdle, pal.accent, mag * 0.72) : pal.stickCapRimIdle);
      circleEx(ctx, sx, sy, 25.5, capFill, capRim, 1.5);

      circleEx(ctx, sx, sy, 18.5, mixHex(pal.stickDishIdle, pal.stickDishActive, t),
        t > 0.02 ? "rgba(255, 255, 255, 0.22)" : pal.stickDishBorder, 1.1);

      label(ctx, name, sx, sy + 0.5, t > 0.45 ? pal.accentInk : pal.labelIdle, 11.5, 650);
    }
    drawStick(163, 150, state.lx, state.ly, g("L3"), "L3");
    drawStick(438, 222, state.rx, state.ry, g("R3"), "R3");

    // Sculpted D-Pad
    const dcx = 242, dcy = 226;
    rounded(ctx, dcx - 11, dcy - 33, 22, 66, 6, pal.dpadCross, pal.dpadCrossBorder, 1.1);
    rounded(ctx, dcx - 33, dcy - 11, 66, 22, 6, pal.dpadCross, pal.dpadCrossBorder, 1.1);
    circleEx(ctx, dcx, dcy, 9, pal.dpadCenter);

    for (const [ox, oy, glyph, name] of [
      [0, -21, "▲", "UP"], [-21, 0, "◀", "LEFT"], [21, 0, "▶", "RIGHT"], [0, 21, "▼", "DOWN"]
    ]) {
      const t = g(name);
      if (t > 0.01) {
        rounded(ctx, dcx + ox - 10, dcy + oy - 10, 20, 20, 5,
          `rgba(${pal.accentRgb}, ${(0.92 * t).toFixed(3)})`);
      }
      label(ctx, glyph, dcx + ox, dcy + oy + 0.5, t > 0.45 ? pal.accentInk : pal.labelDpadIdle, 10, 700);
    }

    // Face buttons (A, B, X, Y) with crisp jewel styling
    for (const [bx, by, name, tint] of pal.faceColors) {
      const t = g(name);
      if (t > 0.01) {
        ctx.save();
        ctx.globalAlpha = 0.24 * t;
        circleEx(ctx, bx, by, 24.5, tint);
        ctx.restore();
      }
      circleEx(ctx, bx, by, 17, mixHex(pal.faceIdle, tint, t), tint, 1.35 + t * 0.9);
      label(ctx, name, bx, by + 0.8, t > 0.45 ? pal.facePressedInk : tint, 15.5, 700);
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
    const k = 0.62 + 0.46 * clamp(nDotL * 0.5 + 0.5, 0, 1);
    return `rgb(${Math.min(255, Math.round(rgb[0] * k))},${Math.min(255, Math.round(rgb[1] * k))},${Math.min(255, Math.round(rgb[2] * k))})`;
  }

  function imu(canvas, quat, dims) {
    const target = prepareCanvas(canvas, dims);
    if (!target) return;
    const { ctx, width, height } = target;
    const pal = getPalette();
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

    // Minimalist reference studio floor grid
    for (let i = -3; i <= 3; i++) {
      const col = i === 0 ? pal.gridMajor : pal.gridMinor;
      line([i, -3, -1.15], [i, 3, -1.15], col, 1);
      line([-3, i, -1.15], [3, i, -1.15], col, 1);
    }
    line([0, 0, -1.15], [3.15, 0, -1.15], pal.gridX, 1.5);
    line([0, 0, -1.15], [0, 3.15, -1.15], pal.gridY, 1.5);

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

    // Precision PCB + MCU package + 4 gold header pads
    box(-1.5, 1.5, -1.05, 1.05, -0.2, 0.1, pal.pcbRgb, pal.pcbOutline);
    box(-0.42, 0.48, -0.4, 0.4, 0.105, 0.25, pal.mcuRgb, pal.mcuOutline);
    for (let i = 0; i < 4; i++) {
      const x = -0.98 + i * 0.58;
      box(x, x + 0.2, -0.88, -0.62, 0.105, 0.14, pal.pinRgb, pal.pinOutline);
    }

    faces.sort((a, b) => a.distance - b.distance);
    ctx.save();
    if (!quat) ctx.globalAlpha = 0.38;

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

    for (const [name, vec, color] of pal.axisColors) {
      const start = transform([0, 0, 0.26]);
      const end = transform([vec[0], vec[1], vec[2] + 0.26]);
      line(start, end, color, 2.0);
      const [x, y] = project(end);
      circleEx(ctx, x, y, 3.2, color);
      label(ctx, name, x + 10, y - 9, color, 12.5, 700);
    }

    ctx.restore();
  }

  const depthStops = ["#ff4d4f", "#f59e0b", "#14b8a6", "#2563eb", "#1e1b4b"];
  function depthColor(mm, max) {
    const t = Math.max(0, Math.min(4, 4 * mm / max));
    const i = Math.min(3, Math.floor(t));
    return mixHex(depthStops[i], depthStops[i + 1], t - i);
  }

  function tof(canvas, state, options) {
    const target = prepareCanvas(canvas);
    if (!target) return () => -1;
    const { ctx, width, height, dpr } = target;
    ctx.clearRect(0, 0, width, height);
    const grid = state.grid;
    const distances = state.distance_mm;
    if (!state.valid || (grid !== 4 && grid !== 8) || distances?.length !== grid * grid) return () => -1;
    const { mode, max, numbers, selected, azimuth, pitch, levels } = options;
    const dark = isDark();
    const muted = dark ? "rgba(42, 49, 63, 0.72)" : "rgba(220, 227, 236, 0.85)";
    const hatch = dark ? "rgba(148, 163, 184, 0.24)" : "rgba(100, 116, 139, 0.24)";
    const axisInk = dark ? "rgba(148, 163, 184, 0.62)" : "rgba(71, 85, 105, 0.58)";
    const bezelFill = dark ? "rgba(255, 255, 255, 0.025)" : "rgba(15, 23, 42, 0.025)";
    const bezelStroke = dark ? "rgba(255, 255, 255, 0.09)" : "rgba(15, 23, 42, 0.08)";
    const valid = i => (state.status[i] === 5 || state.status[i] === 9) && distances[i] >= 0;
    const minimum = distances.findIndex((mm, i) => valid(i) && mm === state.min_mm);
    const paths = [];

    function shape(points) {
      const polygon = new Path2D();
      polygon.moveTo(...points[0]);
      for (const point of points.slice(1)) polygon.lineTo(...point);
      polygon.closePath();
      return polygon;
    }

    function face(path, fill) {
      ctx.fillStyle = fill;
      ctx.fill(path);
    }

    function highlight(path, i) {
      if (i !== selected && i !== minimum) return;
      ctx.save();
      ctx.strokeStyle = i === minimum ? "#fbbf24" : (dark ? "#7dd3fc" : "#ffffff");
      ctx.shadowColor = i === minimum ? "rgba(251, 191, 36, 0.75)" : "rgba(56, 189, 248, 0.65)";
      ctx.shadowBlur = i === minimum ? 10 : 7;
      ctx.lineWidth = i === selected ? 2.4 : 2.0;
      ctx.stroke(path);
      ctx.restore();
    }

    if (mode === "2d") {
      const axisPad = 20;
      const cell = (Math.min(width - axisPad - 14, height - axisPad - 14)) / grid;
      if (cell <= 0) return () => -1;
      const total = grid * cell;
      const left = (width - total) / 2 + axisPad * 0.35;
      const top = (height - total) / 2 + axisPad * 0.35;
      const gap = cell > 35 ? 4 : 2.5;

      // Subtle optical array bezel
      rounded(ctx, left - 6, top - 6, total + 12, total + 12, 14, bezelFill, bezelStroke, 1);

      // Row/column coordinate indices
      const idxSize = Math.max(9.5, Math.min(11, cell * 0.25));
      for (let c = 0; c < grid; c++) {
        label(ctx, String(c + 1), left + (c + 0.5) * cell, top - 13, axisInk, idxSize, 600);
        label(ctx, String(c + 1), left - 14, top + (c + 0.5) * cell, axisInk, idxSize, 600);
      }

      for (let i = 0; i < distances.length; ++i) {
        const x = left + (i % grid) * cell + gap / 2;
        const y = top + Math.floor(i / grid) * cell + gap / 2;
        const size = cell - gap;
        const radius = Math.min(8, size / 4);
        const square = new Path2D();
        square.roundRect(x, y, size, size, radius);
        const isOk = valid(i);
        const baseFill = isOk ? depthColor(distances[i], max) : muted;
        face(square, baseFill);
        paths.push({ i, paths: [square] });

        if (isOk) {
          // Top specular sheen for tactile optical lens feel
          const sheen = ctx.createLinearGradient(x, y, x, y + size);
          sheen.addColorStop(0, "rgba(255, 255, 255, 0.22)");
          sheen.addColorStop(0.55, "rgba(255, 255, 255, 0.0)");
          sheen.addColorStop(1, "rgba(0, 0, 0, 0.10)");
          face(square, sheen);
        }

        if (!isOk) {
          ctx.save();
          ctx.clip(square);
          ctx.strokeStyle = hatch;
          ctx.lineWidth = 1;
          ctx.beginPath();
          for (let offset = -size; offset < size; offset += 6) {
            ctx.moveTo(x + offset, y + size);
            ctx.lineTo(x + offset + size, y);
          }
          ctx.stroke();
          ctx.restore();
        } else if (numbers) {
          ctx.save();
          ctx.shadowColor = "rgba(0, 0, 0, 0.42)";
          ctx.shadowBlur = 3;
          label(ctx, String(distances[i]), x + size / 2, y + size / 2 + (i === minimum && size >= 24 ? 5 : 0),
            "#ffffff", Math.min(13, size * 0.28), 700);
          ctx.restore();
        }
        highlight(square, i);
        if (i === minimum && size >= 24) {
          ctx.save();
          ctx.shadowColor = "rgba(0, 0, 0, 0.45)";
          ctx.shadowBlur = 3;
          label(ctx, "MIN", x + size / 2, y + (numbers ? 8.5 : size / 2), "#fef3c7", 8.5, 800);
          ctx.restore();
        }
      }
    } else {
      const scale = Math.min((width - 36) / (grid * 1.48), (height - 40) / (grid * 1.48 + 3.85));
      const cos = Math.cos(azimuth), sin = Math.sin(azimuth);
      const depth = (x, y) => x * sin + y * cos;
      const project = (x, y, z) => [
        width / 2 + (x * cos - y * sin) * scale,
        height * 0.59 + (depth(x, y) * Math.sin(pitch) - z * Math.cos(pitch)) * scale
      ];

      // Studio reference stage plate under the 3D array
      const halfSpan = grid / 2 + 0.16;
      const plate = shape([
        project(-halfSpan, -halfSpan, -0.02),
        project(halfSpan, -halfSpan, -0.02),
        project(halfSpan, halfSpan, -0.02),
        project(-halfSpan, halfSpan, -0.02)
      ]);
      face(plate, bezelFill);
      ctx.strokeStyle = bezelStroke;
      ctx.lineWidth = 1;
      ctx.stroke(plate);

      // Subtle floor grid lines
      ctx.beginPath();
      for (let g = 0; g <= grid; g++) {
        const c = g - grid / 2;
        const [ax, ay] = project(c, -grid / 2, -0.01);
        const [bx, by] = project(c, grid / 2, -0.01);
        ctx.moveTo(ax, ay);
        ctx.lineTo(bx, by);
        const [cx2, cy2] = project(-grid / 2, c, -0.01);
        const [dx2, dy2] = project(grid / 2, c, -0.01);
        ctx.moveTo(cx2, cy2);
        ctx.lineTo(dx2, dy2);
      }
      ctx.strokeStyle = dark ? "rgba(255, 255, 255, 0.05)" : "rgba(15, 23, 42, 0.055)";
      ctx.lineWidth = 0.8;
      ctx.stroke();

      const ordered = distances.map((_, i) => {
        const x = i % grid - (grid - 1) / 2, y = Math.floor(i / grid) - (grid - 1) / 2;
        return { i, x, y, depth: depth(x, y) };
      }).sort((a, b) => a.depth - b.depth);

      for (const { i, x, y } of ordered) {
        const isOk = valid(i);
        const z = isOk ? levels[i] : 0.045;
        const corners = [[x - 0.42, y - 0.42], [x + 0.42, y - 0.42],
          [x + 0.42, y + 0.42], [x - 0.42, y + 0.42]];
        const floor = corners.map(([u, v]) => project(u, v, 0));
        const roof = corners.map(([u, v]) => project(u, v, z));
        const color = isOk ? depthColor(distances[i], max) : muted;
        const visible = [];
        for (let side = 0; side < 4; ++side) {
          const next = (side + 1) % 4;
          const normal = [[0, -1], [1, 0], [0, 1], [-1, 0]][side];
          if (depth(...normal) <= 0) continue;
          const wall = shape([floor[side], floor[next], roof[next], roof[side]]);
          face(wall, color);
          face(wall, side % 2 ? "rgba(12, 18, 30, 0.28)" : "rgba(12, 18, 30, 0.46)");
          ctx.strokeStyle = dark ? "rgba(255, 255, 255, 0.06)" : "rgba(15, 23, 42, 0.08)";
          ctx.lineWidth = 0.65;
          ctx.stroke(wall);
          visible.push(wall);
        }
        const top = shape(roof);
        face(top, color);
        if (isOk) {
          face(top, "rgba(255, 255, 255, 0.14)");
        }
        ctx.strokeStyle = dark ? "rgba(255, 255, 255, 0.14)" : "rgba(255, 255, 255, 0.35)";
        ctx.lineWidth = 0.75;
        ctx.stroke(top);
        highlight(top, i);
        visible.push(top);
        paths.push({ i, paths: visible });
      }
    }
    return (x, y) => {
      // Canvas paths are tested in backing-store coordinates.
      for (let index = paths.length - 1; index >= 0; --index) {
        if (paths[index].paths.some(path => ctx.isPointInPath(path, x * dpr, y * dpr))) return paths[index].i;
      }
      return -1;
    };
  }

  return { gamepad, imu, tof, toQuaternion, slerpQuat, quatDelta, euler };
})();
globalThis.scenes = scenes;
