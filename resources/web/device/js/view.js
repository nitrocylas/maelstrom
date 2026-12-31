// The big view: what is on the bed as far as it is printed, or the camera, with the job under it.
(function (Device) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h, format = Fleet.format, store = Fleet.store;

  var VIEW_KEY = 'device.view';
  var HAS_JOB_ON_BED = ['printing', 'paused', 'finished', 'error'];

  function remembered() {
    try { return localStorage.getItem(VIEW_KEY) === 'camera' ? 'camera' : 'model'; } catch (e) { return 'model'; }
  }

  function remember(what) {
    try { localStorage.setItem(VIEW_KEY, what); } catch (e) { /* storage is off, Model comes first next time */ }
  }

  // The figure on the left, the line over the bar and the one under it. No bar when `bar` is null.
  function words(printer) {
    var s = printer.status, job = format.jobName(s.job_name), next = printer.queue[0];
    var later = next ? 'Next: ' + next.title : 'Nothing waits for this printer';
    var left = s.seconds_left >= 0 ? format.duration(s.seconds_left) + ' left' : '';
    switch (s.state) {
      case 'printing':
        return { big: format.percent(s.progress), job: job, foot: left ? left + ', done at ' + format.clock(s.seconds_left) : 'Printing', bar: s.progress };
      case 'paused':
        return { big: format.percent(s.progress), job: job, foot: left ? 'Paused, ' + left : 'Paused', bar: s.progress };
      case 'preparing':
        return { big: 'Warming up', job: job || 'Getting ready', foot: '', bar: 0 };
      case 'finished':
        return { big: 'Done', job: job, foot: next ? 'Clear the bed. ' + later : 'Clear the bed', bar: 1 };
      case 'error':
        return { big: 'Stopped', job: job || 'No print', foot: '', bar: job ? s.progress : null };
      case 'idle':
        return { big: 'Ready', job: s.last_print_failed ? 'The last print didn’t finish' : 'Nothing is printing', foot: later, bar: null };
      default:
        return { big: format.state(s.state || 'offline').word, job: job, foot: '', bar: null };
    }
  }

  // Made new for every printer he switches to, so nothing of the last one is left over.
  function View(id) {
    var self = this;
    this.id = id;
    this.scene = new window.Home.Scene();
    this.note = h('p', { 'class': 'view-note' });
    this.camera = Fleet.camera.create(id, false);
    this.pcCamera = new Fleet.PcCamera(id, function () { self.pick('camera'); });
    this.addCamera = dom.button('Add a camera from this PC', 'camera', function () { self.pcCamera.pick(); }, 'btn--quiet add-cam');
    this.light = new Fleet.LightButton(id);
    this.cameraTab = h('button', { type: 'button', 'class': 'tab', onclick: function () { self.pick('camera'); } }, 'Camera');
    this.modelTab = h('button', { type: 'button', 'class': 'tab', onclick: function () { self.pick('model'); } }, 'Model');
    this.spinTab = h('button', { type: 'button', 'class': 'tab', onclick: function () { self.pick('model'); self.spin.open(); } }, '3D');

    this.big = h('strong', { 'class': 'job-big' });
    this.layers = h('span', { 'class': 'quiet' });
    this.job = h('strong', { 'class': 'job-name' });
    this.fill = h('i');
    this.bar = h('span', { 'class': 'meter' }, this.fill);
    this.foot = h('span', { 'class': 'quiet' });
    this.trouble = h('p', { 'class': 'job-trouble' });
    this.watch = new Fleet.WatchCard(id);
    this.buttons = new Fleet.JobButtons(id);
    this.fleet = dom.button('Fleet', null, function () { Fleet.bridge.post({ type: 'fleet.open' }); }, 'btn--primary');

    this.node = h('div', { 'class': 'view-of' },
      this.model = h('div', { 'class': 'view-model' }, this.scene.node, this.note, this.hint = h('p', { 'class': 'view-hint' }, 'Drag to turn it, scroll to zoom')),
      h('div', { 'class': 'cams' }, this.camera.node, this.pcCamera.node), this.addCamera,
      h('div', { 'class': 'tools', role: 'group', 'aria-label': 'View' }, this.cameraTab, this.modelTab, this.spinTab, this.light.node),
      this.watch.node,
      h('section', { 'class': 'job', 'aria-label': 'Print' },
        h('div', { 'class': 'job-figure' }, this.big, this.layers),
        h('div', { 'class': 'job-main' }, this.job, this.bar, this.foot, this.trouble),
        h('div', { 'class': 'job-buttons' }, this.fleet, this.buttons.nodes)));
    this.spin = new Device.Spin(this.model, this.scene, function () { self.show(); });
    this.wanted = remembered();
    this.seen = true; // the app says when the page isn't
  }

  // Back to the picture or over to the camera, either way the 3D view has to go.
  View.prototype.pick = function (what) {
    this.spin.close();
    this.wanted = what;
    remember(what);
    this.show();
  };

  // A printer without a camera always shows its model, whatever he had open on the last one.
  View.prototype.show = function () {
    var own = this.camera.available, pc = this.pcCamera.isChosen();
    var camera = this.wanted === 'camera' && (own || pc);
    this.node.dataset.view = camera ? 'camera' : 'model';
    this.cameraTab.setAttribute('aria-pressed', String(camera));
    this.modelTab.setAttribute('aria-pressed', String(!camera && !this.spin.isOpen()));
    this.spinTab.setAttribute('aria-pressed', String(this.spin.isOpen()));
    dom.setHidden(this.spinTab, !this.spin.isPossible());
    this.cameraTab.disabled = !own && !pc;
    this.cameraTab.title = own || pc ? '' : 'No camera on this printer right now';
    dom.setHidden(this.camera.node, !own);
    dom.setHidden(this.pcCamera.node, !pc);
    dom.setHidden(this.addCamera, pc || (own && !camera) || !Fleet.PcCamera.possible()); // without its own, this is the only way to one
    if (this.camera.wanted !== (camera && own)) this.camera.turn(camera && own);
    this.pcCamera.run(camera && this.seen);
  };

  View.prototype.setSeen = function (seen) {
    this.seen = seen;
    if (!seen) this.spin.close();
    this.show();
  };

  View.prototype.update = function (printer) {
    var s = printer.status, state = s.state || 'offline', online = store.isReachable(s);
    var name = printer.record.name || printer.record.host;
    this.node.dataset.state = state;
    this.updateBed(printer, s, state);
    this.camera.update(name, printer.camera, online);
    this.show();
    this.light.update(online ? s.light : null, name);
    this.updateJob(printer, s, state);
    this.buttons.update(printer);
    this.watch.update(printer);
  };

  View.prototype.updateBed = function (printer, s, state) {
    // Printers keep naming the last job long after it was taken off.
    var onBed = !!s.job_name && HAS_JOB_ON_BED.indexOf(state) >= 0;
    if (printer.bed) this.scene.show(onBed ? printer.picture : null, printer.bed);
    dom.setText(this.note, printer.picture ? 'Drawn from the project file, it may have changed since' : 'No picture of this one, it wasn’t sent from here');
    dom.setHidden(this.note, !onBed || (printer.picture && !printer.picture.guess));
    this.note.classList.toggle('view-note--low', !!printer.picture);
    var printed = state === 'finished' ? 1 : s.total_layers > 0 ? s.layer / s.total_layers : format.clamp01(s.progress);
    this.spin.update(onBed && printer.picture && printer.picture.model || '', printed, s.total_layers);
  };

  View.prototype.updateJob = function (printer, s, state) {
    var text = words(printer), moving = state === 'printing' || state === 'paused';
    dom.setText(this.big, text.big);
    dom.setText(this.layers, moving && s.total_layers > 0 ? 'Layer ' + s.layer + ' of ' + s.total_layers : '');
    dom.setText(this.job, text.job);
    this.job.title = s.job_name || '';
    dom.setHidden(this.bar, text.bar === null);
    this.fill.style.transform = 'scaleX(' + format.clamp01(text.bar) + ')';
    dom.setText(this.foot, text.foot);
    dom.setText(this.trouble, format.trouble(s));
    this.trouble.title = format.troubleHint(s);

    // Starting a print and changing a code both belong to Fleet.
    var next = store.isFree(s) && printer.queue.length > 0;
    dom.setHidden(this.fleet, !next && state !== 'needs_auth');
    dom.setText(this.fleet.lastChild, next ? 'Start next in Fleet' : 'Fix in Fleet');
  };

  // Something he asked for didn't work, so the buttons go back to what the printer says.
  View.prototype.release = function () {
    this.buttons.release();
    this.watch.release();
    this.light.settle();
  };

  View.prototype.destroy = function () {
    this.release();
    this.spin.destroy();
    this.pcCamera.stop();
    this.camera.destroy();
    this.watch.destroy();
    this.node.remove();
  };

  Device.View = View;
})(window.Device);
