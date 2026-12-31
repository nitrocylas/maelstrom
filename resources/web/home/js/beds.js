// One bed per printer: what is on it, how far it is and what has to happen next.
(function (Home) {
  'use strict';

  var dom = window.Fleet.dom, h = dom.h, format = window.Fleet.format;

  var MAX_COLUMNS = 3;
  var HAS_JOB_ON_BED = ['printing', 'paused', 'finished', 'error'];

  var area = document.getElementById('beds');
  var queue = document.getElementById('queue');
  var queueArea = document.getElementById('queue-area');
  var beds = new Map(); // printer id -> Bed

  function openFleet() { Home.openTab('fleet'); }

  function loaded(count) {
    return count ? count + (count === 1 ? ' filament' : ' filaments') + ' loaded' : '';
  }

  // The line under the name, the one under the bar, and what stands out on the right.
  function words(p) {
    var job = format.jobName(p.job);
    var next = p.queue.length ? 'Next: ' + p.queue[0].title : '';
    switch (p.state) {
      case 'printing':
        return { job: job, left: p.seconds_left >= 0 ? format.duration(p.seconds_left) + ' left' : 'Printing', right: format.percent(p.progress), bar: true };
      case 'paused':
        return { job: job, left: 'Paused', right: format.percent(p.progress), bar: true };
      case 'preparing':
        return { job: job || 'Getting ready', left: 'Warming up', right: '', bar: true };
      case 'finished':
        return { job: job, left: 'Done. Clear the bed', right: next ? 'Start next' : '', bar: true };
      case 'idle':
        return { job: p.last_print_failed ? 'The last print didn’t finish' : 'Ready to print', left: next || loaded(p.loaded), right: next ? 'Start next' : '', bar: false };
      case 'error':
        return { job: job || 'Stopped', left: p.message || 'The printer reports an error', right: '', bar: !!job };
      case 'needs_auth':
        return { job: 'Needs access', left: p.message || 'Check its access code in Fleet', right: '', bar: false };
      case 'offline':
        return { job: 'Offline', left: p.message || 'It doesn’t answer', right: '', bar: false };
      default:
        return { job: job || 'Busy', left: p.message, right: '', bar: false };
    }
  }

  function Bed(id) {
    var self = this;
    this.scene = new Home.Scene();
    this.note = h('span', { 'class': 'bed-note' });
    this.name = h('strong', { 'class': 'bed-name' });
    this.job = h('span', { 'class': 'bed-job' });
    this.fill = h('i');
    this.bar = h('span', { 'class': 'meter' }, this.fill);
    this.left = h('span', { 'class': 'bed-left' });
    this.right = h('strong', { 'class': 'bed-right' });
    this.node = h('button', { type: 'button', 'class': 'bed', onclick: function () { Home.openTab('fleet', self.needsCode ? '' : id); } },
      h('span', { 'class': 'bed-picture' }, this.scene.node, this.note), this.name, this.job, this.bar,
      h('span', { 'class': 'bed-foot' }, this.left, this.right));
  }

  Bed.prototype.update = function (p) {
    var text = words(p);
    // Printers keep naming the last job long after it was taken off.
    var onBed = p.job && HAS_JOB_ON_BED.indexOf(p.state) >= 0;
    this.scene.show(onBed ? p.picture : null, p.bed);
    dom.setText(this.note, p.picture ? 'From the project file' : 'No picture of this one');
    this.note.classList.toggle('bed-note--low', !!p.picture);
    dom.setHidden(this.note, !onBed || (p.picture && !p.picture.guess));
    this.node.dataset.state = p.state;
    this.needsCode = p.state === 'needs_auth'; // only Fleet can change it
    dom.setText(this.name, p.name);
    dom.setText(this.job, text.job);
    this.job.title = text.job;
    dom.setText(this.left, text.left);
    this.left.title = text.left;
    dom.setText(this.right, text.right);
    this.bar.style.visibility = text.bar ? '' : 'hidden';
    this.fill.style.transform = 'scaleX(' + (p.state === 'finished' ? 1 : format.clamp01(p.progress)) + ')';
  };

  function nothing() {
    return h('div', { 'class': 'nothing' }, h('strong', null, 'No printers yet'),
      h('p', null, 'Add yours in Fleet, then you can see here what they are working on.'),
      dom.button('Add a printer', 'plus', openFleet, 'btn--primary'));
  }

  function drawQueue(printers) {
    var rows = [];
    printers.forEach(function (p) {
      p.queue.forEach(function (job) {
        rows.push(h('li', null, h('button', { type: 'button', 'class': 'line', title: job.problem || job.title, onclick: openFleet },
          h('span', { 'class': 'line-main' }, job.title), h('span', { 'class': 'line-side' }, p.name))));
      });
    });
    dom.setHidden(queueArea, !rows.length);
    dom.replace(queue, rows);
  }

  function columns(count) {
    // Four look better two by two than three and a lonely one.
    return count === 4 ? 2 : Math.min(MAX_COLUMNS, Math.max(1, count));
  }

  Home.showPrinters = function (printers) {
    var ids = printers.map(function (p) { return p.id; });
    beds.forEach(function (bed, id) { if (ids.indexOf(id) < 0) { bed.node.remove(); beds.delete(id); } });
    if (!printers.length) dom.replace(area, nothing());
    else if (area.querySelector('.nothing')) area.textContent = '';

    area.style.setProperty('--columns', columns(printers.length));
    printers.forEach(function (p, at) {
      var bed = beds.get(p.id);
      if (!bed) { bed = new Bed(p.id); beds.set(p.id, bed); }
      if (area.children[at] !== bed.node) area.insertBefore(bed.node, area.children[at] || null);
      bed.update(p);
    });
    drawQueue(printers);
  };
})(window.Home);
