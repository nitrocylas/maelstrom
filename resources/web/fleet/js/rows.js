// One row per printer. The row is built once and then only its changed bits are touched.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format, store = Fleet.store;

  var TOOLPATH_TURNS = 5;
  var JOB_STATES = ['preparing', 'printing', 'paused', 'finished', 'error'];

  function Row(id) {
    var self = this;
    this.id = id;
    this.path = Fleet.toolpath.create(TOOLPATH_TURNS);
    this.name = h('h2', { 'class': 'row-name' });
    this.stateIcon = h('span', { 'class': 'state-icon' });
    this.stateWord = h('span');
    this.percent = h('span', { 'class': 'row-percent' });
    this.left = h('span', { 'class': 'row-left' });
    this.until = h('span', { 'class': 'row-until' });
    this.time = h('p', { 'class': 'row-time' }, this.percent, h('span', { 'class': 'row-when' }, this.left, this.until));
    this.job = h('span', { 'class': 'row-job' });
    this.layers = h('span', { 'class': 'row-layers' });
    this.what = h('p', { 'class': 'row-what' }, this.job, this.layers);
    this.message = h('p', { 'class': 'row-message' });
    this.sending = h('button', { type: 'button', 'class': 'row-sending', onclick: function () { Fleet.send.open(); } });
    this.next = h('button', { type: 'button', 'class': 'row-sending', onclick: function () { Fleet.queue.open(id); } });
    this.start = dom.button('Bed is clear, start', 'play', function () { self.startNext(); }, 'btn--primary row-start');
    this.temps = h('dl', { 'class': 'temps' });
    this.slots = h('ul', { 'class': 'slots', 'aria-label': 'Loaded filament' });
    this.camera = Fleet.camera.create(id);
    this.light = new Fleet.LightButton(id, 'btn--quiet row-light');
    this.plate = new Fleet.PlateButton(id);
    this.buttons = new Fleet.JobButtons(id);
    this.watch = new Fleet.WatchCard(id);

    this.send = dom.button('Send', 'send', function () { Fleet.send.open(id); });
    this.fix = dom.button('Fix', 'edit', function () { Fleet.editor.edit(id); }, 'btn--primary');
    this.adjust = dom.button('Adjust', 'sliders', function () { Fleet.controls.open(id); });
    this.edit = dom.button('Edit', 'edit', function () { Fleet.editor.edit(id); }, 'btn--quiet');

    this.node = h('article', { 'class': 'row' },
      h('div', { 'class': 'row-path' }, this.path.node),
      h('div', { 'class': 'row-main' },
        h('div', { 'class': 'row-head' }, this.name, h('p', { 'class': 'state' }, this.stateIcon, this.stateWord), this.light.node),
        this.time, this.what, this.message, this.plate.node, this.watch.node, this.sending, this.next, this.start),
      h('div', { 'class': 'row-gear' }, this.temps, this.slots),
      this.camera.node,
      h('div', { 'class': 'row-actions' }, this.fix, this.buttons.nodes, this.send, this.adjust, this.edit));
  }

  Row.prototype.update = function (printer) {
    var record = printer.record, status = printer.status, state = status.state || 'offline';
    var look = format.state(state);
    var hasJob = JOB_STATES.indexOf(state) >= 0 && !!status.job_name;
    var moving = state === 'printing' || state === 'paused'; // while it heats, layer and time are leftovers

    if (this.node.dataset.state !== state) {
      this.node.dataset.state = state;
      dom.replace(this.stateIcon, dom.icon(look.icon));
      dom.setText(this.stateWord, look.word);
    }
    dom.setText(this.name, record.name || record.host);
    this.node.setAttribute('aria-label', record.name || record.host);
    this.path.set(state === 'finished' ? 1 : moving || state === 'error' ? status.progress : 0);

    dom.setHidden(this.time, !moving);
    if (moving) this.updateTime(status, state);
    dom.setHidden(this.what, !hasJob);
    if (hasJob) {
      dom.setText(this.job, status.job_name);
      this.job.title = status.job_name;
      dom.setText(this.layers, moving && status.total_layers > 0 ? 'Layer ' + status.layer + ' of ' + status.total_layers : '');
    }
    this.updateMessage(status, state);
    this.updateJob(store.jobs.get(this.id));
    this.updateNext(printer);

    var online = store.isReachable(status);
    this.light.update(online ? status.light : null, record.name || record.host);
    this.updateTemps(status, online);
    this.updateSlots(online ? status.slots || [] : []);
    this.camera.update(record.name, printer.camera, online);
    this.buttons.update(printer);
    this.watch.update(printer);
    this.updateActions(status, state);
  };

  Row.prototype.updateTime = function (status, state) {
    var known = status.seconds_left >= 0;
    dom.setText(this.percent, format.percent(status.progress));
    dom.setText(this.left, known ? format.duration(status.seconds_left) + ' left' : '');
    // The countdown stands still while paused, so a finish time would be wrong there.
    dom.setText(this.until, known && state === 'printing' ? 'Done ' + format.clock(status.seconds_left) : '');
  };

  Row.prototype.updateMessage = function (status, state) {
    var text = format.trouble(status);
    dom.setText(this.message, text);
    this.message.title = format.troubleHint(status);
    this.message.classList.toggle('row-message--warn', !!status.error_code || state === 'error' || state === 'needs_auth');
    dom.setHidden(this.message, !text);
  };

  Row.prototype.updateJob = function (job) {
    dom.setHidden(this.sending, !store.jobActive(job) && (!job || job.stage !== 'failed'));
    if (!job) return;
    var text = 'New job: ' + format.stage(job.stage).word.toLowerCase();
    if (job.stage === 'slicing' || job.stage === 'uploading') text += ' ' + format.percent(job.progress);
    dom.setText(this.sending, text);
  };

  Row.prototype.updateNext = function (printer) {
    var next = printer.queue[0], more = printer.queue.length - 1;
    var busy = store.jobActive(store.jobs.get(this.id));
    this.nextId = next && next.id;
    this.plateWaiting = !!printer.status.plate_waiting;
    // Its own start button says the bed is clear too, so one of the two is enough.
    this.plate.update(this.plateWaiting && (!next || busy || !!next.problem));
    dom.setHidden(this.next, !next || busy);
    dom.setHidden(this.start, !next || busy || !!next.problem || !store.isFree(printer.status));
    this.start.disabled = !!this.asked;
    if (!next) return;
    dom.setText(this.next, (next.problem ? 'Next can’t start: ' : 'Next: ') + next.title +
      (next.seconds > 0 && !next.problem ? ', ' + format.duration(next.seconds) : '') + (more > 0 ? ', then ' + more + ' more' : ''));
    this.next.title = 'Show the queue';
  };

  // The app answers with a job, or an error when it couldn't start.
  Row.prototype.startNext = function () {
    this.asked = true;
    this.start.disabled = true;
    if (this.plateWaiting) Fleet.bridge.post({ type: 'printer.plate_clear', id: this.id });
    Fleet.bridge.post({ type: 'queue.start', printer: this.id, job: this.nextId });
  };

  Row.prototype.settleStart = function () {
    if (store.jobActive(store.jobs.get(this.id))) return;
    this.asked = false;
    this.start.disabled = false;
  };

  // With other spools loaded than he queued it for, the job comes back as a review.
  Row.prototype.onJob = function (job) {
    if (!this.asked || (store.jobActive(job) && job.stage !== 'review')) return;
    this.asked = false;
    this.start.disabled = false;
    if (job.stage === 'review') Fleet.send.open();
  };

  Row.prototype.updateTemps = function (status, online) {
    var nozzles = online ? status.nozzles || [] : [];
    var entries = [];
    if (nozzles.length) {
      // The H2C reports its right head first.
      var sides = (status.settings || []).some(function (s) { return s.key === 'nozzle' && s.name; });
      entries.push([sides ? 'Nozzles (right, left)' : nozzles.length > 1 ? 'Nozzles' : 'Nozzle', nozzles.map(degrees)]);
      if (status.bed) entries.push(['Bed', [degrees(status.bed)]]);
      if (status.chamber) entries.push(['Chamber', [degrees(status.chamber)]]);
    }
    var key = JSON.stringify(entries);
    if (key === this.tempsKey) return;
    this.tempsKey = key;
    dom.setHidden(this.temps, !entries.length);
    dom.replace(this.temps, entries.map(function (entry) {
      return h('div', null, h('dt', null, entry[0]), h('dd', null, entry[1].map(function (value) {
        return h('span', { 'class': value.hot ? 'hot' : null }, value.text,
          value.target && h('span', { 'class': 'target' }, '/' + value.target));
      })));
    }));
  };

  function degrees(t) {
    var target = Math.round(t.target || 0), now = Math.round(t.current || 0);
    // The target only says something until it is reached.
    return { text: now + '°', target: target > 0 && Math.abs(target - now) > 2 ? target + '°' : '', hot: target > 0 };
  }

  Row.prototype.updateSlots = function (slots) {
    var id = this.id, key = JSON.stringify(slots);
    if (key === this.slotsKey) return;
    this.slotsKey = key;
    dom.setHidden(this.slots, !slots.length);
    dom.replace(this.slots, slots.map(function (slot) {
      var words = slot.label + ': ' + format.slotName(slot);
      return Fleet.slots.item(id, slot, words, [
        slot.loaded ? format.spool(slot, slot.label) : h('span', { 'class': 'swatch swatch--empty', 'aria-hidden': 'true' }, slot.label),
        h('span', { 'class': 'slot-material', 'aria-hidden': 'true' }, slot.loaded ? slot.material || '?' : 'Empty')]);
    }));
  };

  Row.prototype.updateActions = function (status, state) {
    dom.setHidden(this.send, !store.isFree(status) || !store.project || store.jobActive(store.jobs.get(this.id)));
    dom.setHidden(this.adjust, !store.isReachable(status) || !(status.settings || []).length);
    dom.setHidden(this.fix, state !== 'needs_auth');
    dom.setHidden(this.edit, state === 'needs_auth');
  };

  Row.prototype.destroy = function () {
    this.buttons.release();
    this.watch.destroy();
    this.light.settle();
    this.plate.settle();
    this.camera.destroy();
    this.node.remove();
  };

  Fleet.Row = Row;
})(window.Fleet);
