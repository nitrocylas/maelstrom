// All nozzles of the chosen printer next to each other. One that lifts less than the rest catches the prime tower.
(function (Workshop) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h, format = Fleet.format;

  function isOdd(row) { return row.values.some(function (v) { return v !== row.values[0]; }); }

  function head(slot, n) {
    return h('th', null, 'Nozzle ' + (n + 1), slot && h('span', null, slot.loaded ? [format.swatch(slot.color), format.colorName(slot.color) + ' ' + slot.material] : 'Empty'));
  }

  function line(row) {
    return h('tr', null, h('th', null, row.label, h('span', null, row.unit)), row.values.map(function (value, n) {
      var input = h('input', { type: 'number', min: 0, step: 'any', value: value, 'aria-label': row.label + ', nozzle ' + (n + 1), 'data-focus': row.key + n, onchange: function () {
        if (input.value !== '') Fleet.bridge.post({ type: 'nozzle.set', key: row.key, nozzle: n, value: Number(input.value) });
      } });
      return h('td', { 'class': value !== row.values[0] ? 'other' : '' }, input);
    }), h('td', null, isOdd(row) && dom.button('All like nozzle 1', null, function () { Fleet.bridge.post({ type: 'nozzle.even', key: row.key, nozzle: 0 }); })));
  }

  function draw(state) {
    var nozzles = state.nozzles;
    if (!nozzles) return h('div', { 'class': 'nothing' }, h('strong', null, 'This printer has one nozzle'), h('p', null, 'Choose a printer with several in Prepare to compare them here.'));
    var odd = nozzles.rows.filter(isOdd), heads = [];
    for (var n = 0; n < nozzles.count; n++) heads.push(head(nozzles.loaded[n], n));
    return h('div', { 'class': 'nozzles', 'data-scroll': 'main' }, h('h2', null, nozzles.preset, nozzles.changed && h('span', { 'class': 'quiet' }, 'Changed, not saved yet')),
      h('table', null, h('thead', null, h('tr', null, h('td'), heads, h('td'))), h('tbody', null, nozzles.rows.map(line))),
      odd.length ? h('p', { 'class': 'warn' }, dom.icon('alert'), odd.map(function (r) { return r.label; }).join(', ') + (odd.length === 1 ? ' isn’t' : ' aren’t') + ' the same on every nozzle.')
        : h('p', { 'class': 'fine' }, dom.icon('check'), 'Every nozzle has the same numbers.'),
      nozzles.changed && dom.button('Save the printer preset', null, function () { Fleet.bridge.post({ type: 'nozzle.save' }); }, 'btn--primary'));
  }

  Workshop.sections.push({ key: 'nozzles', name: 'Nozzles', draw: draw, part: function (state) { return state.nozzles; } });
})(window.Workshop);
