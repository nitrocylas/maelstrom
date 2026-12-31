// The first page: every printer and what it is doing.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format;
  var WITH_JOB = ['preparing', 'printing', 'paused', 'finished', 'error', 'busy'];

  // A picture is only fetched again when the app says it is another one.
  function Pictures() { this.known = new Map(); }

  Pictures.prototype.show = function (image, id, path, fields, version) {
    var known = this.known.get(id);
    if (!version) return;
    if (known && known.version === version) {
      known.image = image; // the page may have been drawn again while it was on its way
      if (known.url) { image.src = known.url; dom.setHidden(image, false); }
      return;
    }
    var fresh = { version: version, url: '', image: image };
    this.known.set(id, fresh);
    Fleet.api.picture(path, fields).then(function (url) {
      if (known && known.url) URL.revokeObjectURL(known.url);
      fresh.url = url;
      fresh.image.src = url;
      dom.setHidden(fresh.image, false);
    }, function () { /* no picture of it, then it stays hidden */ });
  };

  var pictures = new Pictures();

  function stateLine(status) {
    var look = format.state(status.state);
    return h('span', { 'class': 'state' }, dom.icon(look.icon), look.word);
  }

  // "2 h 05 min left, done 18:40"
  function timeLeft(status) {
    if (status.seconds_left < 0 || status.state === 'finished') return '';
    return format.duration(status.seconds_left) + ' left' + (status.state === 'printing' ? ', done ' + format.clock(status.seconds_left) : '');
  }

  function progress(value) {
    var bar = h('span', { 'class': 'bar-fill' });
    bar.style.width = format.clamp01(value) * 100 + '%';
    return h('span', { 'class': 'progress', 'aria-hidden': 'true' }, bar);
  }

  function card(printer, job) {
    var status = printer.status, name = format.jobName(status.job_name);
    var working = WITH_JOB.indexOf(status.state) >= 0 && name;
    var image = h('img', { alt: '', 'class': 'thumb', hidden: true });
    pictures.show(image, printer.id, '/api/picture', { printer: printer.id }, printer.picture);
    var sending = job && format.stage(job.stage);
    var trouble = status.state === 'finished' ? '' : format.trouble(status);
    return h('a', { 'class': 'card', href: '#/printer/' + encodeURIComponent(printer.id), 'data-state': status.state },
      h('span', { 'class': 'card-head' }, h('strong', null, printer.name), stateLine(status)),
      working && h('span', { 'class': 'card-job' }, image,
        h('span', null, h('span', { 'class': 'job-name' }, name),
          h('span', { 'class': 'quiet' }, [status.state !== 'finished' && format.percent(status.progress), timeLeft(status)].filter(Boolean).join(', ')))),
      working && status.state !== 'finished' && progress(status.progress),
      printer.watch && printer.watch.alert && h('span', { 'class': 'warn' }, dom.icon('alert'), 'The print may have come loose. Look at the camera.'),
      trouble && h('span', { 'class': 'warn' }, dom.icon('alert'), trouble),
      sending && h('span', { 'class': 'quiet' }, sending.word + ': ' + (job.title || 'the open plate')),
      printer.queue.length > 0 && h('span', { 'class': 'quiet' }, printer.queue.length + ' in the queue'));
  }

  var drawn = '';

  function show(root, state) {
    var key = JSON.stringify([state.printers.map(function (p) {
      var s = p.status;
      return [p.id, p.name, s.state, s.job_name, format.percent(s.progress), Math.round(s.seconds_left / 60), format.trouble(s), p.picture, p.queue.length, !!(p.watch && p.watch.alert)];
    }), state.jobs.map(function (j) { return [j.printer, j.stage, j.title]; })]);
    if (key === drawn && root.dataset.page === 'printers') return;
    drawn = key;
    root.dataset.page = 'printers';
    dom.replace(root, [h('h1', null, 'Printers'),
      !state.printers.length && h('p', { 'class': 'quiet' }, Fleet.alone ? 'No printers yet.' : 'No printers yet. Add them on the Fleet page in Maelstrom.'),
      state.printers.map(function (printer) {
        return card(printer, state.jobs.filter(function (j) { return j.printer === printer.id; })[0]);
      }),
      Fleet.alone && h('a', { 'class': 'btn btn--wide', href: '#/setup' }, dom.icon('plus'), 'Add a printer')]);
  }

  Fleet.printers = { show: show, stateLine: stateLine, timeLeft: timeLeft, progress: progress, pictures: pictures };
})(window.Fleet);
