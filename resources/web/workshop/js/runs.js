// Every print that went out from here, and what was different when one failed.
(function (Workshop) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h, format = Fleet.format, money = Workshop.money;

  var HOW = { printing: ['clock', 'Printing now'], done: ['check', 'Finished'], stopped: ['close', 'Stopped'], bad: ['alert', 'Came out wrong'] };
  var chosen = '', detail = null;

  function day(when) {
    var date = new Date(when * 1000);
    return date.toLocaleDateString(undefined, { month: 'short', day: 'numeric' }) + ', ' + date.toLocaleTimeString([], { hour: 'numeric', minute: '2-digit' });
  }

  function word(run) { return run.how === 'stopped' ? 'Stopped at ' + Math.round(run.progress * 100) + '%' : HOW[run.how][1]; }

  // What went into it so far. Packing only counts for what he sells.
  function costOf(state, run) {
    var filament = (run.filaments.length ? run.filaments : [{ grams: run.grams }]).map(function (f) {
      var spool = state.spools.filter(function (s) { return s.id === f.spool; })[0];
      return { grams: f.grams * run.progress, perKg: money.perKg(spool, state.costs.filament_per_kg) };
    });
    return money.add(filament, run.seconds / 3600, Object.assign({}, state.costs, { packing: 0 })).total;
  }

  function picture(run) { return run.picture ? h('img', { src: run.picture, alt: '' }) : h('span', { 'class': 'no-picture' }, dom.icon('printer')); }

  function choose(id) {
    chosen = id;
    detail = null;
    Fleet.bridge.post({ type: 'run.show', id: id });
  }

  function compared(run) {
    if (!detail || detail.id !== run.id) return null;
    if (!detail.noted) return h('p', { 'class': 'quiet' }, 'This one is from before settings were kept.');
    var failed = run.how === 'stopped' || run.how === 'bad';
    if (!detail.other) return failed ? h('p', { 'class': 'quiet' }, 'None of these has worked yet, so there is nothing to compare it with.') : null;
    var heading = 'Compared with the one that ' + (failed ? 'worked' : 'failed') + ', ' + detail.other.printer + ', ' + day(detail.other.when);
    if (!detail.differences.length) return [h('h3', null, heading), h('p', { 'class': 'quiet' }, 'The same settings. Look at the bed, the spools or the model.')];
    return [h('h3', null, heading), h('table', null,
      h('thead', null, h('tr', null, h('th', null, 'Setting'), h('th', null, 'This one'), h('th', null, failed ? 'Worked' : 'Failed'))),
      h('tbody', null, detail.differences.map(function (d) {
        return h('tr', null, h('th', null, d.label), h('td', { 'class': failed ? 'no' : 'ok' }, d['this'] || 'Not set'), h('td', { 'class': failed ? 'ok' : 'no' }, d.other || 'Not set'));
      })))];
  }

  function card(state, run) {
    var remark = h('input', { type: 'text', value: run.remark, placeholder: 'What happened?', 'aria-label': 'What happened', 'data-focus': 'remark', onchange: judge });
    var bad = h('input', { type: 'checkbox', checked: run.how === 'bad', 'data-focus': 'bad', onchange: judge });
    function judge() {
      Fleet.bridge.post({ type: 'run.judge', id: run.id, bad: bad.checked, remark: remark.value.trim() });
      Fleet.bridge.post({ type: 'run.show', id: run.id });
    }
    return h('div', { 'class': 'run-card' }, picture(run),
      h('h2', null, run.title), h('p', { 'class': 'quiet' }, run.printer + ', ' + day(run.when)),
      h('p', null, word(run) + (run.seconds > 0 ? (run.how === 'printing' ? ' for ' : ' after ') + format.duration(run.seconds) : '') + ', about ' + money.dollars(costOf(state, run)) + (run.how === 'printing' ? ' so far' : '')),
      h('ul', { 'class': 'run-colors' }, run.filaments.map(function (f) {
        return h('li', null, format.swatch(f.color), format.colorName(f.color) + ' ' + f.material, h('span', { 'class': 'quiet' }, format.grams(f.grams)));
      })),
      run.how !== 'printing' && h('div', { 'class': 'judge' }, run.how !== 'stopped' && h('label', { 'class': 'check' }, bad, 'It came out wrong'), remark),
      compared(run),
      run.can_open && dom.button('Open the project', null, function () { Fleet.bridge.post({ type: 'run.open', id: run.id }); }));
  }

  function draw(state) {
    if (!state.runs.length) return h('div', { 'class': 'nothing' }, h('strong', null, 'No prints yet'), h('p', null, 'Whatever you send to a printer from Fleet shows up here.'));
    var run = state.runs.filter(function (r) { return r.id === chosen; })[0];
    if (!run) { run = state.runs[0]; choose(run.id); }
    return h('div', { 'class': 'split' },
      h('ul', { 'class': 'split-main runs', 'data-scroll': 'main' }, state.runs.map(function (r) {
        return h('li', null, h('button', { type: 'button', 'class': 'run', 'data-how': r.how, 'data-focus': r.id, 'aria-current': String(r === run), onclick: function () { choose(r.id); Workshop.redraw(); } },
          picture(r), h('span', { 'class': 'spool-name' }, h('strong', null, r.title), h('span', { 'class': 'quiet' }, r.remark || r.printer)),
          h('span', { 'class': 'run-how' }, dom.icon(HOW[r.how][0]), word(r)), h('span', { 'class': 'quiet' }, day(r.when))));
      })),
      h('aside', { 'class': 'split-side', 'data-scroll': 'side' }, card(state, run)));
  }

  Workshop.sections.push({ key: 'runs', name: 'Print history', draw: draw, part: function (state) { return [state.runs, state.costs, chosen, detail]; } });
  Workshop.onRun = function (message) { if (message.id === chosen) detail = message; };
})(window.Workshop);
