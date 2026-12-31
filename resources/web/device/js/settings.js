// The rows of the panel: a temperature with a field, a fan or the speed with a slider. They change a running print,
// so a typed number only goes out with Enter or Set, and a slider when he lets go of it.
window.Device = window.Device || {};

(function (Device) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h;
  var KINDS = Fleet.adjust.KINDS, Adjustment = Fleet.adjust.Adjustment;

  function shown(value) { return String(Math.round(value * 1000) / 1000); }

  function FieldRow(printerId, setting, label) {
    var self = this, kind = KINDS[setting.key], id = 'set-' + setting.key + setting.index;
    Adjustment.call(this, printerId, setting);
    this.now = h('strong', { 'class': 'reading' });
    this.input = h('input', { type: 'number', id: id, min: setting.min, max: setting.max, step: kind.step < 1 ? kind.step : 'any',
      title: 'From ' + setting.min + ' to ' + setting.max + ' ' + kind.unit,
      oninput: function () { self.draft = self.input.value === '' ? NaN : Number(self.input.value); dom.setText(self.error, ''); self.draw(); },
      onkeydown: function (e) {
        if (e.key === 'Enter') { e.preventDefault(); self.apply(); }
        if (e.key === 'Escape') { self.draft = null; self.draw(); self.input.blur(); }
      } });
    this.set = dom.button('Set', null, function () { self.apply(); }, 'btn--primary');
    this.error = h('p', { 'class': 'set-error', role: 'alert' });
    this.node = h('li', { 'class': 'set' }, h('label', { 'for': id }, label), this.now,
      h('span', { 'class': 'set-field' }, this.input, h('span', { 'class': 'quiet' }, kind.unit)), this.set,
      kind.hint && h('p', { 'class': 'set-hint' }, kind.hint), this.error);
  }
  FieldRow.prototype = Object.create(Adjustment.prototype);

  // `now` is what the sensor says, for the settings that have one.
  FieldRow.prototype.draw = function (now) {
    if (now !== undefined) dom.setText(this.now, now);
    var waiting = this.waiting !== null, changed = this.draft !== null && this.draft !== this.setting.value;
    // Never under his fingers: what he types stays until he sets it.
    if (this.draft === null && this.input.value !== shown(this.value())) this.input.value = shown(this.value());
    var wrong = this.draft !== null && !this.fits(this.draft);
    this.input.setAttribute('aria-invalid', String(wrong));
    this.input.disabled = waiting;
    this.node.setAttribute('aria-busy', String(waiting));
    this.node.classList.toggle('set--changed', changed || waiting);
    this.set.disabled = waiting || !changed || wrong;
  };

  // Some printers only know a few speeds. The slider then stops at those.
  function SlideRow(printerId, setting, label) {
    var self = this, steps = setting.steps, id = 'set-' + setting.key + setting.index;
    Adjustment.call(this, printerId, setting);
    this.input = h('input', { type: 'range', id: id, min: steps.length ? 0 : setting.min, max: steps.length ? steps.length - 1 : setting.max, step: 1,
      oninput: function () { self.draft = self.read(); dom.setText(self.error, ''); self.draw(); },
      onchange: function () { self.draft = self.read(); self.apply(); } });
    this.now = h('strong', { 'class': 'reading' });
    this.error = h('p', { 'class': 'set-error', role: 'alert' });
    this.node = h('li', { 'class': 'set set--slide' }, h('label', { 'for': id }, label), this.input, this.now, this.error);
  }
  SlideRow.prototype = Object.create(Adjustment.prototype);

  SlideRow.prototype.read = function () {
    var at = Number(this.input.value);
    return this.setting.steps.length ? this.setting.steps[at] : at;
  };

  SlideRow.prototype.place = function (value) {
    var steps = this.setting.steps;
    if (!steps.length) return value;
    return steps.reduce(function (best, step, i) { return Math.abs(step - value) < Math.abs(steps[best] - value) ? i : best; }, 0);
  };

  SlideRow.prototype.draw = function () {
    var at = this.place(this.value()), low = Number(this.input.min), high = Number(this.input.max);
    if (this.draft === null) this.input.value = at;
    dom.setText(this.now, shown(this.value()) + KINDS[this.setting.key].unit);
    this.input.setAttribute('aria-valuetext', this.now.textContent);
    this.input.style.setProperty('--at', Fleet.format.clamp01((at - low) / (high - low || 1)));
    this.input.disabled = this.waiting !== null;
    this.node.setAttribute('aria-busy', String(this.waiting !== null));
  };

  // A temperature that can only be looked at, like the chamber of a K2 that has no heater there.
  function ReadingRow(label) {
    this.now = h('strong', { 'class': 'reading' });
    this.note = h('span', { 'class': 'quiet' });
    this.node = h('li', { 'class': 'set' }, h('span', { 'class': 'quiet' }, label), this.now, this.note);
  }
  ReadingRow.prototype.draw = function (now, note) {
    dom.setText(this.now, now);
    dom.setText(this.note, note);
  };

  Device.FieldRow = FieldRow;
  Device.SlideRow = SlideRow;
  Device.ReadingRow = ReadingRow;
})(window.Device);
