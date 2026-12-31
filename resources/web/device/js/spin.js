// Swaps the picture on the bed for the print in 3D and back. The shape is a few MB, so it is loaded when he
// asks for it and thrown away as soon as nobody looks.
(function (Device) {
  'use strict';

  var Home = window.Home, dom = window.Fleet.dom, h = dom.h;

  var FINE = 0.22, STRONG = 0.45; // how much the lines on the bed stand out, as in stage.css

  // The theme's colours come as color-mix() and the like, only a canvas turns all of them into numbers.
  function mixed(base, over, strength) {
    var dot = document.createElement('canvas');
    dot.width = dot.height = 1;
    var draw = dot.getContext('2d');
    draw.fillStyle = base;
    draw.fillRect(0, 0, 1, 1);
    draw.globalAlpha = strength;
    draw.fillStyle = over;
    draw.fillRect(0, 0, 1, 1);
    return '#' + Array.from(draw.getImageData(0, 0, 1, 1).data.slice(0, 3)).map(function (x) { return (x + 256).toString(16).slice(1); }).join('');
  }

  function colorsOf(scene) {
    var look = getComputedStyle(scene.plate), plate = look.fill, accent = look.stroke;
    return { plate: mixed(plate, accent, 0), fine: mixed(plate, accent, FINE), strong: mixed(plate, accent, STRONG), accent: mixed(accent, accent, 0) };
  }

  function bytesOf(text) {
    var raw = atob(text), bytes = new Uint8Array(raw.length);
    for (var i = 0; i < raw.length; i++) bytes[i] = raw.charCodeAt(i);
    return bytes.buffer;
  }

  // Nothing but a script can be read from file://, so the shape file is one that calls Home.shapeArrived.
  // `done` gets null when there is none. Calling what this returns drops it.
  function load(url, done) {
    var script = h('script', { src: url }), arrived = null;
    function finish() {
      var got = arrived;
      script.remove();
      arrived = Home.shapeArrived = null;
      if (done) done(got);
    }
    Home.shapeArrived = function (shape, text) { arrived = { shape: shape, bytes: bytesOf(text) }; };
    script.addEventListener('load', finish);
    script.addEventListener('error', finish);
    document.head.appendChild(script);
    return function () { done = null; };
  }

  // `area` is what the picture is in, `changed` hears when it opened or closed.
  function Spin(area, scene, changed) {
    this.area = area;
    this.scene = scene;
    this.changed = changed;
    this.url = '';
    this.model = null;
    this.drop = null;
    this.failed = '';
  }

  // `url` is empty when this print has no shape. `printed` from 0 to 1.
  Spin.prototype.update = function (url, printed, layers) {
    this.printed = printed;
    this.layers = layers;
    if (url !== this.url) {
      var open = this.isOpen();
      this.close();
      this.url = url;
      if (open && url) this.open(); // the next print started while he was watching
    }
    this.show();
  };

  Spin.prototype.isOpen = function () { return !!(this.model || this.drop); };
  Spin.prototype.isPossible = function () { return !!this.url && this.failed !== this.url; };

  Spin.prototype.show = function () {
    if (!this.model) return;
    var height = this.model.shape.height;
    this.model.show(this.printed >= 1 ? height : this.printed * height, this.layers > 0 ? height / this.layers : 0);
  };

  Spin.prototype.open = function () {
    var self = this, url = this.url;
    if (!this.isPossible() || this.isOpen()) return;
    this.drop = load(url, function (got) {
      self.drop = null;
      try {
        if (!got) throw new Error('the shape file is missing');
        self.model = new Home.LiveModel(got.shape, got.bytes, colorsOf(self.scene));
        self.area.appendChild(self.model.node);
        self.area.dataset.live = '';
        self.show();
      } catch (e) {
        console.warn('device: no 3D view', e); // the picture is still there
        self.failed = url;
      }
      self.changed();
    });
    this.changed();
  };

  Spin.prototype.close = function () {
    if (!this.isOpen()) return;
    if (this.drop) this.drop();
    if (this.model) this.model.destroy();
    this.drop = this.model = null;
    delete this.area.dataset.live;
    this.changed();
  };

  Spin.prototype.destroy = function () {
    this.changed = function () {};
    this.close();
  };

  Device.Spin = Spin;
})(window.Device);
