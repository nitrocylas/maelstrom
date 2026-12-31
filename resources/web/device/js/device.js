// The Device page: one printer, big. Ties the app's messages (docs/HLSD/fleet.md) to the panel and the view.
(function (Device) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h, store = Fleet.store;

  var PRINTER_KEY = 'device.printer';
  var NOTICE_MS = 12000;

  var area = document.getElementById('view');
  var notices = h('div', { 'class': 'notices', role: 'alert' });
  var chosen = null;
  var view = null;

  function remembered() {
    try { return localStorage.getItem(PRINTER_KEY); } catch (e) { return null; }
  }

  // The one he had open last, or one that is doing something.
  function first() {
    var last = remembered(), all = Array.from(store.printers.values());
    if (store.printers.has(last)) return last;
    var best = all.filter(function (p) { return p.status.state === 'printing'; })[0] || all[0];
    return best ? best.record.id : null;
  }

  function choose(id) {
    if (!store.printers.has(id)) return;
    chosen = id;
    try { localStorage.setItem(PRINTER_KEY, id); } catch (e) { /* storage is off, the first one comes up next time */ }
    draw();
  }

  function message(title, text, button) {
    document.body.classList.add('alone');
    dom.replace(area, h('div', { 'class': 'nothing' }, h('strong', null, title), h('p', null, text), button));
  }

  function draw() {
    if (!store.printers.has(chosen)) chosen = first();
    if (view && view.id !== chosen) { view.destroy(); view = null; }
    if (!chosen) {
      message('No printers yet', 'Add yours in Fleet, then you can run it from here.',
        dom.button('Add a printer', 'plus', function () { Fleet.bridge.post({ type: 'fleet.open' }); }, 'btn--primary'));
      return;
    }
    document.body.classList.remove('alone');
    if (!view) {
      view = new Device.View(chosen);
      dom.replace(area, [notices, view.node]);
      Fleet.bridge.post({ type: 'chosen', id: chosen });
    }
    Device.panel.choose(chosen);
    Device.panel.update();
    view.update(store.printers.get(chosen));
  }

  function notice(text) {
    var same = Array.from(notices.children).filter(function (n) { return n.dataset.text === text; })[0];
    if (same) return;
    var node = h('div', { 'class': 'notice', 'data-text': text }, dom.icon('alert'), h('p', null, text),
      dom.iconButton('Dismiss', 'close', function () { node.remove(); }, 'btn--quiet'));
    notices.appendChild(node);
    setTimeout(function () { node.remove(); }, NOTICE_MS);
  }

  function silent() {
    message('Can’t reach your printers list', 'This page got no answer from Maelstrom itself.',
      dom.button('Try again', 'retry', function () { area.textContent = ''; Fleet.bridge.retry(silent); }, 'btn--primary'));
  }

  // The store only knows what Fleet needs, a bed and what is on it are for this page.
  function keepBed(printer, from) {
    printer.picture = from.picture;
    printer.bed = from.bed;
  }

  Fleet.bridge.on('state', function (m) {
    store.load(m);
    (m.printers || []).forEach(function (p) { keepBed(store.printers.get(p.record.id), p); });
    draw();
  });
  Fleet.bridge.on('status', function (m) {
    var printer = store.setStatus(m);
    if (!printer) return;
    keepBed(printer, m);
    printer.queue = m.queue || printer.queue;
    draw();
    Fleet.slots.update();
  });
  // He went to another tab or minimised the app. The page itself doesn't notice, so the app tells it.
  Fleet.bridge.on('visible', function (m) { if (view) view.setSeen(m.value !== false); });
  Fleet.bridge.on('select', function (m) { choose(m.id); });
  Fleet.bridge.on('adjusted', Device.panel.onAdjusted);
  Fleet.bridge.on('spool', Fleet.slots.onSet);
  Fleet.bridge.on('error', function (m) {
    if (view) view.release();
    notice(m.message || 'Something went wrong.');
  });

  // Dropping a file on the page would otherwise navigate away from it.
  ['dragover', 'drop'].forEach(function (type) { window.addEventListener(type, function (e) { e.preventDefault(); }); });

  Device.choose = choose;
  Fleet.app = { notice: notice }; // the shared buttons complain here
  Fleet.bridge.start(silent);
})(window.Device);
