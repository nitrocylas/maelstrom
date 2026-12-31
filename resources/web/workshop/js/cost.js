// What the open project costs to make, and what is left of the price.
(function (Workshop) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h, money = Workshop.money;

  var PRICES = [['filament_per_kg', 'Filament without a price', '$ per kg'], ['watts', 'Printer while printing', 'watts'], ['power_per_kwh', 'Electricity', '$ per kWh'],
    ['packing', 'Packing and postage', '$ each'], ['fee_percent', 'Shop fees', '%']];
  var PARTS = [['filament', 'Filament', 'var(--accent)'], ['power', 'Power', 'var(--wait)'], ['packing', 'Packing and postage', 'var(--good)']];
  var leftOut = new Set(), leftOutOf = ''; // plates he took out, and of which project

  function row(label, unit, value, key, send) {
    var input = h('input', { type: 'number', min: 0, step: 'any', value: value, 'data-focus': key, onchange: function () { send(Number(input.value) || 0); } });
    return h('label', { 'class': 'price' }, h('span', null, label), input, h('span', { 'class': 'quiet' }, unit));
  }

  function set(key, project) {
    return function (value) { Fleet.bridge.post(Object.assign({ type: 'cost.set', key: key, value: value }, project ? { project: project } : {})); };
  }

  function filamentOf(state, plates) {
    return [].concat.apply([], plates.map(function (p) { return p.filaments; })).map(function (f) {
      var need = state.project.needs.filter(function (n) { return n.color === f.color; })[0];
      var match = need && need.advice.spools[0];
      var spool = match && match.how !== 'none' && state.spools.filter(function (s) { return s.id === match.spool; })[0];
      return { grams: f.grams, perKg: money.perKg(spool, state.costs.filament_per_kg) };
    });
  }

  function plateBoxes(project) {
    if (project.plates.length < 2) return null;
    return h('div', { 'class': 'cost-plates' }, project.plates.map(function (p, i) {
      var box = h('input', { type: 'checkbox', checked: !leftOut.has(i), 'data-focus': 'plate' + i, onchange: function () { if (box.checked) leftOut.delete(i); else leftOut.add(i); Workshop.redraw(); } });
      return h('label', { 'class': 'check' }, box, p.name || 'Plate ' + (i + 1));
    }));
  }

  function bar(sum) {
    return h('div', { 'class': 'cost-bar', 'aria-hidden': 'true' }, PARTS.map(function (p) {
      var part = h('i');
      part.style.flexGrow = sum[p[0]];
      part.style.background = p[2];
      return part;
    }));
  }

  function figure(value, text, kind) { return h('div', { 'class': kind || '' }, h('strong', null, money.dollars(value)), h('span', null, text)); }

  function sums(state) {
    var project = state.project, costs = state.costs;
    var used = project.plates.filter(function (p, i) { return !leftOut.has(i); });
    var unsliced = used.filter(function (p) { return !(p.seconds > 0); }).length;
    var sum = money.add(filamentOf(state, used), used.reduce(function (s, p) { return s + Math.max(0, p.seconds || 0); }, 0) / 3600, costs);
    var price = costs.prices[project.file] || 0, left = money.profit(price, sum.total, costs.fee_percent);
    return h('div', { 'class': 'split-main', 'data-scroll': 'main' },
      h('h2', null, project.name || 'Untitled project'), plateBoxes(project),
      unsliced > 0 && h('p', { 'class': 'warn' }, dom.icon('alert'), unsliced === used.length ? 'Slice it first, then this knows the time and weight.' : unsliced + (unsliced === 1 ? ' plate isn’t' : ' plates aren’t') + ' sliced yet and missing here.'),
      unsliced < used.length && h('div', { 'class': 'figures' }, figure(sum.total, 'to make'), price > 0 && figure(left, 'left for you', left < 0 ? 'loss' : 'gain'),
        figure(money.breakEven(sum.total, costs.fee_percent), 'lowest price without a loss')),
      unsliced < used.length && bar(sum), unsliced < used.length && h('ul', { 'class': 'cost-rows' }, PARTS.map(function (p) {
        var dot = h('i');
        dot.style.background = p[2];
        return h('li', null, dot, p[1], h('span', null, money.dollars(sum[p[0]])));
      })),
      project.file ? row('You sell it for', '$', price || '', 'price', set('price', project.file)) : h('p', { 'class': 'quiet' }, 'Save the project to keep a price for it.'));
  }

  function draw(state) {
    var project = state.project;
    if (project && leftOutOf !== project.file + project.name) { leftOut.clear(); leftOutOf = project.file + project.name; }
    return h('div', { 'class': 'split' },
      project ? sums(state) : h('div', { 'class': 'split-main' }, h('div', { 'class': 'nothing' }, h('strong', null, 'Nothing open'), h('p', null, 'Open and slice a project to see what it costs.'))),
      h('aside', { 'class': 'split-side', 'data-scroll': 'side' }, h('h2', null, 'Your prices'), PRICES.map(function (p) { return row(p[1], p[2], state.costs[p[0]], p[0], set(p[0])); })));
  }

  Workshop.sections.push({ key: 'cost', name: 'Cost', draw: draw, part: function (state) { return [state.project, state.costs, state.spools, Array.from(leftOut)]; } });
})(window.Workshop);
