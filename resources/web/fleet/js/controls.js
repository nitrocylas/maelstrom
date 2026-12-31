// Heat, speed and fans of one printer, changed while it runs. The app sends what the printer can change right now
// with its limits (status.settings), so nothing in here knows about brands.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, store = Fleet.store;
  var KINDS = Fleet.adjust.KINDS, Adjustment = Fleet.adjust.Adjustment, nameOf = Fleet.adjust.name;

  var GROUPS = [
    { title: 'Temperature', keys: ['nozzle', 'bed', 'chamber'] },
    { title: 'Print', keys: ['speed', 'flow', 'height_offset'] },
    { title: 'Fans', keys: ['part_fan', 'side_fan', 'chamber_fan'] }
  ];

  var dialog = null;
  var body, title, problem;
  var printerId = null;
  var shape = null; // which controls are drawn
  var controls = new Map(); // "nozzle:0" -> Control

  function Control(setting, label) {
    var self = this, kind = KINDS[setting.key];
    Adjustment.call(this, printerId, setting);
    this.step = kind.step;
    var id = 'set-' + setting.key + setting.index;

    if (setting.steps.length) {
      this.input = h('select', { id: id, onchange: function () { self.draft = Number(self.input.value); self.apply(); } },
        setting.steps.map(function (s) { return h('option', { value: s }, s + ' ' + kind.unit); }));
    } else {
      this.input = h('input', { type: 'number', id: id, min: setting.min, max: setting.max, step: 'any',
        oninput: function () { self.draft = self.input.value === '' ? NaN : Number(self.input.value); self.draw(); },
        onkeydown: function (e) { if (e.key === 'Enter') { e.preventDefault(); self.apply(); } } });
      this.less = dom.button('−', null, function () { self.nudge(-1); }, 'btn--step');
      this.more = dom.button('+', null, function () { self.nudge(1); }, 'btn--step');
      this.less.setAttribute('aria-label', label + ' down');
      this.more.setAttribute('aria-label', label + ' up');
      this.set = dom.button('Set', null, function () { self.apply(); }, 'btn--primary');
    }
    this.now = h('span', { 'class': 'control-now' });
    this.error = h('p', { 'class': 'control-error', role: 'alert' });
    this.node = h('li', null,
      h('label', { 'for': id }, label), this.now,
      h('div', { 'class': 'control-value' }, this.less, this.input, this.more,
        !setting.steps.length && h('span', { 'class': 'control-unit' }, kind.unit)),
      this.set, kind.hint && h('p', { 'class': 'control-hint' }, kind.hint), this.error);
  }

  Control.prototype = Object.create(Adjustment.prototype);

  Control.prototype.nudge = function (direction) {
    var from = this.value(), s = this.setting;
    if (isNaN(from)) from = s.value;
    var to = Math.min(s.max, Math.max(s.min, from + direction * this.step));
    this.draft = Number(to.toFixed(3)); // 0.1 + 0.02 isn't quite 0.12
    this.input.value = this.draft;
    this.draw();
  };

  Control.prototype.draw = function (status) {
    if (status) dom.setText(this.now, reading(this.setting, status));
    var s = this.setting, value = this.value(), waiting = this.waiting !== null;
    // Never under his fingers: what he types stays until he sets it.
    if (this.draft === null) {
      var shown = String(Math.round(value * 1000) / 1000);
      if (this.input.value !== shown) this.input.value = shown;
    }
    this.node.setAttribute('aria-busy', String(waiting));
    this.input.disabled = waiting;
    if (!this.set) return;
    var wrong = this.draft !== null && !this.fits(this.draft);
    if (wrong) this.input.setAttribute('aria-invalid', 'true'); else this.input.removeAttribute('aria-invalid');
    this.input.title = 'From ' + s.min + ' to ' + s.max;
    this.less.disabled = waiting || value <= s.min;
    this.more.disabled = waiting || value >= s.max;
    this.set.disabled = waiting || this.draft === null || wrong || this.draft === s.value;
    dom.setText(this.set.lastChild, waiting ? 'Setting' : 'Set');
  };

  // What the sensor says, next to the target that can be changed.
  function reading(setting, status) {
    var sensor = { nozzle: (status.nozzles || [])[setting.index], bed: status.bed, chamber: status.chamber }[setting.key];
    return sensor ? 'now ' + Math.round(sensor.current) + '°' : '';
  }

  function open(id) {
    if (dialog) return;
    printerId = id;
    shape = null;
    title = h('h2', { id: 'controls-title', tabindex: -1, autofocus: true });
    body = h('div', { 'class': 'dialog-body' });
    problem = h('p', { 'class': 'form-error', role: 'alert' });
    dialog = h('dialog', { 'class': 'dialog', 'aria-labelledby': 'controls-title' },
      h('header', { 'class': 'dialog-head' }, title,
        dom.iconButton('Close', 'close', function () { dialog.close(); }, 'btn--quiet')), body, problem);
    dialog.addEventListener('close', closed);
    document.body.appendChild(dialog);
    update();
    dialog.showModal();
  }

  function closed() {
    forget();
    dialog.remove();
    dialog = null;
  }

  function forget() {
    controls.forEach(function (c) { c.forget(); });
    controls.clear();
  }

  function update() {
    if (!dialog) return;
    var printer = store.printers.get(printerId);
    if (!printer) { dialog.close(); return; }
    dom.setText(title, 'Adjust ' + (printer.record.name || printer.record.host));
    var status = printer.status;
    var settings = store.isReachable(status) ? status.settings || [] : [];
    var wanted = Fleet.adjust.shape(settings);
    if (wanted !== shape) { shape = wanted; build(settings); }
    settings.forEach(function (setting) {
      var control = controls.get(nameOf(setting.key, setting.index));
      if (!control) return;
      control.setting = Object.assign({}, setting);
      control.draw(status);
    });
  }

  function build(settings) {
    forget();
    dom.replace(body, settings.length ? GROUPS.map(function (group) {
      var own = settings.filter(function (s) { return group.keys.indexOf(s.key) >= 0; });
      return own.length > 0 && h('section', { 'class': 'controls' }, h('h3', null, group.title), h('ul', null, own.map(function (setting) {
        var control = new Control(setting, Fleet.adjust.label(setting, settings));
        controls.set(nameOf(setting.key, setting.index), control);
        return control.node;
      })));
    }) : h('p', { 'class': 'plain' }, 'This printer has nothing to change right now.'));
  }

  Fleet.controls = {
    open: open,
    update: update,
    onAdjusted: function (message) {
      var control = dialog && message.id === printerId && controls.get(nameOf(message.key, message.index));
      if (control) control.settle(message.error);
      else if (message.error) Fleet.app.notice(message.error);
    },
    // True when the dialog is open and shows it, a notice on the page would be behind it.
    onError: function (text) {
      if (dialog) problem.textContent = text;
      return !!dialog;
    }
  };
})(window.Fleet);
