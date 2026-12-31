// Temperatures, speed and fans of one printer, and which filament is in a slot.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format;

  var KINDS = {
    nozzle: { label: 'Nozzle', unit: '°C', step: 5 }, bed: { label: 'Bed', unit: '°C', step: 5 }, chamber: { label: 'Chamber', unit: '°C', step: 5 },
    speed: { label: 'Speed', unit: '%', step: 10 }, flow: { label: 'Flow', unit: '%', step: 1 },
    height_offset: { label: 'Z offset', unit: 'mm', step: 0.01 },
    part_fan: { label: 'Part fan', unit: '%', step: 10 }, side_fan: { label: 'Side fan', unit: '%', step: 10 }, chamber_fan: { label: 'Chamber fan', unit: '%', step: 10 }
  };

  function sheet(title, content, foot) {
    var dialog = h('dialog', { 'class': 'dialog', 'aria-label': title }, h('h2', null, title), content, h('div', { 'class': 'dialog-foot' }, foot(function () { dialog.close(); })));
    dialog.addEventListener('close', function () { dialog.remove(); });
    document.body.appendChild(dialog);
    dialog.showModal();
    return dialog;
  }

  function labelOf(setting, all) {
    if (setting.name) return setting.name;
    var several = all.filter(function (s) { return s.key === setting.key; }).length > 1;
    return KINDS[setting.key].label + (several ? ' ' + (setting.index + 1) : '');
  }

  // Set to 220, but is it there yet?
  function measured(setting, status) {
    var now = setting.key === 'nozzle' ? (status.nozzles || [])[setting.index] : setting.key === 'bed' ? status.bed : setting.key === 'chamber' ? status.chamber : null;
    return now && typeof now.current === 'number' ? Math.round(now.current) + ' °C now, ' : '';
  }

  function list(printer) {
    var status = printer.status, all = (status.settings || []).filter(function (s) { return KINDS[s.key]; });
    if (!all.length) return null;
    return [h('h2', null, 'Heat, speed and fans'), h('ul', null, all.map(function (setting) {
      var value = Math.round(setting.value * 1000) / 1000;
      return h('li', null, h('button', { type: 'button', 'class': 'line', onclick: function () { edit(printer, setting, labelOf(setting, all)); } },
        h('span', null, labelOf(setting, all)), h('span', { 'class': 'quiet' }, measured(setting, status) + 'set to ' + value + ' ' + KINDS[setting.key].unit), dom.icon('edit')));
    }))];
  }

  function edit(printer, setting, label) {
    var kind = KINDS[setting.key];
    var input = setting.steps.length
      ? h('select', { 'aria-label': label }, setting.steps.map(function (s) { return h('option', { value: s }, s + ' ' + kind.unit); }))
      : h('input', { type: 'number', inputmode: 'decimal', step: 'any', min: setting.min, max: setting.max, 'aria-label': label });
    input.value = String(Math.round(setting.value * 1000) / 1000);
    var nudge = function (by) {
      var to = Math.min(setting.max, Math.max(setting.min, (Number(input.value) || 0) + by));
      input.value = String(Number(to.toFixed(3)));
    };
    var error = h('p', { 'class': 'form-error', role: 'alert' });
    sheet(label, [h('div', { 'class': 'stepper' },
      !setting.steps.length && dom.button('−', null, function () { nudge(-kind.step); }), input,
      !setting.steps.length && dom.button('+', null, function () { nudge(kind.step); })),
      h('p', { 'class': 'quiet' }, 'From ' + setting.min + ' to ' + setting.max + ' ' + kind.unit), error], function (close) {
      return [dom.button('Close', null, close), dom.button('Set', null, function () {
        var value = Number(input.value);
        if (input.value === '' || !(value >= setting.min && value <= setting.max)) { error.textContent = 'That is outside of what this printer allows.'; return; }
        var pressed = this;
        pressed.disabled = true;
        Fleet.api.tell('printer.adjust', { id: printer.id, key: setting.key, index: setting.index, value: value })
          .then(close, function (problem) { error.textContent = problem.message; pressed.disabled = false; });
      }, 'btn--primary')];
    });
  }

  // Every brand has its own list, and the Creator turns a colour that isn't on its list into white.
  function editSpool(printer, slot) {
    Fleet.api.spools().then(function (all) {
      var choices = all[printer.kind];
      if (!choices) throw new Error('The filament of this printer can’t be changed from here.');
      var free = !choices.colors.length, picked = null;
      var colors = free ? Object.keys(format.COLOR_NAMES).map(function (name) { return format.COLOR_NAMES[name]; }) : choices.colors;
      var name = h('p', { 'class': 'quiet', role: 'status' });
      var own = free && h('input', { type: 'color', id: 'spool-own', oninput: function () { pick(own.value.toUpperCase()); } });
      var kind = h('select', { id: 'spool-kind' }, choices.types.map(function (t) { return h('option', { value: t.name }, t.name); }));
      var now = choices.types.filter(function (t) { return t.id && t.id === slot.filament_id; })[0] ||
        choices.types.filter(function (t) { return t.name === slot.name; })[0] ||
        choices.types.filter(function (t) { return t.material === slot.material; })[0];
      if (now) kind.value = now.name;
      var swatches = colors.map(function (hex) {
        var one = h('button', { type: 'button', 'class': 'colour', 'aria-label': format.colorName(hex) + ' ' + hex, 'data-hex': hex, onclick: function () { pick(hex); } });
        one.style.backgroundColor = hex;
        return one;
      });
      var error = h('p', { 'class': 'form-error', role: 'alert' });
      var save = dom.button('Save to printer', null, function () {
        save.disabled = true;
        Fleet.api.tell('printer.spool', { id: printer.id, unit: slot.unit, index: slot.index, spool: kind.value, color: picked })
          .then(function () { dialog.close(); }, function (problem) { error.textContent = problem.message; save.disabled = false; });
      }, 'btn--primary');

      function pick(hex) {
        picked = hex;
        if (own) own.value = hex.toLowerCase();
        swatches.forEach(function (one) { one.setAttribute('aria-pressed', String(one.dataset.hex === hex)); });
        dom.setText(name, hex ? format.colorName(hex) + ' ' + hex : 'Pick a colour');
        save.disabled = !hex;
      }

      var dialog = sheet(printer.name + ', slot ' + slot.label, [h('label', { 'for': 'spool-kind' }, 'Filament'), kind, h('span', null, 'Colour'), h('div', { 'class': 'colours' }, swatches),
        free && h('label', { 'class': 'own-colour' }, own, 'Any other colour'), name, error], function (close) { return [dom.button('Close', null, close), save]; });
      pick(format.color(slot.color) && (free || colors.indexOf(slot.color) >= 0) ? slot.color : null);
    }).catch(function (problem) { Fleet.app.notice(problem.message); });
  }

  Fleet.settings = { list: list, editSpool: editSpool };
})(window.Fleet);
