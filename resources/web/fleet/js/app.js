// Ties the messages to the page: header, printer rows, notices.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format, store = Fleet.store;

  var MAX_NOTICES = 3;
  var SKELETON_ROWS = 3;
  var SVG_LOGO = 'M128.0 20.0L204.2 64.0Q221.5 74.0 213.0 92.1L190.2 140.9Q181.7 159.0 164.4 169.0L128.0 190.0M221.5 182.0L145.3 226.0Q128.0 236.0 116.6 219.6L85.7 175.4Q74.3 159.0 74.3 139.0L74.3 97.0M34.5 182.0L34.5 94.0Q34.5 74.0 54.4 72.3L108.1 67.7Q128.0 66.0 145.3 76.0L181.7 97.0';

  var main = document.getElementById('fleet');
  var notices = document.getElementById('notices');
  var plate = document.getElementById('plate');
  var nextDone = document.getElementById('next-done');
  var bell = document.getElementById('notify');
  var addButton = document.getElementById('add-printer');
  var sendButton = document.getElementById('send-plate');
  var sendLabel = h('span');
  var rows = new Map();

  function refresh() {
    if (!store.loaded) return;
    rows.forEach(function (row, id) {
      if (!store.printers.has(id)) { row.destroy(); rows.delete(id); }
    });
    if (!store.printers.size) {
      if (!main.querySelector('.empty')) dom.replace(main, empty());
    } else {
      Array.from(main.children).forEach(function (child) { if (!child.classList.contains('row')) child.remove(); });
      var at = 0;
      store.printers.forEach(function (printer, id) {
        var row = rows.get(id);
        if (!row) { row = new Fleet.Row(id); rows.set(id, row); }
        // Only move a row that is out of place: re-inserting it would restart its video.
        if (main.children[at] !== row.node) main.insertBefore(row.node, main.children[at] || null);
        at++;
        row.update(printer);
      });
    }
    header();
    Fleet.send.update();
    Fleet.queue.update();
    Fleet.controls.update();
  }

  function header() {
    var next = null;
    store.printers.forEach(function (p) {
      var left = p.status.seconds_left;
      if (p.status.state === 'printing' && left >= 0 && (!next || left < next.left)) next = { left: left, name: p.record.name };
    });
    dom.setText(nextDone, next ? 'Next to finish: ' + next.name + ', ' + format.clock(next.left) : '');

    var any = store.printers.size > 0;
    var running = store.jobs.size > 0;
    dom.setHidden(bell, !any);
    drawBell();
    dom.setHidden(sendButton, !any);
    sendButton.disabled = !store.project && !running;
    var ready = Array.from(store.jobs.values()).filter(function (j) { return j.stage === 'review'; }).length;
    dom.setText(sendLabel, ready ? 'Check and send' : running ? 'Show jobs' : 'Send plate');

    var project = any && store.project;
    var key = JSON.stringify([any, store.project]);
    if (plate.dataset.key === key) return;
    plate.dataset.key = key;
    dom.replace(plate, !any ? [] : !project ? [h('span', { 'class': 'quiet' }, 'The plate is empty')] : [
      h('span', { 'class': 'plate-name', title: project.name }, project.name || 'Untitled project'),
      h('span', { 'class': 'plate-colors' }, (project.filaments || []).map(function (f) { return format.swatch(f.color); }))]);
  }

  function drawBell() {
    var pressed = String(store.notify);
    if (bell.getAttribute('aria-pressed') === pressed) return;
    bell.setAttribute('aria-pressed', pressed);
    bell.title = store.notify
      ? 'Windows tells you when a print finishes, fails or pauses. Click to turn that off.'
      : 'Notifications are off. Click to hear when a print finishes, fails or pauses.';
    dom.replace(bell, dom.icon(store.notify ? 'bell' : 'bellOff'));
  }

  function empty() {
    var logo = dom.svg('svg', { viewBox: '0 0 256 256', 'class': 'logo', 'aria-hidden': 'true' });
    logo.appendChild(dom.svg('path', { d: SVG_LOGO }));
    logo.appendChild(dom.svg('circle', { cx: 128, cy: 128, r: 20 }));
    return h('div', { 'class': 'empty' }, logo, h('h2', null, 'No printers yet'),
      dom.button('Find my printers', 'search', Fleet.editor.add, 'btn--primary'));
  }

  function skeleton() {
    for (var i = 0; i < SKELETON_ROWS; i++) {
      main.appendChild(h('div', { 'class': 'skeleton', 'aria-hidden': 'true' },
        h('span', { 'class': 'bone bone--path' }), h('span', { 'class': 'bone bone--name' }), h('span', { 'class': 'bone bone--slots' })));
    }
    main.setAttribute('aria-busy', 'true');
  }

  function silent() {
    if (store.loaded) return;
    dom.replace(main, h('div', { 'class': 'empty' }, h('h2', null, 'Can’t reach your printers list'),
      h('p', null, 'This page got no answer from Maelstrom itself.'),
      dom.button('Try again', 'retry', function () {
        main.textContent = '';
        skeleton();
        Fleet.bridge.retry(silent);
      }, 'btn--primary')));
  }

  function notice(text) {
    var same = Array.from(notices.children).filter(function (n) { return n.dataset.text === text; })[0];
    if (same) return;
    while (notices.children.length >= MAX_NOTICES) notices.firstChild.remove();
    var node = h('div', { 'class': 'notice', 'data-text': text }, dom.icon('alert'), h('p', null, text),
      dom.iconButton('Dismiss', 'close', function () { node.remove(); }, 'btn--quiet'));
    notices.appendChild(node);
  }

  Fleet.bridge.on('state', function (message) {
    store.load(message);
    main.removeAttribute('aria-busy');
    addButton.disabled = false;
    refresh();
    Fleet.editor.onState();
  });
  Fleet.bridge.on('status', function (message) {
    var printer = store.setStatus(message);
    if (!printer) return;
    var row = rows.get(message.id);
    if (row) row.update(printer);
    header();
    Fleet.send.update();
    Fleet.controls.update();
    Fleet.slots.update();
  });
  Fleet.bridge.on('adjusted', Fleet.controls.onAdjusted);
  Fleet.bridge.on('spool', Fleet.slots.onSet);
  Fleet.bridge.on('project', function (message) { store.project = message.project || null; refresh(); });
  Fleet.bridge.on('job', function (message) {
    store.setJob(message);
    refresh();
    if (rows.has(message.printer)) rows.get(message.printer).onJob(message);
  });
  Fleet.bridge.on('phone', Fleet.phone.onState);
  Fleet.bridge.on('queue', function (message) { store.setQueue(message); refresh(); });
  Fleet.bridge.on('check', Fleet.send.onCheck);
  Fleet.bridge.on('send.open', function (message) { Fleet.send.openPlate(message.plate, message.preset); });
  Fleet.bridge.on('visible', function (message) { if (message.value) Fleet.send.checkAgain(); });
  Fleet.bridge.on('error', function (message) {
    var text = message.message || 'Something went wrong.';
    rows.forEach(function (row) { row.buttons.release(); row.watch.release(); row.light.settle(); row.settleStart(); });
    var shown = Fleet.send.onError(text) || Fleet.editor.onError(text) || Fleet.queue.onError(text) || Fleet.controls.onError(text);
    if (!shown) notice(text);
  });

  // Dropping a file on the page would otherwise navigate away from it.
  ['dragover', 'drop'].forEach(function (type) { window.addEventListener(type, function (e) { e.preventDefault(); }); });

  Fleet.app = { refresh: refresh, notice: notice };

  var phoneButton = document.getElementById('phone');
  dom.replace(phoneButton, [dom.icon('phone'), h('span', null, 'Phone')]);
  phoneButton.addEventListener('click', Fleet.phone.open);
  dom.replace(addButton, [dom.icon('plus'), h('span', null, 'Add printer')]);
  dom.replace(sendButton, [dom.icon('send'), sendLabel]);
  dom.setText(sendLabel, 'Send plate');
  addButton.disabled = sendButton.disabled = true;
  bell.addEventListener('click', function () {
    store.notify = !store.notify;
    Fleet.bridge.post({ type: 'notify.set', value: store.notify });
    drawBell();
  });
  addButton.addEventListener('click', Fleet.editor.add);
  sendButton.addEventListener('click', function () { Fleet.send.open(); });
  skeleton();
  Fleet.bridge.start(silent);
})(window.Fleet);
