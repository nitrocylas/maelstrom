// The panel on the left: which printer, its temperatures, speed, fans and filament.
(function (Device) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h, format = Fleet.format, store = Fleet.store, adjust = Fleet.adjust;

  var HEAT = ['nozzle', 'bed', 'chamber'];
  var MOTION = ['speed', 'flow', 'part_fan', 'side_fan', 'chamber_fan', 'height_offset'];
  var TYPED = HEAT.concat('height_offset'); // the rest goes by feel
  var QUIET_STATES = ['idle', 'printing'];  // in the switcher only the others need an icon

  var picker = h('div', { 'class': 'picker', role: 'group', 'aria-label': 'Printer' });
  var heat = section('Temperature', 'heat', 'sets');
  var motion = section('Speed and fans', 'sliders', 'sets');
  var filament = section('Filament', 'spool', 'slots');

  var watch = new Fleet.WatchSettings(function () { return chosen; });

  var chosen = null;  // printer id
  var shape = null;   // which rows are drawn
  var rows = new Map();     // "nozzle:0" -> FieldRow or SlideRow
  var readings = new Map(); // the same for a ReadingRow

  function section(title, icon, listClass) {
    var list = h('ul', { 'class': listClass });
    return { list: list, node: h('section', { hidden: true }, h('h2', null, dom.icon(icon), title), list) };
  }

  function drawPicker() {
    var printers = Array.from(store.printers.values());
    var key = JSON.stringify([chosen, printers.map(function (p) { return [p.record.id, p.record.name, p.status.state]; })]);
    if (picker.dataset.key === key) return;
    var hadFocus = picker.contains(document.activeElement);
    picker.dataset.key = key;
    dom.replace(picker, printers.map(function (p) {
      var id = p.record.id, state = p.status.state || 'offline', look = format.state(state);
      return h('button', { type: 'button', 'class': 'pick', 'aria-pressed': String(id === chosen), 'data-state': state, title: look.word,
        onclick: function () { Device.choose(id); } },
        QUIET_STATES.indexOf(state) < 0 && dom.icon(look.icon), h('span', null, p.record.name || p.record.host));
    }));
    if (hadFocus) picker.querySelector('[aria-pressed="true"]').focus();
  }

  function sensor(status, key, index) {
    return { nozzle: (status.nozzles || [])[index], bed: status.bed, chamber: status.chamber }[key];
  }

  function degrees(t) { return t ? Math.round(t.current) + '°' : ''; }

  // Everything that can be changed right now, and whatever else has a sensor.
  function build(settings, status) {
    forget();
    var warm = [];
    HEAT.forEach(function (key) {
      var own = settings.filter(function (s) { return s.key === key; });
      if (own.length) { own.forEach(function (s) { warm.push(row(s, settings)); }); return; }
      var sensors = key === 'nozzle' ? status.nozzles || [] : sensor(status, key) ? [sensor(status, key)] : [];
      sensors.forEach(function (t, i) {
        var reading = new Device.ReadingRow(adjust.KINDS[key].label + (sensors.length > 1 ? ' ' + (i + 1) : ''));
        readings.set(adjust.name(key, i), reading);
        warm.push(reading.node);
      });
    });
    dom.replace(heat.list, warm);
    dom.setHidden(heat.node, !warm.length);

    var moving = [];
    MOTION.forEach(function (key) { settings.forEach(function (s) { if (s.key === key) moving.push(row(s, settings)); }); });
    dom.replace(motion.list, moving);
    dom.setHidden(motion.node, !moving.length);
  }

  function row(setting, settings) {
    var Row = TYPED.indexOf(setting.key) >= 0 ? Device.FieldRow : Device.SlideRow;
    var made = new Row(chosen, Object.assign({}, setting), adjust.label(setting, settings));
    rows.set(adjust.name(setting.key, setting.index), made);
    return made.node;
  }

  function forget() {
    rows.forEach(function (r) { r.forget(); });
    rows.clear();
    readings.clear();
  }

  function drawSlots(slots) {
    var key = chosen + JSON.stringify(slots);
    if (filament.list.dataset.key === key) return;
    filament.list.dataset.key = key;
    dom.setHidden(filament.node, !slots.length);
    dom.replace(filament.list, slots.map(function (slot) {
      var words = slot.label + ': ' + format.slotName(slot), left = slot.remaining_percent;
      return Fleet.slots.item(chosen, slot, words, [
        slot.loaded ? format.swatch(slot.color, slot.label) : h('span', { 'class': 'swatch', 'aria-hidden': 'true' }, slot.label),
        h('span', { 'class': 'slot-name', 'aria-hidden': 'true' }, slot.loaded ? slot.name || slot.material || 'Unknown' : 'Empty'),
        slot.loaded && left >= 0 && h('span', { 'class': left < format.LOW_SPOOL_PERCENT ? 'slot-left slot-left--low' : 'slot-left', 'aria-hidden': 'true' }, left + '%')]);
    }));
  }

  function drawReading(reading, key, t) {
    var note = t.target > 0 ? 'of ' + Math.round(t.target) + '°' : key === 'chamber' ? 'Not heated' : 'Off';
    reading.draw(degrees(t), note);
  }

  Device.panel = {
    choose: function (id) {
      if (chosen === id) return;
      chosen = id;
      shape = null; // the same rows, but of another printer
    },
    update: function () {
      drawPicker();
      var printer = store.printers.get(chosen);
      var status = printer && store.isReachable(printer.status) ? printer.status : {};
      var settings = status.settings || [];
      var wanted = [adjust.shape(settings), (status.nozzles || []).length, !!status.chamber].join();
      if (wanted !== shape) { shape = wanted; build(settings, status); }
      settings.forEach(function (setting) {
        var known = rows.get(adjust.name(setting.key, setting.index));
        if (!known) return;
        known.setting = Object.assign({}, setting);
        known.draw(degrees(sensor(status, setting.key, setting.index)));
      });
      readings.forEach(function (reading, name) {
        var at = name.split(':'), t = sensor(status, at[0], Number(at[1]));
        if (t) drawReading(reading, at[0], t);
      });
      drawSlots(status.slots || []);
      watch.update(printer);
    },
    onAdjusted: function (message) {
      var known = message.id === chosen && rows.get(adjust.name(message.key, message.index));
      if (known) known.settle(message.error);
      else if (message.error) Fleet.app.notice(message.error);
    }
  };

  dom.replace(document.getElementById('panel'),
    [h('section', null, h('h2', null, dom.icon('printer'), 'Printer'), picker), heat.node, motion.node, filament.node, watch.node]);
})(window.Device);
