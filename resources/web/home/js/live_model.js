// A print the way it stands on the bed right now, to turn around. Below the current layer it is solid,
// what is still to come is only there as thin layer lines. Plain WebGL without a library, and it draws
// only when something changed, so an open view costs nothing while he looks at it.
window.Home = window.Home || {};

(function (Home) {
  'use strict';

  // Where PlateCamera in PlatePicture.cpp stands, so the 3D view starts as the picture it replaces.
  var YAW = 28 * Math.PI / 180, PITCH = 37 * Math.PI / 180, DISTANCE = 3.2, MARGIN = 0.03, ASPECT = 480 / 640;
  var LOW = 0.02, HIGH = Math.PI / 2 - 0.02;
  var TURN = 0.008;          // radians per pixel dragged
  var MAX_ZOOM = 12;
  var MAX_SHARPNESS = 2;     // more pixels than this nobody sees, the graphics card does
  var GRID = 10, STRONG_EACH = 5;

  var VERTEX = `#version 300 es
    uniform vec3 eye, right, up, forward;
    uniform vec4 fit;      // scale x, scale y, shift x, shift y
    uniform vec2 range;    // nearest and furthest
    uniform float unit;
    uniform vec3 light;
    uniform bool flat_shadow;
    in vec3 point;
    out vec3 at;
    void main() {
      at = point * unit;
      vec3 spot = flat_shadow ? at - light * (at.z / light.z) : at;
      vec3 from = spot - eye;
      float away = dot(from, forward);
      gl_Position = vec4(dot(from, right) * fit.x + fit.z * away, dot(from, up) * fit.y + fit.w * away,
        (away * (range.x + range.y) - 2.0 * range.x * range.y) / (range.y - range.x), away);
    }`;

  var FRAGMENT = `#version 300 es
    precision highp float;
    uniform vec3 eye, color, accent, light;
    uniform float done, layer, gap, glow; // glow: 0 once there is no current layer any more
    uniform int what;      // 0 printed, 1 only the depth of the rest, 2 lines of the rest, 3 one colour, 4 shadow
    uniform vec2 bed;
    in vec3 at;
    out vec4 result;
    void main() {
      if (what == 3) { result = vec4(color, 1.0); return; }
      if (what == 0 || what == 4) { if (at.z > done) discard; } else if (at.z <= done) discard;
      if (what == 1) { result = vec4(0.0); return; }
      if (what == 4) {
        vec2 spot = (at - light * (at.z / light.z)).xy;
        if (any(lessThan(spot, vec2(0.0))) || any(greaterThan(spot, bed))) discard;
        result = vec4(0.0, 0.0, 0.0, 0.33);
        return;
      }
      vec3 normal = normalize(cross(dFdx(at), dFdy(at)));
      if (dot(normal, eye - at) < 0.0) normal = -normal;
      float step_size = max(fwidth(at.z), 1e-5);
      if (what == 2) {
        // Lines at fixed heights that stay about a pixel wide however close he is.
        float off = abs(fract(at.z / gap + 0.5) - 0.5) * gap / step_size;
        float line = 1.0 - smoothstep(0.35, 1.15, off);
        if (abs(normal.z) > 0.9) line = 0.0;
        if (line < 0.02) discard;
        result = vec4(mix(color, vec3(0.95, 0.88, 0.88), 0.42), line * 0.62);
        return;
      }
      // Looking into the shell means looking at the cut, and that is the top layer.
      bool cut = !gl_FrontFacing;
      if (cut) normal = vec3(0.0, 0.0, 1.0);
      float bright = 0.5 + 0.5 * max(0.0, dot(normal, light)) + 0.12 * max(0.0, dot(normal, vec3(0.93, 0.12, 0.35)));
      vec3 seen = max(color, vec3(0.17)); // black filament has no shape left otherwise
      vec3 shown = seen * bright + 0.05 * pow(max(0.0, dot(normal, normalize(light + normalize(eye - at)))), 18.0);
      if (!cut) {
        // Grooves between the layers, gone before they would flicker.
        float groove = abs(fract(at.z / layer) - 0.5) * 2.0;
        shown *= 1.0 - 0.3 * smoothstep(0.55, 1.0, groove) * (1.0 - smoothstep(0.25, 0.6, step_size / layer));
      }
      float fresh = smoothstep(done - max(layer * 2.0, step_size * 2.5), done, at.z);
      if (cut) fresh = 0.35;
      result = vec4(mix(shown, accent, fresh * glow), 1.0);
    }`;

  function dot(a, b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
  function cross(a, b) { return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]; }
  function scaled(a, by) { var long = by / Math.hypot(a[0], a[1], a[2]); return [a[0] * long, a[1] * long, a[2] * long]; }
  function clamp(x, low, high) { return Math.min(high, Math.max(low, x)); }

  var LIGHT = scaled([-0.42, -0.30, 0.86], 1);

  function rgb(hex) { return [1, 3, 5].map(function (at) { return parseInt(hex.substr(at, 2), 16) / 255; }); }

  // Eye and axes for one direction of looking. Always at the middle of the bed.
  function look(bed, height, yaw, pitch) {
    var middle = [bed[0] / 2, bed[1] / 2, 0], far = DISTANCE * Math.max(bed[0], bed[1], height);
    var back = [Math.sin(yaw) * Math.cos(pitch), -Math.cos(yaw) * Math.cos(pitch), Math.sin(pitch)];
    var forward = back.map(function (x) { return -x; });
    var right = scaled(cross(forward, [0, 0, 1]), 1);
    return { eye: middle.map(function (x, i) { return x + back[i] * far; }), forward: forward, right: right, up: cross(right, forward) };
  }

  // How big and where the bed and a full print are on the picture, for the direction it starts in.
  function frame(bed, height) {
    var view = look(bed, height, YAW, PITCH), low = [Infinity, Infinity], high = [-Infinity, -Infinity];
    for (var corner = 0; corner < 8; corner++) {
      var from = [corner & 1 ? bed[0] : 0, corner & 2 ? bed[1] : 0, corner & 4 ? height : 0].map(function (x, i) { return x - view.eye[i]; });
      var away = dot(from, view.forward), spot = [dot(from, view.right) / away, dot(from, view.up) / away];
      for (var i = 0; i < 2; i++) { low[i] = Math.min(low[i], spot[i]); high[i] = Math.max(high[i], spot[i]); }
    }
    return { size: [high[0] - low[0], high[1] - low[1]], middle: [(low[0] + high[0]) / 2, (low[1] + high[1]) / 2] };
  }

  // `shape`: bed, height, unit and parts, with all points (3 x 16 bit) and faces (3 x 32 bit) in one ArrayBuffer.
  // `colors`: plate, line, accent as #rrggbb.
  function LiveModel(shape, data, colors) {
    var canvas = document.createElement('canvas');
    var gl = canvas.getContext('webgl2', { antialias: true, alpha: true, stencil: true, powerPreference: 'low-power' });
    if (!gl) throw new Error('no WebGL here');
    this.node = canvas;
    this.gl = gl;
    this.shape = shape;
    this.colors = colors;
    this.done = shape.height;
    this.layer = 0.2;
    this.start = frame(shape.bed, shape.height);
    this.reset();
    this.build(data);
    this.listen();
  }

  LiveModel.prototype.reset = function () {
    this.yaw = YAW; this.pitch = PITCH; this.zoom = 1; this.shift = [0, 0];
    this.wake();
  };

  LiveModel.prototype.build = function (data) {
    var gl = this.gl, program = gl.createProgram(), self = this;
    [[gl.VERTEX_SHADER, VERTEX], [gl.FRAGMENT_SHADER, FRAGMENT]].forEach(function (kind) {
      var shader = gl.createShader(kind[0]);
      gl.shaderSource(shader, kind[1]);
      gl.compileShader(shader);
      if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(shader));
      gl.attachShader(program, shader);
    });
    gl.bindAttribLocation(program, 0, 'point');
    gl.linkProgram(program);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(program));
    gl.useProgram(program);
    this.at = {};
    for (var i = 0; i < gl.getProgramParameter(program, gl.ACTIVE_UNIFORMS); i++) {
      var name = gl.getActiveUniform(program, i).name;
      this.at[name] = gl.getUniformLocation(program, name);
    }

    var offset = 0;
    this.parts = this.shape.parts.map(function (part) {
      var points = new Uint16Array(data, offset, part.points * 3);
      offset += Math.ceil(points.byteLength / 4) * 4;
      var faces = new Uint32Array(data, offset, part.faces * 3);
      offset += faces.byteLength;
      return self.buffer(points, gl.UNSIGNED_SHORT, faces, rgb(part.color));
    });

    var bed = this.shape.bed, w = bed[0], d = bed[1];
    this.plate = this.buffer(new Float32Array([0, 0, 0, w, 0, 0, w, d, 0, 0, d, 0]), gl.FLOAT, new Uint32Array([0, 1, 2, 0, 2, 3]));
    var fine = [], strong = [];
    for (var x = GRID; x < w; x += GRID) (x / GRID % STRONG_EACH ? fine : strong).push(x, 0, 0, x, d, 0);
    for (var y = GRID; y < d; y += GRID) (y / GRID % STRONG_EACH ? fine : strong).push(0, y, 0, w, y, 0);
    this.fine = this.buffer(new Float32Array(fine), gl.FLOAT);
    this.strong = this.buffer(new Float32Array(strong), gl.FLOAT);
    this.edge = this.buffer(new Float32Array([0, 0, 0, w, 0, 0, w, 0, 0, w, d, 0, w, d, 0, 0, d, 0, 0, d, 0, 0, 0, 0]), gl.FLOAT);
  };

  LiveModel.prototype.buffer = function (points, type, faces, color) {
    var gl = this.gl, array = gl.createVertexArray();
    gl.bindVertexArray(array);
    gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
    gl.bufferData(gl.ARRAY_BUFFER, points, gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 3, type, false, 0, 0);
    if (faces) {
      gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, gl.createBuffer());
      gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, faces, gl.STATIC_DRAW);
    }
    return { array: array, count: faces ? faces.length : points.length / 3, color: color };
  };

  LiveModel.prototype.listen = function () {
    var self = this, canvas = this.node, fingers = new Map(), apart = 0;
    canvas.tabIndex = 0;
    canvas.setAttribute('role', 'img');
    canvas.setAttribute('aria-label', 'The print in 3D. Arrow keys turn it, plus and minus zoom.');
    canvas.style.touchAction = 'none';

    canvas.addEventListener('pointerdown', function (e) {
      canvas.setPointerCapture(e.pointerId);
      fingers.set(e.pointerId, [e.clientX, e.clientY]);
      apart = 0;
      canvas.dataset.held = '';
    });
    canvas.addEventListener('pointermove', function (e) {
      var last = fingers.get(e.pointerId);
      if (!last) return;
      var dx = e.clientX - last[0], dy = e.clientY - last[1];
      fingers.set(e.pointerId, [e.clientX, e.clientY]);
      if (fingers.size === 2) {
        var two = Array.from(fingers.values()), now = Math.hypot(two[0][0] - two[1][0], two[0][1] - two[1][1]);
        if (apart) self.zoomBy(now / apart);
        apart = now;
        self.move(dx / 2, dy / 2);
      } else if (e.buttons & 6 || e.shiftKey) self.move(dx, dy); // right or middle button
      else self.turn(dx, dy);
    });
    function up(e) { fingers.delete(e.pointerId); apart = 0; if (!fingers.size) delete canvas.dataset.held; }
    canvas.addEventListener('pointerup', up);
    canvas.addEventListener('pointercancel', up);
    canvas.addEventListener('contextmenu', function (e) { e.preventDefault(); });
    canvas.addEventListener('dblclick', function () { self.reset(); });
    canvas.addEventListener('wheel', function (e) { e.preventDefault(); self.zoomBy(Math.exp(-e.deltaY * 0.0012)); }, { passive: false });
    canvas.addEventListener('keydown', function (e) {
      var turn = { ArrowLeft: [-20, 0], ArrowRight: [20, 0], ArrowUp: [0, -20], ArrowDown: [0, 20] }[e.key];
      if (turn) self.turn(turn[0], turn[1]);
      else if (e.key === '+' || e.key === '=') self.zoomBy(1.15);
      else if (e.key === '-') self.zoomBy(1 / 1.15);
      else return;
      e.preventDefault();
    });
    this.sizes = new ResizeObserver(function () { self.wake(); });
    this.sizes.observe(canvas);
  };

  LiveModel.prototype.turn = function (dx, dy) {
    this.yaw -= dx * TURN;
    this.pitch = clamp(this.pitch + dy * TURN, LOW, HIGH);
    this.wake();
  };
  LiveModel.prototype.move = function (dx, dy) {
    this.shift[0] += 2 * dx / this.node.clientWidth;
    this.shift[1] -= 2 * dy / this.node.clientHeight;
    this.wake();
  };
  LiveModel.prototype.zoomBy = function (by) {
    var next = clamp(this.zoom * by, 0.6, MAX_ZOOM);
    this.shift = this.shift.map(function (x) { return x * next / this.zoom; }, this); // around the middle of the view
    this.zoom = next;
    this.wake();
  };

  // `height` in mm that is printed, `layer` how thick one is.
  LiveModel.prototype.show = function (height, layer) {
    if (height === this.done && (!layer || layer === this.layer)) return;
    this.done = height;
    this.layer = layer || this.layer;
    this.wake();
  };

  LiveModel.prototype.wake = function () {
    var self = this;
    if (!this.waiting) this.waiting = requestAnimationFrame(function () { self.waiting = 0; self.draw(); });
  };

  LiveModel.prototype.draw = function () {
    var gl = this.gl, at = this.at, canvas = this.node, shape = this.shape;
    var sharp = Math.min(window.devicePixelRatio || 1, MAX_SHARPNESS);
    var w = Math.round(canvas.clientWidth * sharp), h = Math.round(canvas.clientHeight * sharp);
    if (!w || !h || gl.isContextLost()) return;
    if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
    gl.viewport(0, 0, w, h);
    gl.clearColor(0, 0, 0, 0);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT | gl.STENCIL_BUFFER_BIT);

    var view = look(shape.bed, shape.height, this.yaw, this.pitch), size = Math.max(shape.bed[0], shape.bed[1], shape.height);
    var wide = Math.min(w, h / ASPECT); // of the picture, as it fits into this space
    var scale = wide * Math.min((1 - 2 * MARGIN) / this.start.size[0], (ASPECT - 2 * MARGIN) / this.start.size[1]) * 2 * this.zoom;
    var sx = scale / w, sy = scale / h;
    gl.uniform3fv(at.eye, view.eye); gl.uniform3fv(at.right, view.right); gl.uniform3fv(at.up, view.up); gl.uniform3fv(at.forward, view.forward);
    gl.uniform4f(at.fit, sx, sy, this.shift[0] - this.start.middle[0] * sx, this.shift[1] - this.start.middle[1] * sy);
    gl.uniform2f(at.range, size * 1.2, size * 6);
    gl.uniform3fv(at.light, LIGHT); gl.uniform3fv(at.accent, rgb(this.colors.accent)); gl.uniform2fv(at.bed, shape.bed);
    gl.uniform1f(at.done, this.done); gl.uniform1f(at.glow, this.done < shape.height ? 1 : 0); gl.uniform1f(at.layer, this.layer);
    gl.uniform1f(at.gap, shape.height / Math.max(8, Math.min(60, Math.round(shape.height / 4))));
    gl.enable(gl.BLEND);
    gl.blendFuncSeparate(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA, gl.ONE, gl.ONE_MINUS_SRC_ALPHA);

    // The bed never hides anything, seen from above it is always behind.
    gl.disable(gl.DEPTH_TEST);
    gl.uniform1f(at.unit, 1);
    gl.uniform1i(at.what, 3);
    this.put(this.plate, gl.TRIANGLES, rgb(this.colors.plate));
    this.put(this.fine, gl.LINES, rgb(this.colors.fine));
    this.put(this.strong, gl.LINES, rgb(this.colors.strong));
    this.put(this.edge, gl.LINES, rgb(this.colors.accent));

    gl.uniform1f(at.unit, shape.unit);
    // The stencil lets every spot of the bed darken once, however many parts are above it.
    gl.enable(gl.STENCIL_TEST);
    gl.stencilFunc(gl.EQUAL, 0, 255);
    gl.stencilOp(gl.KEEP, gl.KEEP, gl.INCR);
    gl.uniform1i(at.flat_shadow, 1);
    this.all(4);
    gl.uniform1i(at.flat_shadow, 0);
    gl.disable(gl.STENCIL_TEST);

    gl.enable(gl.DEPTH_TEST);
    gl.depthFunc(gl.LEQUAL);
    this.all(0);
    if (this.done < shape.height) {
      gl.colorMask(false, false, false, false);
      this.all(1);
      gl.colorMask(true, true, true, true);
      this.all(2);
    }
  };

  LiveModel.prototype.put = function (thing, kind, color) {
    var gl = this.gl;
    gl.uniform3fv(this.at.color, color);
    gl.bindVertexArray(thing.array);
    if (kind === gl.LINES) gl.drawArrays(kind, 0, thing.count); else gl.drawElements(kind, thing.count, gl.UNSIGNED_INT, 0);
  };
  LiveModel.prototype.all = function (what) {
    this.gl.uniform1i(this.at.what, what);
    this.parts.forEach(function (part) { this.put(part, this.gl.TRIANGLES, part.color); }, this);
  };

  // Gives the graphics memory back right away instead of whenever the browser gets to it.
  LiveModel.prototype.destroy = function () {
    cancelAnimationFrame(this.waiting);
    this.sizes.disconnect();
    var lose = this.gl.getExtension('WEBGL_lose_context');
    if (lose) lose.loseContext();
    this.node.remove();
  };

  Home.LiveModel = LiveModel;
})(window.Home);
