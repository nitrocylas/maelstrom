// Sending the open plate: pick printers, watch each one slice, check the colours, send.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format, store = Fleet.store;

  var TOOLPATH_TURNS = 3;
  var VERDICT_ORDER = ['ready', 'close', 'unknown', 'missing', 'too_big'];
  var MISSING_SHOWN = 2;
  var NO_WASTE_GRAMS = 0.05; // would read "0.0 g"

  var dialog = null;
  var body, foot, title, problem;
  var step = 'pick';
  var picked = new Set();
  var plate = 1;
  var levelBed = true;
  var drawn = null;         // what the pick list or the footer was last drawn from
  var check = null;         // the app's last `check`: which printers can take the plate
  var checkedFor = null;    // what that was asked for
  var order = null;         // {plate, ids}, the pick list with the best printers first
  var sections = new Map(); // printer id -> {node, key, path, percent}

  function open(id) {
    if (dialog) return;
    var running = Array.from(store.jobs.values()).length > 0;
    picked = new Set(id ? [id] : []);
    plate = Math.min(plate, store.plateCount());
    check = checkedFor = order = null;
    title = h('h2', { id: 'send-title', tabindex: -1, autofocus: true });
    body = h('div', { 'class': 'dialog-body' });
    foot = h('div', { 'class': 'dialog-foot' });
    problem = h('p', { 'class': 'form-error', role: 'alert' });
    dialog = h('dialog', { 'class': 'dialog dialog--wide', 'aria-labelledby': 'send-title' },
      h('header', { 'class': 'dialog-head' }, title,
        dom.iconButton('Close', 'close', function () { dialog.close(); }, 'btn--quiet')), body, problem, foot);
    dialog.addEventListener('close', closed);
    document.body.appendChild(dialog);
    go(running && !id ? 'jobs' : 'pick');
    dialog.showModal();
  }

  // From the Print button next to Slice.
  function openPlate(number, preset) {
    if (!store.loaded) return;
    plate = Math.min(Math.max(1, number), store.plateCount());
    dropOldReviews();
    if (!dialog) open();
    var fits = Array.from(store.printers.values()).filter(function (p) {
      return p.record.printer_preset === preset && store.isFree(p.status) && !whyNot(p);
    });
    // With two of the same printer free it is his pick.
    picked = new Set(fits.length === 1 ? [fits[0].record.id] : []);
    check = checkedFor = order = null;
    go('pick');
  }

  // He comes from Prepare, so what was sliced before may be another version of the plate. Left in the list it
  // blocked the printer and could still be sent. What sits in the queue is meant to stay as it is.
  function dropOldReviews() {
    Array.from(store.jobs.values()).forEach(function (job) {
      if (job.stage !== 'review' || job.queued || job.sent) return;
      store.jobs.delete(job.printer);
      Fleet.bridge.post({ type: 'job.cancel', printer: job.printer });
    });
  }

  function closed() {
    dialog.remove();
    dialog = null;
    sections.clear();
    // Finished ones have been seen now. Anything still going keeps its line in the printer's row.
    store.jobs.forEach(function (job, id) { if (!store.jobActive(job)) store.jobs.delete(id); });
    Fleet.app.refresh();
  }

  function go(next) {
    step = next;
    sections.clear();
    body.textContent = problem.textContent = '';
    drawn = null;
    update();
    body.scrollTop = 0;
    title.focus(); // the button that brought him here is gone
  }

  function update() {
    if (!dialog) return;
    keepFocus(step === 'pick' ? drawPick : drawJobs);
  }

  // Redrawing would throw keyboard users back to the top, so find the same control again.
  function keepFocus(draw) {
    var key = document.activeElement && dialog.contains(document.activeElement) && document.activeElement.dataset.focus;
    draw();
    var again = key && dialog.querySelector('[data-focus="' + CSS.escape(key) + '"]');
    if (again && again !== document.activeElement) again.focus({ preventScroll: true });
  }

  // ---- picking

  function whyNot(printer) {
    if (!store.isReachable(printer.status)) return format.state(printer.status.state || 'offline').word;
    if (store.jobActive(store.jobs.get(printer.record.id))) return 'A job is already on its way';
    return '';
  }

  // Asks again whenever something changed that the answer depends on.
  function askCheck() {
    var key = JSON.stringify([store.project, plate, Array.from(store.printers.values()).map(function (p) {
      return [p.record.id, p.record.printer_preset, store.isReachable(p.status), p.status.slots_known, p.status.slots];
    })]);
    if (key === checkedFor) return;
    checkedFor = key;
    Fleet.bridge.post({ type: 'job.check', plate: plate });
  }

  function onCheck(message) {
    if (!dialog || message.plate !== plate) return;
    check = message;
    // Sorted once per plate. A list that moves while he reaches for a checkbox is worse than a stale order.
    if (check.filaments && (!order || order.plate !== plate)) order = { plate: plate, ids: bestFirst(Array.from(store.printers.values())) };
    update();
  }

  function verdictOf(id) {
    return check && check.plate === plate && check.printers.filter(function (p) { return p.printer === id; })[0];
  }

  function bestFirst(printers) {
    var rank = function (printer) {
      var found = verdictOf(printer.record.id);
      var place = VERDICT_ORDER.indexOf(found ? found.verdict : 'unknown');
      return store.isFree(printer.status) && !whyNot(printer) ? place : place + VERDICT_ORDER.length;
    };
    return printers.map(function (p) { return { id: p.record.id, rank: rank(p) }; })
      .sort(function (a, b) { return a.rank - b.rank; }).map(function (p) { return p.id; });
  }

  function inOrder() {
    var printers = Array.from(store.printers.values());
    if (!order) return printers;
    var at = function (p) { var i = order.ids.indexOf(p.record.id); return i < 0 ? order.ids.length : i; };
    return printers.sort(function (a, b) { return at(a) - at(b); });
  }

  function verdictText(found, count) {
    if (found.verdict === 'too_big') return 'Too big for this bed';
    if (found.verdict === 'unknown') return 'Doesn’t say what is loaded';
    if (found.verdict === 'close') return count === 1 ? 'The colour is only close' : 'The colours are only close';
    if (found.verdict === 'missing') {
      var names = found.missing.map(function (f) { return format.colorName(f.color).toLowerCase() + ' ' + f.material; });
      var more = names.length - MISSING_SHOWN;
      return 'Missing: ' + names.slice(0, MISSING_SHOWN).join(', ') + (more > 0 ? ' and ' + more + ' more' : '');
    }
    if (count === 1) return 'The colour is loaded';
    return count === 2 ? 'Both colours loaded' : 'All ' + count + ' colours loaded';
  }

  function verdictLine(id) {
    var found = verdictOf(id);
    if (!found || !check.filaments) return null;
    var icon = { ready: 'check', unknown: null }[found.verdict];
    return h('span', { 'class': 'pick-verdict', 'data-verdict': found.verdict },
      icon !== null && dom.icon(icon || 'alert'), verdictText(found, check.filaments));
  }

  function drawPick() {
    dom.setText(title, 'Send the plate');
    var project = store.project;
    if (!project) {
      dom.replace(body, h('p', { 'class': 'plain' }, 'The plate is empty. Add a model in Prepare first.'));
      dom.replace(foot, dom.button('Close', null, function () { dialog.close(); }));
      return;
    }
    askCheck();
    // Status keeps coming in while he chooses. Redraw only on a real change, or an open menu would snap shut.
    var key = JSON.stringify([project, plate, check, order, Array.from(picked), store.jobs.size, Array.from(store.printers.values()).map(function (p) {
      return [p.record, p.status.state, p.status.slots, whyNot(p)];
    })]);
    if (key === drawn) return;
    drawn = key;
    var count = store.plateCount();
    var usable = 0;
    dom.replace(body, [
      h('div', { 'class': 'project' },
        h('strong', null, project.name || 'Untitled project'),
        h('ul', { 'class': 'project-colors' }, (project.filaments || []).map(function (f) {
          return h('li', null, format.swatch(f.color), format.colorName(f.color) + ' ' + f.material);
        })),
        count > 1 && plateSelect(count)),
      h('ul', { 'class': 'picks' }, inOrder().map(function (printer) {
        var id = printer.record.id, why = whyNot(printer), noPreset = !printer.record.printer_preset;
        if (why || noPreset) picked.delete(id); else usable++;
        var state = printer.status.state || 'offline';
        var box = h('input', { type: 'checkbox', id: 'pick-' + id, 'data-focus': 'pick-' + id, checked: picked.has(id), disabled: !!(why || noPreset),
          onchange: function () { if (box.checked) picked.add(id); else picked.delete(id); update(); } });
        return h('li', { 'data-state': state }, box,
          h('label', { 'for': 'pick-' + id }, h('strong', null, printer.record.name),
            h('span', { 'class': 'state' }, dom.icon(format.state(state).icon), why && store.isReachable(printer.status) ? why : format.state(state).word)),
          h('div', { 'class': 'pick-loaded' },
            h('span', { 'class': 'pick-slots' }, (printer.status.slots || []).filter(function (s) { return s.loaded; })
              .map(function (s) { return format.swatch(s.color); })),
            verdictLine(id)),
          noPreset
            ? dom.button('Choose a preset', 'edit', function () { dialog.close(); Fleet.editor.edit(id); })
            : h('span', { 'class': 'pick-preset' }, printer.record.printer_preset));
      })),
      !usable && h('p', { 'class': 'plain' }, 'None of your printers can take a job right now.')
    ]);
    var go1 = dom.button(picked.size > 1 ? 'Slice for ' + picked.size + ' printers' : 'Slice', null, prepare, 'btn--primary');
    go1.disabled = !picked.size;
    go1.dataset.focus = 'slice';
    dom.replace(foot, [
      store.jobs.size > 0 && dom.button('Back to the jobs', 'back', function () { go('jobs'); }, 'btn--quiet push'),
      dom.button('Cancel', null, function () { dialog.close(); }), go1]);
  }

  function plateSelect(count) {
    var names = Array.isArray(store.project.plates) ? store.project.plates : [];
    var select = h('select', { 'data-focus': 'plate', onchange: function () { plate = Number(select.value); update(); } });
    for (var i = 1; i <= count; i++) {
      var name = names[i - 1] && (names[i - 1].name || (typeof names[i - 1] === 'string' && names[i - 1]));
      select.appendChild(h('option', { value: i }, name ? i + ': ' + name : 'Plate ' + i));
    }
    select.value = String(plate);
    return h('label', { 'class': 'plate-select' }, 'Plate', select);
  }

  function prepare() { prepareFor(Array.from(picked), plate); picked.clear(); go('jobs'); }

  function prepareFor(ids, number) {
    resetCopies();
    ids.forEach(function (id) { store.jobs.set(id, { printer: id, stage: 'waiting', progress: 0, plate: number }); });
    Fleet.bridge.post({ type: 'job.prepare', printers: ids, plate: number });
  }

  // ---- jobs

  function slotsOf(id) { return store.printers.get(id).status.slots || []; }

  // Pairs and leftovers in one list, in the project's own order.
  function pairs(job) {
    return (job.assignments || []).map(function (a) { return { filament: a.filament, slot: a.slot }; })
      .concat((job.unmatched || []).map(function (f) { return { filament: f, slot: null }; }))
      .sort(function (a, b) { return a.filament.index - b.filament.index; });
  }

  function sameSlot(a, b) { return !!a && !!b && a.unit === b.unit && a.index === b.index; }

  // Printers that don't say what is loaded can't be checked, so that alone doesn't stop them.
  function missingFilament(job) { return (job.unmatched || []).length > 0 && slotsOf(job.printer).length > 0; }

  // A printer tells how full a spool is, not how heavy, so this is a hint and never stops him.
  function lowNote(job, filament) {
    var low = (job.low || []).filter(function (l) { return l.filament === filament.index; })[0];
    if (!low) return '';
    return 'Might run out: ' + (low.left >= 1 ? 'about ' + format.grams(low.left) : 'almost nothing') + ' left, needs ' + format.grams(low.needed) + '.';
  }

  // The K2 purges by itself at every colour change. The slicer never sees that filament.
  function purgesItself(job) { return store.printers.get(job.printer).record.kind === 'creality' && job.filament_changes > 0; }

  function wasteText(job) {
    var parts = [], own = purgesItself(job);
    if (job.waste_grams >= NO_WASTE_GRAMS) parts.push(format.grams(job.waste_grams) + ' of it is waste' + (own ? ', plus the printer’s own purge.' : '.'));
    else if (own) parts.push('The printer’s own purge comes on top.');
    if (job.filament_changes > 0) parts.push(job.filament_changes + (job.filament_changes === 1 ? ' colour change.' : ' colour changes.'));
    return parts.join(' ');
  }

  // The only one with the lowest value, or null when it is a tie or somebody's value isn't known.
  function soleBest(jobs, valueOf) {
    var values = jobs.map(valueOf);
    if (values.some(function (v) { return v === null; })) return null;
    var best = Math.min.apply(null, values);
    return values.indexOf(best) === values.lastIndexOf(best) ? jobs[values.indexOf(best)] : null;
  }

  // What sets one printer apart when several are ready with the same plate.
  function marksOf(job) {
    var rivals = readyJobs().filter(function (j) { return !j.queued && j.plate === job.plate; });
    if (rivals.length < 2 || rivals.indexOf(job) < 0) return [];
    var quickest = soleBest(rivals, function (j) { return j.seconds > 0 ? Math.round(j.seconds / 60) : null; });
    var cleanest = soleBest(rivals, function (j) { return j.waste_grams >= 0 ? Math.round(j.waste_grams) : null; });
    return [quickest === job && 'Quickest', cleanest === job && !purgesItself(job) && 'Least waste'].filter(Boolean);
  }

  // ---- several of the same

  var MOST_COPIES = 99; // FleetQueue::MAX_COPIES
  var copies = 1;
  var copiesBox = h('input', { type: 'number', min: 1, max: MOST_COPIES, value: 1, 'data-focus': 'copies', oninput: function () {
    copies = Math.min(MOST_COPIES, Math.max(1, Math.round(Number(copiesBox.value)) || 1));
    update();
  } });

  function resetCopies() { copies = 1; copiesBox.value = 1; }

  // A printer that has no slot for every colour can't take any.
  function copyJobs() { return readyJobs().filter(function (job) { return !job.queued && job.seconds > 0 && !missingFilament(job); }); }

  // {printer id: {count, done}}, empty for a single print.
  function sharedOut() {
    var shares = {};
    if (copies < 2) return shares;
    Fleet.copies.share(copies, copyJobs().map(function (job) {
      var printer = store.printers.get(job.printer);
      var queued = printer.queue.reduce(function (sum, q) { return sum + (q.seconds || 0) * (q.copies || 1); }, 0);
      return { id: job.printer, wait: (store.isFree(printer.status) ? 0 : Math.max(0, printer.status.seconds_left || 0)) + queued, each: job.seconds };
    })).forEach(function (s) { shares[s.id] = s; });
    return shares;
  }

  function shareText(job) {
    var mine = sharedOut()[job.printer];
    if (!mine) return '';
    return mine.count ? mine.count + ' of ' + copies + ' print here' : 'None of them print here, the others are quicker';
  }

  // Several from one spool. What a single print needs is in job.low already.
  function copyShortage(job) {
    var mine = sharedOut()[job.printer];
    if (!mine || mine.count < 2) return '';
    var short = (job.assignments || []).filter(function (a) { return a.left >= 0 && a.filament.grams * mine.count > a.left; })[0];
    if (!short) return '';
    return format.colorName(short.filament.color) + ' lasts for ' + Math.floor(short.left / short.filament.grams) + ' of these ' + mine.count + '. Have the next spool ready.';
  }

  function canStart(job) { return store.isFree(store.printers.get(job.printer).status) && !missingFilament(job); }

  // A free printer with jobs waiting only needs its bed cleared, so this one can go behind them.
  function canQueue(job) {
    var printer = store.printers.get(job.printer);
    return !job.queued && (!store.isFree(printer.status) || printer.queue.length > 0);
  }

  function drawJobs() {
    var jobs = Array.from(store.jobs.values());
    sections.forEach(function (section, id) {
      if (!store.jobs.has(id)) { section.node.remove(); sections.delete(id); }
    });
    if (!jobs.length) { go('pick'); return; }
    jobs.forEach(function (job) {
      var printer = store.printers.get(job.printer);
      var section = sections.get(job.printer);
      var key = JSON.stringify([job.stage, job.sent, job.start, job.error, job.assignments, job.unmatched, job.uncertain, job.loose, job.seconds,
        job.grams, job.waste_grams, job.filament_changes, job.low, marksOf(job), shareText(job), copyShortage(job), job.checks, job.look, printer.status.state, takenBy(job, printer), canQueue(job), job.stage === 'review' && printer.status.slots]);
      if (!section) {
        section = { node: h('section', { 'class': 'job' }) };
        sections.set(job.printer, section);
        body.appendChild(section.node);
      }
      if (section.key !== key) { section.key = key; drawJob(section, job, printer); }
      if (section.path) {
        section.path.set(job.progress);
        dom.setText(section.percent, format.percent(job.progress));
      }
    });
    drawFoot(jobs);
  }


  // What became of a job that was started, null for any other.
  function takenBy(job, printer) { return job.stage === 'done' && job.start ? format.taken(printer.status) : null; }

  function drawJob(section, job, printer) {
    var look = job.sent ? format.stage('uploading') : format.stage(job.stage);
    var working = job.stage === 'slicing' || job.stage === 'uploading';
    var name = printer.record.name;
    section.path = working ? Fleet.toolpath.create(TOOLPATH_TURNS) : null;
    section.percent = working ? h('span', { 'class': 'job-percent' }) : null;
    section.node.dataset.stage = job.stage;
    section.node.setAttribute('aria-label', name);

    var word = look.word;
    var reviewing = job.stage === 'review' && !job.sent;
    var wrongColour = reviewing && (job.uncertain || problems(job).some(Boolean));
    if (wrongColour || (reviewing && (job.low || []).length)) {
      section.node.dataset.stage = 'check';
      look = { icon: 'alert' };
      word = wrongColour ? 'Check the colours' : 'Check the spools';
    }
    if (job.stage === 'done' && !job.start) word = 'Sent. Start it from the printer’s screen.';
    var taken = takenBy(job, printer);
    if (taken) {
      look = taken;
      word = taken.word;
      if (taken.stopped) section.node.dataset.stage = 'check';
    }
    var estimate = job.stage === 'review' && job.seconds > 0 &&
      format.duration(job.seconds) + (job.grams > 0 ? ', ' + format.grams(job.grams) : '');
    var stop = { waiting: 'Cancel', slicing: 'Cancel', uploading: 'Cancel', review: job.queued ? 'Back to the queue' : 'Discard' }[job.stage];

    dom.replace(section.node, [
      h('div', { 'class': 'job-head' },
        section.path && section.path.node,
        h('h3', null, name),
        job.title && h('p', { 'class': 'job-estimate' }, job.title),
        h('p', { 'class': 'state', role: 'status' }, dom.icon(look.icon), word, section.percent),
        estimate && h('p', { 'class': 'job-estimate' }, estimate),
        marksOf(job).map(function (mark) { return h('p', { 'class': 'job-mark' }, dom.icon('check'), mark); }),
        !job.sent && stop && dom.button(stop, 'close', function () {
          Fleet.bridge.post({ type: 'job.cancel', printer: job.printer });
          this.disabled = true;
        }, 'btn--quiet')),
      reviewing && wasteText(job) && h('p', { 'class': 'job-waste' }, wasteText(job)),
      taken && taken.stopped && h('p', { 'class': 'warn' }, dom.icon('alert'), taken.why),
      job.stage === 'failed' && h('div', { 'class': 'job-failed' },
        h('p', null, job.error || 'It didn’t work, and the printer didn’t say why.'),
        job.queued ? h('p', { 'class': 'quiet' }, 'It is still in the queue.')
          : dom.button(printer.status.plate_waiting ? 'Plate is clear, try again' : 'Try again', 'retry', function () {
            if (printer.status.plate_waiting) Fleet.bridge.post({ type: 'printer.plate_clear', id: job.printer });
            prepareFor([job.printer], job.plate || plate); update(); Fleet.app.refresh();
          })),
      reviewing && review(job, printer)
    ]);
  }

  function review(job, printer) {
    var list = pairs(job);
    var slots = slotsOf(job.printer);
    var notes = [];
    if (missingFilament(job)) notes.push('The material for some colours isn’t loaded. Pick a slot for each' + (job.loose ? ' and Maelstrom remembers it' : '') + ', or send it without starting.');
    if (!slots.length && list.length) notes.push('This printer doesn’t say what is loaded. Check the spools yourself before you start it.');
    if (!store.isFree(printer.status)) {
      notes.push(format.state(printer.status.state).word + ' right now, so it can’t start yet.' +
        (canQueue(job) ? ' Add it to the queue to start it later from this page.' : ''));
    }
    if (printer.status.state === 'finished') notes.push('The last print may still be on the bed. Clear it before you start.');
    var wrong = problems(job);
    var rows = h('div', { 'class': 'pairs' }, list.map(function (pair, i) { return pairRow(job, pair, slots, wrong[i]); }));
    var checks = checkList(job);
    if (copyShortage(job)) notes.unshift(copyShortage(job));
    return [
      shareText(job) && h('p', { 'class': 'job-share' }, shareText(job)),
      job.look ? h('div', { 'class': 'look' }, h('figure', null, h('img', { src: job.look.full, alt: 'The plate in the colours of the loaded spools' }),
        h('figcaption', null, 'In the colours that are loaded')), h('div', null, rows, checks)) : [rows, checks],
      notes.map(function (text) { return h('p', { 'class': 'warn' }, dom.icon('alert'), text); }),
      printer.status.plate_waiting && dom.button('Plate is clear', 'check', function () {
        this.disabled = true;
        Fleet.bridge.post({ type: 'printer.plate_clear', id: job.printer });
      })
    ];
  }

  function checkList(job) {
    if (!(job.checks || []).length) return null;
    return h('ul', { 'class': 'checks' }, job.checks.map(function (check) {
      return h('li', { 'data-ok': String(check.ok) }, dom.icon(check.ok ? 'check' : 'alert'), h('strong', null, check.title), h('span', null, check.text));
    }));
  }

  // The app says which pairs are off. An older one only says that some are, then it is at least the worst one.
  function looseMatches(list, loose) {
    if (loose) return list.filter(function (p) { return p.slot && loose.indexOf(p.filament.index) >= 0; });
    var rated = list.filter(function (p) { return p.slot; }).map(function (p) {
      return { pair: p, distance: format.colorDistance(p.filament.color, p.slot.color) };
    }).sort(function (a, b) { return b.distance - a.distance; });
    return rated.filter(function (r, i) { return i === 0 || r.distance > format.NOTICEABLE_DISTANCE; }).map(function (r) { return r.pair; });
  }

  function closestNote(pair) {
    var loaded = format.colorName(pair.slot.color).toLowerCase();
    return loaded === format.colorName(pair.filament.color).toLowerCase()
      ? pair.slot.label + ' is a noticeably different ' + loaded + '.'
      : 'Closest colour loaded is ' + loaded + '.';
  }

  // One warning per pair, worst first, '' when it is fine. Same order as pairs().
  function problems(job) {
    var list = pairs(job), hasSlots = slotsOf(job.printer).length > 0;
    var loose = job.uncertain ? looseMatches(list, job.loose) : [];
    return list.map(function (pair) {
      var slot = pair.slot, material = pair.filament.material;
      if (!slot) return hasSlots ? 'No ' + material + ' is loaded for this. Pick a slot or load it.' : '';
      if (list.some(function (p) { return p !== pair && sameSlot(p.slot, slot); })) return 'Two colours use ' + slot.label + '.';
      if (slot.material && !sameBase(slot.material, material)) return slot.label + ' holds ' + slot.material + ', this was sliced for ' + material + '.';
      // Its material setting stays when the spool is taken off, so the printer can't tell.
      var note = loose.indexOf(pair) >= 0 ? closestNote(pair) : '';
      if (slot.external) return [note, 'This comes from the spool holder outside. Check that a spool is on it.'].filter(Boolean).join(' ');
      return note;
    });
  }

  function pairRow(job, pair, slots, problem) {
    var filament = pair.filament;
    var label = format.colorName(filament.color) + ' ' + filament.material;
    var group = 'pair-' + job.printer + '-' + filament.index;
    var notes = [problem, lowNote(job, filament)].filter(Boolean);

    return h('fieldset', { 'class': 'pair' },
      h('legend', { 'class': 'sr' }, 'Slot for ' + label),
      h('div', { 'class': 'pair-from' }, format.swatch(filament.color),
        h('div', null, h('span', null, label), filament.grams > 0 && h('span', { 'class': 'quiet' }, format.grams(filament.grams)))),
      slots.length > 0 && h('span', { 'class': 'pair-arrow' }, dom.icon('send')),
      h('div', { 'class': 'pair-to' },
        h('div', { 'class': 'choices' }, slots.filter(function (s) { return s.loaded || sameSlot(s, pair.slot); }).map(function (slot) {
          var input = h('input', {
            type: 'radio', name: group, 'class': 'sr', checked: sameSlot(slot, pair.slot),
            'data-focus': group + '-' + slot.unit + '-' + slot.index, 'aria-label': slot.label + ', ' + format.slotName(slot),
            onchange: function () { assign(job, filament, slot); }
          });
          return h('label', { 'class': 'choice', title: format.slotName(slot) }, input,
            format.spool(slot),
            h('span', { 'class': 'choice-label' }, slot.label), h('span', { 'class': 'choice-material' }, slot.loaded ? slot.material || '?' : 'Empty'));
        })),
        notes.map(function (text) { return h('p', { 'class': 'pair-problem' }, dom.icon('alert'), text); })));
  }

  // "PLA" and "Hyper PLA" or "PLA+" are the same stuff. PLA-CF is left to the app to judge.
  function sameBase(a, b) {
    var base = function (text) { return (text.toUpperCase().match(/PETG|PLA|ABS|ASA|TPU|PC|PA|PVA|PET|HIPS/) || [text.toUpperCase()])[0]; };
    return base(a) === base(b);
  }

  // Shown right away. The app's next `job` message has the last word.
  function assign(job, filament, slot) {
    var others = (job.assignments || []).filter(function (a) { return a.filament.index !== filament.index; });
    job.assignments = others.concat({ filament: filament, slot: slot });
    job.unmatched = (job.unmatched || []).filter(function (f) { return f.index !== filament.index; });
    job.low = (job.low || []).filter(function (l) { return l.filament !== filament.index; });
    Fleet.bridge.post({ type: 'job.assign', printer: job.printer, filament: filament.index, unit: slot.unit, index: slot.index });
    update();
  }

  function readyJobs() {
    return Array.from(store.jobs.values()).filter(function (j) { return j.stage === 'review' && !j.sent; });
  }

  function canStore(job) { return !store.isWorking(store.printers.get(job.printer).status); }

  function drawFoot(jobs) {
    var ready = readyJobs();
    var busy = jobs.some(function (j) { return store.jobActive(j); });
    var startable = ready.filter(canStart);
    var queueable = ready.filter(canQueue);
    var storable = ready.filter(canStore);
    var shareable = store.copies ? copyJobs() : [];
    var several = copies > 1 && shareable.length > 0;
    var colours = ready.some(function (job) { return pairs(job).length > 1; });
    var key = JSON.stringify([ready.length, startable.length, queueable.length, storable.length, busy, jobs.length, store.printers.size, shareable.length, several && copies, colours]);
    dom.setText(title, ready.length ? 'Check and send' : busy ? 'Sending the plate' : jobs.every(function (j) { return j.stage === 'queued'; }) ? 'In the queue' : 'Sent');
    if (!busy && jobs.some(function (j) { return j.stage === 'failed'; })) dom.setText(title, 'Not everything was sent');
    if (drawn === key) return;
    drawn = key;

    var more = store.printers.size > jobs.length && dom.button('Another printer', 'plus', function () { go('pick'); }, 'btn--quiet push');
    if (!ready.length) {
      dom.replace(foot, [more, dom.button(busy ? 'Hide' : 'Close', null, function () { dialog.close(); })]);
      return;
    }
    var box = h('input', { type: 'checkbox', checked: levelBed, 'data-focus': 'level', onchange: function () { levelBed = box.checked; } });
    var many = function (count) { return jobs.length > 1 ? ' ' + count : ''; };
    // The buttons outlive the jobs they were drawn for: every `job` message brings a new object.
    // With several colours the wrong pairing costs a whole print, so the button asks about exactly that.
    var start = dom.button((colours ? 'Colours are right, print' : 'Send and print') + (jobs.length > 1 ? ' on ' + startable.length : ''), 'play', function () { send(readyJobs().filter(canStart), true); }, 'btn--primary');
    start.disabled = !startable.length;
    start.dataset.focus = 'start';
    var only = dom.button('Send' + many('to ' + storable.length), 'upload', function () { send(readyJobs().filter(canStore), false); });
    only.disabled = !storable.length;
    only.dataset.focus = 'only';
    var queue = dom.button('Add to queue' + (ready.length > queueable.length ? ' (' + queueable.length + ')' : ''), 'clock', addToQueue,
      startable.length ? '' : 'btn--primary');
    queue.dataset.focus = 'queue';
    var count = shareable.length > 0 && h('label', { 'class': 'level copies' }, 'Copies', copiesBox);
    // The Creator is never levelled before a print, the app makes sure of that too.
    var level = ready.some(function (job) { return store.printers.get(job.printer).record.kind !== 'flashforge'; }) &&
      h('label', { 'class': 'level' }, box, 'Level the bed first');
    if (several) {
      var all = dom.button('Add ' + copies + ' to the queue', 'clock', queueCopies, 'btn--primary');
      all.dataset.focus = 'share';
      dom.replace(foot, [more, count, level, h('span', { 'class': 'quiet' }, 'Each one waits for your “Bed is clear, start”'), all]);
      return;
    }
    dom.replace(foot, [more, count, level, only, queueable.length > 0 && queue,
      (startable.length > 0 || !queueable.length) && start]);
  }

  function idsOf(jobs) { return jobs.map(function (job) { return job.printer; }); }

  // The H2C pauses on the wrong build plate, and an outdated slice prints the plate from before he changed it.
  // A failed tower or priming check is his call, not a block: he gets the reason and decides. A tower printed into a
  // part lost a K2 print because nothing asked, and unprimed nozzles cost two Deadpool panels on the Creator.
  var ASK_ABOUT = { tower_moves: true, unprimed: true, bed_type: true, outdated: true };
  function askAboutTower(jobs, go) {
    var warned = [];
    jobs.forEach(function (job) {
      (job.checks || []).forEach(function (check) {
        if (!ASK_ABOUT[check.key] || check.ok) return;
        var printer = store.printers.get(job.printer);
        warned.push((printer ? printer.record.name + ': ' : '') + check.text);
      });
    });
    if (!warned.length) return go();
    dom.confirmAction({
      title: 'Print it anyway?',
      body: warned.join(' '),
      keep: 'Don’t print',
      confirm: 'Print anyway'
    }).then(function (yes) { if (yes) go(); });
  }

  function addToQueue() {
    var jobs = readyJobs().filter(canQueue);
    askAboutTower(jobs, function () {
      problem.textContent = '';
      Fleet.bridge.post({ type: 'queue.add', printers: idsOf(jobs), level_bed: levelBed });
    });
  }

  function queueCopies() {
    var shares = sharedOut(), wanted = {};
    Object.keys(shares).forEach(function (id) { if (shares[id].count) wanted[id] = shares[id].count; });
    askAboutTower(readyJobs().filter(function (job) { return wanted[job.printer]; }), function () {
      problem.textContent = '';
      Fleet.bridge.post({ type: 'queue.add', printers: Object.keys(wanted), copies: wanted, level_bed: levelBed });
      resetCopies();
    });
  }

  function send(jobs, start) {
    if (!jobs.length) return;
    askAboutTower(jobs, function () {
      problem.textContent = '';
      jobs.forEach(function (job) { job.sent = true; });
      Fleet.bridge.post({ type: 'job.send', printers: idsOf(jobs), start: start, level_bed: levelBed });
      update();
    });
  }

  Fleet.send = {
    open: open,
    openPlate: openPlate,
    update: update,
    onCheck: onCheck,
    // He may have moved things around in Prepare while this was open in a hidden tab.
    checkAgain: function () { checkedFor = null; update(); },
    // After an error nothing may stay stuck on "Sending", otherwise the buttons never come back.
    // True when the dialog is open and shows it, since a notice on the page would be behind it.
    onError: function (text) {
      store.jobs.forEach(function (job) { if (job.stage === 'review') job.sent = false; });
      update();
      if (dialog) problem.textContent = text;
      return !!dialog;
    }
  };
})(window.Fleet);
