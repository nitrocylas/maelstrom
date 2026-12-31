// One printer: its camera, the print, the buttons, the spools and what waits.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format, printers = Fleet.printers;
  var open = null; // {id, camera, parts, drawn}

  function close() {
    if (open && open.camera) open.camera.stop();
    open = null;
  }

  function show(root, state, id) {
    var printer = state.printers.filter(function (p) { return p.id === id; })[0];
    if (!printer) { location.hash = '#/'; return; }
    var hasPicture = printer.has_camera && printer.status.state !== 'offline';
    // A printer that hadn't answered yet when the page was opened gets its camera as soon as it does.
    if (!open || open.id !== id || root.dataset.page !== 'printer' || (hasPicture && !open.camera)) {
      close();
      open = { id: id, parts: {}, drawn: {} };
      if (hasPicture) open.camera = new Fleet.Camera(id, printer.camera);
      ['job', 'spools', 'settings', 'queue'].forEach(function (name) { open.parts[name] = h('section', { 'class': 'part' }); });
      root.dataset.page = 'printer';
      open.head = h('span', null);
      dom.replace(root, [
        h('header', { 'class': 'page-head' }, h('a', { 'class': 'btn btn--icon btn--quiet', href: '#/', 'aria-label': 'Back' }, dom.icon('back')),
          h('h1', null, printer.name), open.head,
          Fleet.alone && h('a', { 'class': 'btn btn--icon btn--quiet', href: '#/setup/' + encodeURIComponent(id), 'aria-label': 'How it is reached' }, dom.icon('sliders'))),
        open.camera && open.camera.node, open.parts.job, open.parts.spools, open.parts.settings, open.parts.queue]);
    }
    var status = printer.status;
    draw('head', open.head, status.state, function () { return printers.stateLine(status); });
    draw('job', open.parts.job, [status.state, status.job_name, format.percent(status.progress), status.layer, Math.round(status.seconds_left / 60), status.light,
      format.trouble(status), printer.watch && printer.watch.alert], function () { return job(printer); });
    draw('spools', open.parts.spools, status.slots, function () { return spools(printer); });
    draw('settings', open.parts.settings, [status.nozzles, status.bed, status.chamber, status.settings], function () { return Fleet.settings.list(printer); });
    draw('queue', open.parts.queue, [printer.queue, status.state], function () { return queue(printer); });
  }

  // Only on a real change, so a button doesn't vanish under his finger every two seconds.
  function draw(name, node, from, make) {
    var key = JSON.stringify(from);
    if (open.drawn[name] === key) return;
    open.drawn[name] = key;
    var made = make();
    dom.replace(node, made || []);
    dom.setHidden(node, !made);
  }

  function job(printer) {
    var status = printer.status, name = format.jobName(status.job_name);
    var trouble = status.state === 'finished' ? '' : format.trouble(status);
    var running = ['preparing', 'printing', 'paused'].indexOf(status.state) >= 0;
    var control = function (action) {
      return Fleet.app.run(this, 'printer.control', { id: printer.id, action: action, job: status.job_name, progress: status.progress, state: status.state });
    };
    return [
      name && h('p', { 'class': 'job-name' }, name),
      running && h('p', { 'class': 'quiet' }, [format.percent(status.progress), status.total_layers > 0 && 'layer ' + status.layer + ' of ' + status.total_layers,
        printers.timeLeft(status)].filter(Boolean).join(', ')),
      running && printers.progress(status.progress),
      trouble && h('p', { 'class': 'warn' }, dom.icon('alert'), trouble),
      printer.watch && printer.watch.alert && h('div', { 'class': 'warn' }, dom.icon('alert'), h('span', null, 'The print may have come loose. Look at the camera.'),
        dom.button('It’s fine', null, function () { Fleet.app.run(this, 'watch.ignore', { id: printer.id }); })),
      h('div', { 'class': 'buttons' },
        status.state === 'printing' && dom.button('Pause', 'pause', function () { control.call(this, 'pause'); }),
        status.state === 'paused' && dom.button('Resume', 'play', function () { control.call(this, 'resume'); }, 'btn--primary'),
        running && dom.button('Cancel print', 'close', function () {
          var pressed = this;
          dom.confirmAction({ title: 'Cancel ' + (name || 'this print') + ' on ' + printer.name + '?', body: 'It can’t be continued afterwards.', keep: 'Keep printing', confirm: 'Cancel print' })
            .then(function (yes) { if (yes) control.call(pressed, 'cancel'); });
        }),
        typeof status.light === 'boolean' && dom.button(status.light ? 'Light off' : 'Light on', 'lamp', function () {
          Fleet.app.run(this, 'printer.light', { id: printer.id, value: !status.light });
        }))
    ];
  }

  function spools(printer) {
    var slots = printer.status.slots || [];
    if (!slots.length) return null;
    return [h('h2', null, 'Spools'), h('ul', { 'class': 'spools' }, slots.map(function (slot) {
      var inside = [slot.loaded ? format.spool(slot) : h('span', { 'class': 'swatch swatch--empty' }), h('span', null, h('strong', null, slot.label), ' ',
        h('span', { 'class': 'quiet' }, format.slotName(slot)))];
      return h('li', null, slot.editable
        ? h('button', { type: 'button', 'class': 'line', onclick: function () { Fleet.settings.editSpool(printer, slot); } }, inside, dom.icon('edit'))
        : h('span', { 'class': 'line' }, inside));
    }))];
  }

  function queue(printer) {
    if (!printer.queue.length) return null;
    var free = ['idle', 'finished'].indexOf(printer.status.state) >= 0;
    return [h('h2', null, 'Queue'), printer.queue.map(function (waiting, i) {
      return h('div', { 'class': 'queued' },
        h('p', { 'class': 'job-name' }, waiting.title + (waiting.copies > 1 ? ' (' + waiting.copies + ' times)' : '')),
        h('p', { 'class': 'quiet' }, [format.duration(waiting.seconds), format.grams(waiting.grams)].join(', ')),
        waiting.problem && h('p', { 'class': 'warn' }, dom.icon('alert'), waiting.problem),
        h('div', { 'class': 'buttons' },
          i === 0 && free && !waiting.problem && dom.button('Bed is clear, start', 'play', function () {
            var pressed = this;
            dom.confirmAction({ title: 'Print ' + waiting.title + ' on ' + printer.name + '?', body: 'The bed has to be empty.', keep: 'Not yet', confirm: 'Print' })
              .then(function (yes) { if (yes) Fleet.app.run(pressed, 'queue.start', { printer: printer.id, job: waiting.id }); });
          }, 'btn--primary'),
          dom.button('Remove', null, function () {
            var pressed = this;
            dom.confirmAction({ title: 'Take ' + waiting.title + ' out of the queue?', keep: 'Keep it', confirm: 'Remove' })
              .then(function (yes) { if (yes) Fleet.app.run(pressed, 'queue.remove', { printer: printer.id, job: waiting.id }); });
          }, 'btn--quiet')));
    })];
  }

  Fleet.printer = { show: show, close: close };
})(window.Fleet);
