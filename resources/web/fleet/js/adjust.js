// One thing that can be changed on a printer while it runs: what he typed, what was sent and what the printer says.
// How it looks is up to the page, Fleet has a dialog and Device a panel.
(function (Fleet) {
  'use strict';

  var ANSWER_TIMEOUT_MS = 30000; // the app can be busy reading the printer first
  var KINDS = {
    nozzle: { label: 'Nozzle', unit: '°C', step: 5 },
    bed: { label: 'Bed', unit: '°C', step: 5 },
    chamber: { label: 'Chamber', unit: '°C', step: 5 },
    speed: { label: 'Speed', unit: '%', step: 10 },
    flow: { label: 'Flow', unit: '%', step: 1 },
    height_offset: { label: 'Z offset (first layer)', unit: 'mm', step: 0.01,
      hint: 'How far the nozzle sits from the bed. Change it by 0.02 at a time and look at the line it prints next.' },
    part_fan: { label: 'Part fan', unit: '%', step: 10 },
    side_fan: { label: 'Side fan', unit: '%', step: 10 },
    chamber_fan: { label: 'Chamber fan', unit: '%', step: 10 }
  };

  // Whoever uses this has an `error` node and a draw().
  function Adjustment(printerId, setting) {
    this.printerId = printerId;
    this.setting = setting;
    this.draft = null;   // typed but not set yet
    this.waiting = null; // set, the printer hasn't confirmed it
  }

  Adjustment.prototype.value = function () {
    return this.draft !== null ? this.draft : this.waiting !== null ? this.waiting : this.setting.value;
  };

  Adjustment.prototype.fits = function (value) { return value >= this.setting.min && value <= this.setting.max; };

  Adjustment.prototype.apply = function () {
    var value = this.draft;
    if (value === null || this.waiting !== null || !this.fits(value)) return;
    this.draft = null;
    if (value === this.setting.value) { this.draw(); return; }
    this.waiting = value;
    this.error.textContent = '';
    var self = this;
    this.timer = setTimeout(function () { self.settle('No answer yet. Check the printer before trying again.'); }, ANSWER_TIMEOUT_MS);
    this.draw();
    Fleet.bridge.post({ type: 'printer.adjust', id: this.printerId, key: this.setting.key, index: this.setting.index, value: value });
  };

  Adjustment.prototype.settle = function (error) {
    clearTimeout(this.timer);
    // The next status brings the real value. Until then this is closer than the old one.
    if (!error && this.waiting !== null) this.setting.value = this.waiting;
    this.waiting = null;
    this.error.textContent = error || '';
    this.draw();
  };

  Adjustment.prototype.forget = function () { clearTimeout(this.timer); };

  function name(key, index) { return key + ':' + index; }

  // "Nozzle 2" only when there is more than one.
  function label(setting, settings) {
    if (setting.name) return setting.name;
    var several = setting.key === 'nozzle' && settings.filter(function (s) { return s.key === 'nozzle'; }).length > 1;
    return KINDS[setting.key].label + (several ? ' ' + (setting.index + 1) : '');
  }

  // Changes when other controls have to be drawn, not when only a value did.
  function shape(settings) {
    return JSON.stringify(settings.map(function (s) { return [s.key, s.index, s.min, s.max, s.steps]; }));
  }

  Fleet.adjust = { KINDS: KINDS, Adjustment: Adjustment, name: name, label: label, shape: shape };
})(window.Fleet);
