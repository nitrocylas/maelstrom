// Fleet.alone is the Android app without the PC: no queue there.
// Plates that are being sliced and sent, one box per printer. He looks over the colours here before anything prints.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format;
  // These cost whole prints before, so the last question spells them out. Same list as on the Fleet page.
  var ASK_ABOUT = ['tower_moves', 'unprimed', 'bed_type', 'outdated'];

  var levelBed = {}; // printer id -> false when he turned it off

  function sameSlot(a, b) { return !!a && !!b && a.unit === b.unit && a.index === b.index; }

  function pairs(job) {
    return (job.assignments || []).map(function (a) { return { filament: a.filament, slot: a.slot }; })
      .concat((job.unmatched || []).map(function (f) { return { filament: f, slot: null }; }))
      .sort(function (a, b) { return a.filament.index - b.filament.index; });
  }

  function isFree(printer) { return ['idle', 'finished'].indexOf(printer.status.state) >= 0; }
  function missing(job, printer) { return (job.unmatched || []).length > 0 && (printer.status.slots || []).length > 0; }

  function pairRow(job, printer, pair, all) {
    var filament = pair.filament, slot = pair.slot;
    var twice = slot && all.some(function (p) { return p !== pair && sameSlot(p.slot, slot); });
    var loose = job.uncertain && slot && (job.loose || []).indexOf(filament.index) >= 0;
    var low = (job.low || []).some(function (l) { return l.filament === filament.index; });
    var note = !slot ? 'Pick a slot for this colour.' : twice ? 'Two colours use ' + slot.label + '.' : loose ? 'The loaded colour is only close.' :
      slot.external ? 'From the spool holder outside. Check that a spool is on it.' : low ? 'This spool might run out.' : '';
    return h('div', { 'class': 'pair' },
      h('span', { 'class': 'pair-from' }, format.swatch(filament.color), h('span', null, format.colorName(filament.color) + ' ' + filament.material,
        filament.grams > 0 && h('span', { 'class': 'quiet' }, format.grams(filament.grams)))),
      h('div', { 'class': 'slots', role: 'group', 'aria-label': 'Slot for ' + format.colorName(filament.color) },
        (printer.status.slots || []).filter(function (s) { return s.loaded || sameSlot(s, slot); }).map(function (s) {
          return h('button', { type: 'button', 'class': 'slot', 'aria-pressed': String(sameSlot(s, slot)), 'aria-label': s.label + ', ' + format.slotName(s), onclick: function () {
            if (!sameSlot(s, slot)) Fleet.app.run(this, 'job.assign', { printer: printer.id, filament: filament.index, unit: s.unit, index: s.index });
          } }, format.swatch(s.color), s.label);
        })),
      note && h('p', { 'class': 'warn' }, dom.icon('alert'), note));
  }

  function print(pressed, job, printer) {
    var warnings = (job.checks || []).filter(function (c) { return !c.ok && ASK_ABOUT.indexOf(c.key) >= 0; }).map(function (c) { return c.text; });
    dom.confirmAction({
      title: 'Print ' + job.title + ' on ' + printer.name + '?',
      body: warnings.concat('The bed has to be empty.').join(' '),
      keep: 'Not yet', confirm: warnings.length ? 'Print anyway' : 'Print'
    }).then(function (yes) {
      if (yes) Fleet.app.run(pressed, 'job.send', { printers: [printer.id], start: true, level_bed: wantsLevel(printer) });
    });
  }

  // Never on the Creator. Maelstrom leaves it off there too, whatever is sent.
  function canLevel(printer) { return printer.kind !== 'flashforge'; }
  function wantsLevel(printer) { return canLevel(printer) && levelBed[printer.id] !== false; }

  function review(job, printer) {
    var list = pairs(job), wrong = (job.checks || []).filter(function (c) { return !c.ok; });
    var image = h('img', { 'class': 'look', alt: 'The plate in the colours that are loaded', hidden: true });
    if (job.look) Fleet.printers.pictures.show(image, 'job-' + printer.id, '/api/picture', { job: printer.id }, JSON.stringify([job.title, job.seconds, job.assignments]));
    var box = canLevel(printer) && h('input', { type: 'checkbox', checked: wantsLevel(printer), onchange: function () { levelBed[printer.id] = box.checked; } });
    var startable = isFree(printer) && !missing(job, printer);
    return [
      h('p', { 'class': 'quiet' }, [job.seconds > 0 && format.duration(job.seconds), job.grams > 0 && format.grams(job.grams), job.waste_grams >= 0.05 && format.grams(job.waste_grams) + ' of it waste'].filter(Boolean).join(', ')),
      image,
      list.map(function (pair) { return pairRow(job, printer, pair, list); }),
      wrong.map(function (check) { return h('div', { 'class': 'warn' }, dom.icon('alert'), h('span', null, h('strong', null, check.title), ' ', check.text)); }),
      !isFree(printer) && h('p', { 'class': 'quiet' }, format.state(printer.status.state).word + ' right now. ' + (Fleet.alone ? 'Print it once the bed is clear.' : 'Add it to the queue and start it once the bed is clear.')),
      box && h('label', { 'class': 'check' }, box, 'Level the bed first'),
      h('div', { 'class': 'buttons' },
        startable && dom.button('Print', 'play', function () { print(this, job, printer); }, 'btn--primary'),
        !Fleet.alone && !job.queued && !missing(job, printer) && dom.button('Add to queue', 'clock', function () {
          Fleet.app.run(this, 'queue.add', { printers: [printer.id], level_bed: wantsLevel(printer) });
        }, startable ? '' : 'btn--primary'),
        dom.button(job.queued ? 'Back to the queue' : 'Discard', null, function () { Fleet.app.run(this, 'job.cancel', { printer: printer.id }); }, 'btn--quiet'))
    ];
  }

  function box(job, printer, plate) {
    var look = format.stage(job.stage), working = job.stage === 'slicing' || job.stage === 'uploading';
    return h('section', { 'class': 'part job' },
      h('div', { 'class': 'card-head' }, h('h3', null, printer.name), h('span', { 'class': 'state' }, dom.icon(look.icon), look.word + (working ? ' ' + format.percent(job.progress) : ''))),
      job.title && h('p', { 'class': 'job-name' }, job.title),
      working && Fleet.printers.progress(job.progress),
      job.stage === 'review' && review(job, printer),
      job.stage === 'failed' && [h('p', { 'class': 'warn' }, dom.icon('alert'), job.error || 'It didn’t work, and the printer didn’t say why.'),
        h('div', { 'class': 'buttons' }, !job.queued && dom.button('Try again', 'retry', function () { Fleet.app.run(this, 'job.prepare', { printers: [printer.id], plate: job.plate || plate, name: job.file }); }),
          dom.button('OK', null, function () { Fleet.app.run(this, 'job.dismiss', { printer: printer.id }); }))],
      ['waiting', 'slicing', 'uploading'].indexOf(job.stage) >= 0 && h('div', { 'class': 'buttons' },
        dom.button('Stop', 'close', function () { Fleet.app.run(this, 'job.cancel', { printer: printer.id }); })));
  }

  Fleet.jobs = { box: box, isFree: isFree };
})(window.Fleet);
