// Pause, resume, cancel and the light of one printer. They show what he asked for until the printer reports it.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom;

  var CONTROL_TIMEOUT_MS = 20000; // a K2 can take a while to act on a pause
  var LIGHT_TIMEOUT_MS = 8000;
  var PLATE_TIMEOUT_MS = 12000;

  function JobButtons(id) {
    var self = this;
    this.id = id;
    this.pause = dom.button('Pause', 'pause', function () { self.control('pause'); });
    this.resume = dom.button('Resume', 'play', function () { self.control('resume'); }, 'btn--primary');
    this.cancel = dom.button('Cancel', 'close', function () { self.askCancel(); });
    this.nodes = [this.resume, this.pause, this.cancel];
  }

  JobButtons.prototype.update = function (printer) {
    var status = printer.status, state = status.state || 'offline', can = printer.record.kind !== 'send_only';
    this.printer = printer;
    if (this.pending && this.pendingState !== state) this.release();
    this.state = state;
    dom.setHidden(this.pause, !(can && state === 'printing'));
    dom.setHidden(this.resume, !(can && state === 'paused'));
    dom.setHidden(this.cancel, !(can && (state === 'printing' || state === 'paused' || state === 'preparing' || (state === 'error' && !!status.job_name))));
  };

  // Stays pressed until the printer itself reports a new state. The app only says when it failed.
  JobButtons.prototype.control = function (action) {
    var self = this;
    this.pending = true;
    this.pendingState = this.state;
    this.setBusy(true);
    clearTimeout(this.timer);
    this.timer = setTimeout(function () {
      self.release();
      Fleet.app.notice(self.name() + ' hasn’t reacted to ' + action + ' yet. Check the printer.');
    }, CONTROL_TIMEOUT_MS);
    Fleet.bridge.post({ type: 'printer.control', id: this.id, action: action });
  };

  JobButtons.prototype.name = function () { return this.printer.record.name || this.printer.record.host; };

  JobButtons.prototype.release = function () {
    clearTimeout(this.timer);
    this.pending = false;
    this.setBusy(false);
  };

  JobButtons.prototype.setBusy = function (busy) {
    this.nodes.forEach(function (b) {
      b.disabled = busy;
      b.setAttribute('aria-busy', String(busy));
    });
  };

  JobButtons.prototype.askCancel = function () {
    var self = this, status = this.printer.status;
    dom.confirmAction({
      title: 'Cancel the print on ' + this.name() + '?',
      body: (status.job_name || 'The print') + ' is ' + Fleet.format.percent(status.progress) + ' done and can’t be picked up again.',
      keep: 'Keep printing',
      confirm: 'Cancel print'
    }).then(function (yes) { if (yes) self.control('cancel'); });
  };

  function LightButton(id, extraClass) {
    var self = this;
    this.id = id;
    this.wanted = null;
    this.node = dom.iconButton('Light', 'lamp', function () { self.press(); }, 'light ' + (extraClass || ''));
  }

  // null for a printer whose light can't be switched from here.
  LightButton.prototype.update = function (lit, printerName) {
    this.lit = lit;
    this.printerName = printerName;
    dom.setHidden(this.node, typeof lit !== 'boolean');
    if (this.wanted === lit || typeof lit !== 'boolean') this.settle(); else this.draw();
  };

  LightButton.prototype.draw = function () {
    var on = typeof this.wanted === 'boolean' ? this.wanted : !!this.lit;
    this.node.setAttribute('aria-pressed', String(on));
    this.node.title = on ? 'Turn the light off' : 'Turn the light on';
  };

  LightButton.prototype.press = function () {
    var self = this;
    this.wanted = this.node.getAttribute('aria-pressed') !== 'true';
    this.draw();
    clearTimeout(this.timer);
    this.timer = setTimeout(function () {
      self.settle();
      Fleet.app.notice('The light on ' + self.printerName + ' didn’t react.');
    }, LIGHT_TIMEOUT_MS);
    Fleet.bridge.post({ type: 'printer.light', id: this.id, value: this.wanted });
  };

  // Back to what the printer says.
  LightButton.prototype.settle = function () {
    clearTimeout(this.timer);
    this.wanted = null;
    this.draw();
  };

  // The Creator holds every new job back until someone says its plate is empty.
  function PlateButton(id) {
    var self = this;
    this.id = id;
    this.node = dom.button('Plate is clear', 'check', function () { self.press(); }, 'btn--primary row-start');
  }

  PlateButton.prototype.update = function (waiting) {
    dom.setHidden(this.node, !waiting);
    if (!waiting) this.settle();
  };

  PlateButton.prototype.press = function () {
    var self = this;
    this.node.disabled = true;
    clearTimeout(this.timer);
    this.timer = setTimeout(function () { self.settle(); }, PLATE_TIMEOUT_MS); // the app says why it failed
    Fleet.bridge.post({ type: 'printer.plate_clear', id: this.id });
  };

  PlateButton.prototype.settle = function () {
    clearTimeout(this.timer);
    this.node.disabled = false;
  };

  Fleet.JobButtons = JobButtons;
  Fleet.LightButton = LightButton;
  Fleet.PlateButton = PlateButton;
})(window.Fleet);
