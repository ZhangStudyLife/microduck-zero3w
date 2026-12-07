"use strict";

function createDuckViewer(canvas, model, bytes, onPick) {
  const gl = canvas.getContext("webgl2", { alpha: false, antialias: true });
  if (!gl) throw new Error("WebGL2 不可用");
  const vertex = `#version 300 es
    layout(location=0) in vec3 point;
    layout(location=1) in vec3 normal;
    layout(location=2) in mat4 world;
    layout(location=6) in vec4 color;
    layout(location=7) in vec2 instance;
    uniform mat4 camera;
    uniform vec3 center, extent;
    uniform int pass;
    out vec3 pos, norm;
    flat out vec4 tint;
    flat out float pickId;
    void main() {
      vec3 flip = vec3(instance.x, 1., 1.);
      tint = color; pickId = instance.y;
      pos = pass == 1 ? point : (world * vec4((point * extent + center) * flip, 1.)).xyz;
      norm = mat3(world) * (normal * flip);
      gl_Position = camera * vec4(pos, 1.);
    }`;
  const fragment = `#version 300 es
    precision highp float;
    precision highp int;
    in vec3 pos, norm;
    uniform vec3 eye;
    flat in vec4 tint;
    flat in float pickId;
    uniform float selected;
    uniform int pass;
    out vec4 pixel;
    void main() {
      if (pass == 2) { pixel = vec4(pickId / 255., 0., 0., 1.); return; }
      if (pass == 1) {
        vec2 cell = pos.xy / .02;
        vec2 edge = abs(fract(cell + .5) - .5) / max(fwidth(cell), vec2(.001));
        float line = (1. - smoothstep(.05, 1., min(edge.x, edge.y))) * (1. - smoothstep(.10, .45, length(pos.xy)));
        pixel = vec4(mix(vec3(.041,.047,.055), vec3(.15,.18,.19), line), 1.);
        return;
      }
      vec3 n = normalize(norm);
      float hemi = mix(.41, .72, n.z * .5 + .5);
      float key = max(0., dot(n, vec3(.44,-.53,.72)));
      float back = max(0., dot(n, vec3(-.70,.56,.44)));
      vec3 lit = tint.rgb * (hemi + .48 * key + .20 * back);
      float rim = 1. - abs(dot(n, normalize(eye - pos)));
      float highlight = pickId > 0. && pickId == selected ? .06 + .78 * smoothstep(.44,1.,rim) : 0.;
      pixel = vec4(mix(lit, vec3(.23,.89,.68), highlight), tint.a);
    }`;
  const program = gl.createProgram();
  function attach(type, source) {
    const shader = gl.createShader(type);
    gl.shaderSource(shader, source);
    gl.compileShader(shader);
    if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(shader));
    gl.attachShader(program, shader);
    gl.deleteShader(shader);
  }
  attach(gl.VERTEX_SHADER, vertex);
  attach(gl.FRAGMENT_SHADER, fragment);
  gl.linkProgram(program);
  if (!gl.getProgramParameter(program, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(program));
  const u = {};
  for (const name of ["camera","center","extent","pass","selected","eye"])
    u[name] = gl.getUniformLocation(program, name);
  gl.useProgram(program);
  gl.enable(gl.DEPTH_TEST);
  gl.disable(gl.DITHER);
  // WebGL 的索引和顶点缓冲有不同的绑定类型。两段分别上传，所有实例共享。
  const attributes = gl.createBuffer(), indices = gl.createBuffer();
  const indexStart = model.meshes[0].indices;
  gl.bindBuffer(gl.ARRAY_BUFFER, attributes);
  gl.bufferData(gl.ARRAY_BUFFER, new Uint8Array(bytes, 0, indexStart), gl.STATIC_DRAW);
  gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, indices);
  gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint16Array(bytes, indexStart), gl.STATIC_DRAW);
  const instances = [];
  for (const body of model.bodies)
    for (const geom of body.geoms) instances.push({body, geom});
  instances.sort((a,b) => a.geom.mesh-b.geom.mesh);
  const matrices = new Float32Array(instances.length*16), materials = new Float32Array(instances.length*6);
  const transforms = gl.createBuffer(), colors = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, transforms);
  gl.bufferData(gl.ARRAY_BUFFER, matrices.byteLength, gl.DYNAMIC_DRAW);
  for (let i=0; i<instances.length; ++i) {
    const item=instances[i], g=item.geom, mesh=model.meshes[g.mesh];
    item.world=matrices.subarray(i*16,i*16+16);
    materials.set(g.rgba,i*6);
    materials[i*6+4]=g.mirror ? -1 : 1;
    materials[i*6+5]=item.body.joint ? item.body.joint.id+1 : 0;
    if (mesh.first === undefined) { mesh.first=i; mesh.instances=0; }
    ++mesh.instances;
  }
  gl.bindBuffer(gl.ARRAY_BUFFER, colors);
  gl.bufferData(gl.ARRAY_BUFFER, materials, gl.STATIC_DRAW);
  function attribute(slot, size, type, normalized, stride, offset, divisor) {
    gl.enableVertexAttribArray(slot);
    gl.vertexAttribPointer(slot,size,type,normalized,stride,offset);
    gl.vertexAttribDivisor(slot,divisor);
  }
  for (const mesh of model.meshes) {
    mesh.vao = gl.createVertexArray();
    gl.bindVertexArray(mesh.vao);
    gl.bindBuffer(gl.ARRAY_BUFFER, attributes);
    attribute(0,3,gl.SHORT,true,0,mesh.positions,0);
    attribute(1,3,gl.BYTE,true,0,mesh.normals,0);
    gl.bindBuffer(gl.ARRAY_BUFFER, transforms);
    for (let k=0; k<4; ++k) attribute(2+k,4,gl.FLOAT,false,64,64*mesh.first+16*k,1);
    gl.bindBuffer(gl.ARRAY_BUFFER, colors);
    attribute(6,4,gl.FLOAT,false,24,24*mesh.first,1);
    attribute(7,2,gl.FLOAT,false,24,24*mesh.first+16,1);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, indices);
    mesh.offset = mesh.indices - indexStart;
    mesh.center = new Float32Array(mesh.center);
    mesh.extent = new Float32Array(mesh.extent);
  }
  const grid = gl.createVertexArray();
  gl.bindVertexArray(grid);
  gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
  gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-2,-2,0, 2,-2,0, -2,2,0, 2,2,0]), gl.STATIC_DRAW);
  gl.enableVertexAttribArray(0);
  gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);

  // 单像素拾取，共用相机、深度测试和完整装配的三角形。
  const pickBuffer = gl.createFramebuffer(), pixel = new Uint8Array(4);
  gl.bindFramebuffer(gl.FRAMEBUFFER, pickBuffer);
  for (const [attachment, format] of [[gl.COLOR_ATTACHMENT0, gl.RGBA8], [gl.DEPTH_ATTACHMENT, gl.DEPTH_COMPONENT16]]) {
    const part = gl.createRenderbuffer();
    gl.bindRenderbuffer(gl.RENDERBUFFER, part);
    gl.renderbufferStorage(gl.RENDERBUFFER, format, 1, 1);
    gl.framebufferRenderbuffer(gl.FRAMEBUFFER, attachment, gl.RENDERBUFFER, part);
  }
  gl.bindFramebuffer(gl.FRAMEBUFFER, null);

  const matrix = () => new Float32Array(16);
  const zero = [0,0,0], rootPos = model.stand.slice(0,3), standQ = model.stand.slice(3,7);
  const rootQ = new Float64Array(standQ), hingeQ = new Float64Array(4);
  const hinge = matrix(), local = matrix(), camera = matrix(), view = matrix(), proj = matrix();
  function pose(m, p, q) {
    const w=q[0], x=q[1], y=q[2], z=q[3];
    m[0]=1-2*(y*y+z*z); m[1]=2*(x*y+w*z); m[2]=2*(x*z-w*y); m[3]=0;
    m[4]=2*(x*y-w*z); m[5]=1-2*(x*x+z*z); m[6]=2*(y*z+w*x); m[7]=0;
    m[8]=2*(x*z+w*y); m[9]=2*(y*z-w*x); m[10]=1-2*(x*x+y*y); m[11]=0;
    m[12]=p[0]; m[13]=p[1]; m[14]=p[2]; m[15]=1;
  }
  function multiply(out, a, b) {
    for (let col=0; col<16; col+=4) {
      const x=b[col], y=b[col+1], z=b[col+2], w=b[col+3];
      for (let row=0; row<4; ++row) out[col+row]=a[row]*x+a[row+4]*y+a[row+8]*z+a[row+12]*w;
    }
  }
  const bodies = model.bodies, radians = Math.PI / 180, angles = new Float64Array(10);
  let qpos = 7;
  for (const body of bodies) {
    body.base = matrix(); body.world = matrix();
    pose(body.base, body.pos, body.quat);
    if (body.joint) angles[body.joint.id] = model.stand[qpos++] / radians;
    for (const geom of body.geoms) {
      geom.local = matrix();
      pose(geom.local, geom.pos, geom.quat);
    }
  }
  function kinematics() {
    pose(bodies[0].world, rootPos, rootQ);
    for (let i=1; i<bodies.length; ++i) {
      const b=bodies[i], j=b.joint, half=angles[j.id]*radians*.5, s=Math.sin(half);
      hingeQ[0]=Math.cos(half);
      for (let k=0; k<3; ++k) hingeQ[k+1]=j.axis[k]*s;
      pose(hinge, zero, hingeQ);
      for (let k=0; k<3; ++k)
        hinge[12+k]=j.pos[k]-hinge[k]*j.pos[0]-hinge[k+4]*j.pos[1]-hinge[k+8]*j.pos[2];
      multiply(local, b.base, hinge);
      multiply(b.world, bodies[b.parent].world, local);
    }
    for (let i=0; i<instances.length; ++i) {
      const item=instances[i];
      multiply(item.world, item.body.world, item.geom.local);
    }
    gl.bindBuffer(gl.ARRAY_BUFFER, transforms);
    gl.bufferSubData(gl.ARRAY_BUFFER, 0, matrices);
  }
  let az, el, radius, cx, cy, cz, frame=0, visible=false, selected=-1, pickX=-1, pickY;
  function redraw() { if (visible && !frame) frame=requestAnimationFrame(draw); }
  function reset() { az=-.66; el=.25; radius=.40; cx=0; cy=0; cz=.086; redraw(); }
  function setupCamera(w, h) {
    const ca=Math.cos(az), sa=Math.sin(az), ce=Math.cos(el), se=Math.sin(el);
    const ex=cx+radius*ce*ca, ey=cy+radius*ce*sa, ez=cz+radius*se;
    view[0]=-sa; view[4]=ca; view[8]=0; view[12]=sa*ex-ca*ey;
    view[1]=-ca*se; view[5]=-sa*se; view[9]=ce; view[13]=se*(ca*ex+sa*ey)-ce*ez;
    view[2]=ce*ca; view[6]=ce*sa; view[10]=se; view[14]=-ce*(ca*ex+sa*ey)-se*ez; view[15]=1;
    const f=3.05;
    proj[0]=f*h/w; proj[5]=f; proj[10]=-1.004; proj[11]=-1; proj[14]=-.01603;
    multiply(camera, proj, view);
    gl.uniformMatrix4fv(u.camera, false, camera); gl.uniform3f(u.eye, ex, ey, ez);
  }
  function robot(pass) {
    gl.uniform1i(u.pass, pass);
    gl.uniform1f(u.selected,selected+1);
    for (let i=0; i<model.meshes.length; ++i) {
      const mesh=model.meshes[i];
      gl.uniform3fv(u.center,mesh.center); gl.uniform3fv(u.extent,mesh.extent);
      gl.bindVertexArray(mesh.vao);
      gl.drawElementsInstanced(gl.TRIANGLES,mesh.count,gl.UNSIGNED_SHORT,mesh.offset,mesh.instances);
    }
  }
  function draw() {
    frame=0;
    const w=Math.round(canvas.clientWidth*devicePixelRatio), h=Math.round(canvas.clientHeight*devicePixelRatio);
    if (!w || !h) return;
    if (canvas.width!==w || canvas.height!==h) { canvas.width=w; canvas.height=h; }
    setupCamera(w,h); kinematics();
    if (pickX>=0) {
      gl.bindFramebuffer(gl.FRAMEBUFFER,pickBuffer);
      gl.viewport(-Math.floor(pickX*w), -Math.min(h-1,Math.floor(pickY*h)), w,h);
      gl.clearColor(0,0,0,1); gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
      robot(2); gl.readPixels(0,0,1,1,gl.RGBA,gl.UNSIGNED_BYTE,pixel);
      pickX=-1; gl.bindFramebuffer(gl.FRAMEBUFFER,null);
      if (pixel[0]) onPick(pixel[0]-1);
    }
    gl.viewport(0,0,w,h); gl.clearColor(.041,.047,.055,1); gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.uniform1i(u.pass,1); gl.bindVertexArray(grid); gl.drawArrays(gl.TRIANGLE_STRIP,0,4);
    robot(0);
  }
  let drag=null;
  canvas.oncontextmenu = event => event.preventDefault();
  canvas.onpointerdown = e => {
    if (e.button!==0 && e.button!==2) return;
    canvas.setPointerCapture(e.pointerId);
    drag={id:e.pointerId,x:e.clientX,y:e.clientY,startX:e.clientX,startY:e.clientY,pan:e.button===2||e.shiftKey,moved:false};
  };
  canvas.onpointermove = e => {
    if (!drag || drag.id!==e.pointerId) return;
    if (!drag.moved && Math.hypot(e.clientX-drag.startX,e.clientY-drag.startY)<3) return;
    drag.moved=true;
    const dx=e.clientX-drag.x, dy=e.clientY-drag.y;
    drag.x=e.clientX; drag.y=e.clientY;
    if (drag.pan) {
      const scale=2*radius/(3.05*canvas.clientHeight);
      cx+=(Math.sin(az)*dx-Math.cos(az)*Math.sin(el)*dy)*scale;
      cy+=(-Math.cos(az)*dx-Math.sin(az)*Math.sin(el)*dy)*scale;
      cz+=Math.cos(el)*dy*scale;
    } else { az-=dx*.008; el=Math.max(-1.48,Math.min(1.48,el+dy*.008)); }
    redraw();
  };
  canvas.onpointerup = e => {
    if (!drag || drag.id!==e.pointerId) return;
    if (!drag.moved && !drag.pan) {
      const r=canvas.getBoundingClientRect();
      pickX=(e.clientX-r.left)/r.width; pickY=(r.bottom-e.clientY)/r.height; redraw();
    }
    drag=null;
  };
  canvas.onlostpointercapture = () => { drag=null; };
  canvas.ondblclick = reset;
  canvas.addEventListener("wheel", e => {
    e.preventDefault();
    radius=Math.max(.12, Math.min(1.6, radius*Math.exp(e.deltaY*(e.deltaMode ? .04 : .001))));
    redraw();
  }, {passive:false});
  new ResizeObserver(redraw).observe(canvas);
  reset();
  return {
    reset,
    show(on) { visible=on; if (on) redraw(); else { cancelAnimationFrame(frame); frame=0; } },
    select(id) { if (selected!==id) { selected=id; redraw(); } },
    angle(id,deg) { if (angles[id]!==deg) { angles[id]=deg; redraw(); } },
    torso(q) {
      const k=q ? Math.SQRT1_2/Math.hypot(q[0],q[1],q[2],q[3]) : 1;
      const w=q ? (q[0]-q[3])*k : standQ[0], x=q ? (q[1]+q[2])*k : standQ[1];
      const y=q ? (q[2]-q[1])*k : standQ[2], z=q ? (q[3]+q[0])*k : standQ[3];
      if (rootQ[0]===w && rootQ[1]===x && rootQ[2]===y && rootQ[3]===z) return;
      rootQ[0]=w; rootQ[1]=x; rootQ[2]=y; rootQ[3]=z; redraw();
    }
  };
}
