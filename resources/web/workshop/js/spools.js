// The shelf, what is in the printers, and where the colours of the open project are.
(function (Workshop) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h, format = Fleet.format, spot = Workshop.spot;

  var LOW_GRAMS = 100;
  var WORTH_A_LOOK = 50; // Lab distance. Further off, like black for yellow, "closest" is no help
  var found = null; // the last answer to "Find a colour"
  var wanted = { color: '#B8505A', material: 'PLA' };

  function title(spool) { return spool.name || format.colorName(spool.color); }
  function byId(state, id) { return state.spools.filter(function (s) { return s.id === id; })[0]; }
  function kind(spool) { return [spool.brand, spool.material].filter(Boolean).join(' '); }

  function leftText(spool) {
    if (!spool.opened && spool.left_grams >= spool.full_grams) return 'Brand new';
    return spool.left_grams > 0 ? format.grams(spool.left_grams) + ' left' : 'Empty';
  }

  function reel(spool) {
    var node = h('i', { 'class': 'reel' + (spool.left_grams < LOW_GRAMS ? ' reel--low' : '') });
    node.style.setProperty('--c', spool.color);
    node.style.setProperty('--full', spot.fullness(spool));
    return node;
  }

  function cell(state, at) {
    var spool = state.spools.filter(function (s) { return s.spot === at; })[0];
    var out = spool && spool.printer;
    return h('button', {
      type: 'button', 'class': 'cell' + (spool ? '' : ' cell--free') + (out ? ' cell--out' : ''), 'data-spot': at, 'data-spool': spool && spool.id,
      'aria-label': at + ', ' + (spool ? title(spool) + ' ' + spool.material + ', ' + leftText(spool) + (out ? ', in ' + spot.where(state, spool) : '') : 'free, add a spool'),
      title: spool ? title(spool) + ', ' + kind(spool) + '\n' + leftText(spool) + (out ? '\nIn ' + spot.where(state, spool) : '') : 'Add a spool here',
      onclick: function () { Workshop.editor.open(state, spool || { spot: at }); }
    }, h('span', { 'class': 'cell-name' }, at), spool ? reel(spool) : h('i', { 'class': 'cell-plus' }, '+'));
  }

  function shelf(state) {
    var node = h('div', { 'class': 'shelf', role: 'group', 'aria-label': 'Shelf' }, spot.all(state.rows, state.columns).map(function (at) { return cell(state, at); }));
    node.style.setProperty('--columns', state.columns);
    return node;
  }

  function list(state, spools) {
    return h('ul', { 'class': 'spools' }, spools.map(function (spool) {
      return h('li', null, h('button', { type: 'button', 'class': 'spool', 'data-spool': spool.id, onclick: function () { Workshop.editor.open(state, spool); } },
        reel(spool), h('span', { 'class': 'spool-name' }, h('strong', null, title(spool)), h('span', { 'class': 'quiet' }, kind(spool))),
        h('span', { 'class': spool.left_grams < LOW_GRAMS ? 'low' : 'quiet' }, leftText(spool)), h('span', { 'class': 'place' }, spot.where(state, spool))));
    }));
  }

  // ---- which spool to take

  // The spool he has for a colour, how close it is, and whether it lasts.
  function advice(state, need) {
    var best = need.advice.spools.map(function (s) { return { how: s.how, spool: byId(state, s.spool) }; }).filter(function (s) { return s.spool; });
    var first = best[0];
    if (!first) return { how: 'none', text: 'You have no ' + need.material + '.', spools: [] };
    if (first.how === 'none') return { how: 'none', text: 'None of yours is close to this ' + format.colorName(need.color).toLowerCase() + '.', 
      spools: format.colorDistance(first.spool.color, need.color) < WORTH_A_LOOK ? [first] : [] };
    var lasts = !(need.grams > first.spool.left_grams);
    return {
      how: lasts ? first.how : 'low', spools: best.filter(function (s) { return s.how !== 'none'; }),
      text: (first.how === 'same' ? 'You have this one.' : 'Yours is a slightly different shade.') + (lasts ? '' : ' It needs ' + format.grams(need.grams) + ', that won’t last.')
    };
  }

  function needed(state, need) {
    var told = advice(state, need);
    return h('li', { 'class': 'need', 'data-how': told.how },
      h('div', { 'class': 'need-head' }, format.swatch(need.color), h('strong', null, format.colorName(need.color) + ' ' + need.material),
        need.grams > 0 && h('span', { 'class': 'quiet' }, format.grams(need.grams))),
      h('p', null, dom.icon(told.how === 'same' || told.how === 'shade' ? 'check' : 'alert'), told.text),
      told.spools.map(function (s) {
        return h('button', { type: 'button', 'class': 'take', onclick: function () { point(s.spool.id); } }, format.swatch(s.spool.color),
          h('span', null, (told.how === 'none' ? 'Closest: ' : '') + title(s.spool)), h('b', null, spot.where(state, s.spool)));
      }),
      told.how === 'none' && buy(need));
  }

  function buy(need) {
    if (!need.advice.buy.length) return h('p', { 'class': 'buy' }, format.swatch(need.color), h('span', null, 'Look for ' + need.material + ' close to ' + need.color + '.'));
    return need.advice.buy.map(function (p) {
      return h('p', { 'class': 'buy' }, format.swatch(p.color), h('span', null, 'Get ', h('b', null, 'Bambu ' + p.line + ', ' + p.name), ' (' + p.code + ')'));
    });
  }

  // Flashes the spool in the shelf or the list.
  function point(id) {
    var node = document.querySelector('#content [data-spool="' + CSS.escape(id) + '"]');
    if (!node) return;
    node.scrollIntoView({ block: 'nearest', inline: 'nearest' });
    node.classList.remove('pointed');
    void node.offsetWidth; // so it starts over
    node.classList.add('pointed');
    node.focus({ preventScroll: true });
  }

  function finder(state) {
    function ask() {
      wanted = { color: color.value, material: material.value };
      Fleet.bridge.post({ type: 'spool.find', color: wanted.color, material: wanted.material });
    }
    var color = h('input', { type: 'color', value: wanted.color, 'aria-label': 'Colour to find', onchange: ask });
    var kinds = Array.from(new Set(['PLA'].concat(state.spools.map(function (s) { return s.material; }))));
    var material = h('select', { 'aria-label': 'Material', onchange: ask }, kinds.map(function (m) { return h('option', { value: m }, m); }));
    material.value = kinds.indexOf(wanted.material) < 0 ? 'PLA' : wanted.material;
    return h('section', null, h('h2', null, 'Find a colour'),
      h('div', { 'class': 'finder' }, color, material, dom.button('Find', null, ask)),
      found && h('ul', { 'class': 'needs' }, needed(state, { color: found.color, material: found.material, grams: 0, advice: found.advice })));
  }

  function size(state) {
    var rows = h('input', { type: 'number', min: 1, max: 26, value: state.rows, 'aria-label': 'Rows' });
    var columns = h('input', { type: 'number', min: 1, max: 40, value: state.columns, 'aria-label': 'Spools in a row' });
    function send() { Fleet.bridge.post({ type: 'shelf.resize', rows: Number(rows.value), columns: Number(columns.value) }); }
    rows.addEventListener('change', send);
    columns.addEventListener('change', send);
    return h('span', { 'class': 'shelf-size' }, rows, 'rows of', columns);
  }

  function unlisted(state, found) {
    var slot = found.slot;
    return h('li', { 'class': 'unknown' }, format.swatch(slot.color),
      h('span', { 'class': 'spool-name' }, h('strong', null, format.colorName(slot.color) + ' ' + slot.material), h('span', { 'class': 'quiet' }, found.printer.name + ', ' + slot.label)),
      dom.button('Add this spool', 'plus', function () {
        Workshop.editor.open(state, { color: slot.color.slice(0, 7), material: slot.material || 'PLA', name: slot.name || '', opened: true,
          left_grams: slot.remaining_percent >= 0 ? slot.remaining_percent * 10 : 1000, printer: found.printer.id, unit: slot.unit, index: slot.index });
      }));
  }

  function draw(state) {
    var inPrinters = state.spools.filter(function (s) { return s.printer; });
    var homeless = state.spools.filter(function (s) { return !s.printer && !s.spot; });
    var unknown = spot.unknownSlots(state);
    var total = state.spools.reduce(function (sum, s) { return sum + s.left_grams; }, 0);
    var count = state.spools.length;
    return h('div', { 'class': 'split' },
      h('div', { 'class': 'split-main', 'data-scroll': 'main' },
        h('section', null, h('h2', null, 'Shelf', count > 0 && h('span', { 'class': 'quiet' }, count + (count === 1 ? ' spool, ' : ' spools, ') + (total / 1000).toFixed(1) + ' kg'), size(state)), shelf(state)),
        (inPrinters.length > 0 || unknown.length > 0) && h('section', null, h('h2', null, 'In the printers'), list(state, inPrinters),
          h('ul', { 'class': 'spools' }, unknown.map(function (u) { return unlisted(state, u); }))),
        homeless.length > 0 && h('section', null, h('h2', null, 'No spot yet'), list(state, homeless))),
      h('aside', { 'class': 'split-side', 'data-scroll': 'side' },
        state.project && state.project.needs.length > 0 && h('section', null, h('h2', null, 'For ' + (state.project.name || 'this project')),
          h('ul', { 'class': 'needs' }, state.project.needs.map(function (n) { return needed(state, n); }))),
        finder(state)));
  }

  Workshop.sections = [];
  Workshop.sections.push({
    key: 'spools', name: 'Spools', draw: draw,
    part: function (state) { return [state.spools, state.printers, state.rows, state.columns, state.project && [state.project.name, state.project.needs], found]; },
    actions: function () { return [dom.button('Add spool', 'plus', function () { Workshop.editor.open(Workshop.state, {}); }, 'btn--primary')]; }
  });
  Workshop.onFound = function (message) { found = message; };
})(window.Workshop);
