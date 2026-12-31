// A camera as single pictures, the next one as soon as the last is there. That is a few a second at best, and it works
// the same for all of the printers.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h;
  var NEXT_AFTER_MS = 400;
  var RETRY_AFTER_MS = 4000;

  function Camera(printer) {
    var self = this;
    this.printer = printer;
    this.image = h('img', { alt: 'Camera', hidden: true });
    this.note = h('p', { role: 'status' }, 'Opening the camera');
    this.node = h('div', { 'class': 'camera' }, this.image, this.note);
    this.url = '';
    this.stopped = false;
    this.wake = function () { if (!document.hidden) self.next(0); };
    document.addEventListener('visibilitychange', this.wake);
    this.take();
  }

  Camera.prototype.next = function (wait) {
    var self = this;
    clearTimeout(this.timer);
    this.timer = setTimeout(function () { self.take(); }, wait);
  };

  Camera.prototype.take = function () {
    // Not in his pocket: it would keep the printer's camera and the phone's battery busy.
    if (this.stopped || this.asking || document.hidden) return;
    var self = this;
    this.asking = true;
    Fleet.api.picture('/api/camera', { printer: this.printer }).then(function (url) {
      if (self.stopped) { URL.revokeObjectURL(url); return; }
      var old = self.url;
      self.url = url;
      self.image.onload = function () { if (old) URL.revokeObjectURL(old); };
      self.image.src = url;
      dom.setHidden(self.image, false);
      dom.setHidden(self.note, true);
      self.next(NEXT_AFTER_MS);
    }, function (problem) {
      // The last picture stays, with a word that it is old.
      dom.setText(self.note, problem.message);
      dom.setHidden(self.note, false);
      self.next(RETRY_AFTER_MS);
    }).finally(function () { self.asking = false; });
  };

  Camera.prototype.stop = function () {
    this.stopped = true;
    clearTimeout(this.timer);
    document.removeEventListener('visibilitychange', this.wake);
    if (this.url) URL.revokeObjectURL(this.url);
  };

  Fleet.Camera = Camera;
})(window.Fleet);
