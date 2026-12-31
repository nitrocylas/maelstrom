// The second page: take a project from the PC, slice it for some printers, look it over and print it.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format;
  var ACTIVE = ['waiting', 'slicing', 'review', 'uploading', 'starting'];

  var files = null, parts = null, drawn = {};
  var plate = 1, picked = new Set(), checkedFor = '', projectFile = null;

  function show(root, state) {
    if (root.dataset.page !== 'print') {
      root.dataset.page = 'print';
      drawn = {};
      parts = { opening: h('div', null), jobs: h('div', null), project: h('section', { 'class': 'part' }) };
      files = Fleet.files.create(function (file) { choose(file); });
      dom.replace(root, [h('h1', null, 'Print'), parts.opening, parts.jobs, parts.project, files.node]);
    }
    files.update(state.recent);
    draw('opening', [state.opening, state.pc_asks], function () { return opening(state); });
    draw('jobs', [state.jobs, state.printers.map(function (p) { return [p.id, p.status.state, p.status.slots]; })], function () {
      return state.jobs.map(function (job) {
        var printer = state.printers.filter(function (p) { return p.id === job.printer; })[0];
        return printer && Fleet.jobs.box(job, printer, plate);
      });
    });
    askCheck(state);
    drawProject(state);
  }

  function draw(name, from, make) {
    var key = JSON.stringify(from);
    if (drawn[name] === key) return;
    drawn[name] = key;
    dom.replace(parts[name], make() || []);
  }

  function drawProject(state) {
    draw('project', [state.project, state.check, state.opening, state.jobs.map(function (j) { return [j.printer, j.stage]; }), state.printers.map(function (p) { return [p.id, p.status.state]; }),
      plate, Array.from(picked)], function () { return project(state); });
  }

  function opening(state) {
    if (state.pc_asks) return h('p', { 'class': 'warn' }, dom.icon('alert'), 'Maelstrom on the PC is asking something. Nothing opens until that is answered there.');
    return state.opening && h('p', { 'class': 'working', role: 'status' }, 'Opening ' + state.opening + ' on the PC');
  }

  function choose(file) {
    dom.confirmAction({ title: 'Open ' + file.name.replace(/\.3mf$/i, '') + '?', body: 'It opens in its own tab in Maelstrom on the PC. What is open there now stays open.', keep: 'Cancel', confirm: 'Open' })
      .then(function (yes) {
        if (!yes) return;
        window.scrollTo(0, 0);
        Fleet.app.run(null, 'file.open', { path: file.path });
      });
  }

  // Which printers have the colours. Asked again when something changed that it depends on.
  function askCheck(state) {
    if (!state.project || state.opening) return;
    if (state.project.file !== projectFile) { projectFile = state.project.file; plate = 1; picked.clear(); }
    plate = Math.min(plate, state.project.plates);
    var key = JSON.stringify([state.project, plate, state.printers.map(function (p) { return [p.id, p.status.slots, p.status.state === 'offline']; })]);
    if (key === checkedFor) return;
    checkedFor = key;
    Fleet.api.tell('job.check', { plate: plate }).catch(function () { checkedFor = ''; });
  }

  function verdict(state, id) {
    if (state.project.not_for.indexOf(id) >= 0) return 'This project isn’t set up for it';
    if (!state.check || state.check.plate !== plate || !state.check.filaments) return '';
    var found = state.check.printers.filter(function (p) { return p.printer === id; })[0];
    if (!found) return '';
    if (found.verdict === 'missing') return 'Missing: ' + found.missing.map(function (f) { return format.colorName(f.color).toLowerCase() + ' ' + f.material; }).join(', ');
    return { ready: 'The colours are loaded', close: 'The colours are only close', unknown: 'Doesn’t say what is loaded', too_big: 'Too big for this bed' }[found.verdict] || '';
  }

  function project(state) {
    var open = state.project;
    if (!open) return [h('h2', null, 'Open on the PC'), h('p', { 'class': 'quiet' }, 'Nothing. Pick a file below.')];
    var busy = function (id) { return state.jobs.some(function (j) { return j.printer === id && ACTIVE.indexOf(j.stage) >= 0; }); };
    var plates = open.plates > 1 && h('select', { 'aria-label': 'Plate', onchange: function () { plate = Number(plates.value); show(document.getElementById('view'), state); } },
      Array.from({ length: open.plates }, function (_, i) { return h('option', { value: i + 1 }, 'Plate ' + (i + 1) + ' of ' + open.plates); }));
    if (plates) plates.value = String(plate);
    var slice = dom.button('Slice', null, function () {
      var ids = Array.from(picked);
      picked.clear();
      window.scrollTo(0, 0);
      Fleet.app.run(this, 'job.prepare', { printers: ids, plate: plate });
    }, 'btn--primary btn--wide');
    slice.disabled = !picked.size || !!state.opening;
    return [h('h2', null, 'Open on the PC'), h('p', { 'class': 'job-name' }, open.name || 'Untitled project'),
      h('p', { 'class': 'colour-row' }, open.filaments.map(function (f) { return format.swatch(f.color); })), plates,
      h('ul', null, state.printers.map(function (printer) {
        var offline = ['offline', 'needs_auth'].indexOf(printer.status.state) >= 0, taken = busy(printer.id);
        var wrong = open.not_for.indexOf(printer.id) >= 0;
        if (offline || taken || wrong) picked.delete(printer.id);
        var box = h('input', { type: 'checkbox', checked: picked.has(printer.id), disabled: offline || taken || wrong, onchange: function () {
          if (box.checked) picked.add(printer.id); else picked.delete(printer.id);
          slice.disabled = !picked.size;
          drawn.project = ''; // the button and this box are right already
        } });
        return h('li', null, h('label', { 'class': 'line' }, box, h('span', null, h('strong', null, printer.name),
          h('span', { 'class': 'quiet' }, [format.state(printer.status.state).word, taken ? 'has a job already' : verdict(state, printer.id)].filter(Boolean).join('. ')))));
      })),
      open.not_for.length > 0 && h('p', { 'class': 'quiet' }, 'Set up for the ' + open.made_for + '. For another printer, pick it in Prepare on the PC.'),
      slice];
  }

  Fleet.print = { show: show };
})(window.Fleet);
