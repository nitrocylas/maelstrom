// The guided part of adding a printer: what to switch on at the printer first, and whether it really answers afterwards.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format, store = Fleet.store;

  var STAGES = ['Find it', 'Get it ready', 'Its details', 'Connect'];
  var TICK_MS = 500;
  var PATIENCE_MS = 25000; // a new link reads as offline until its first answer, a Bambu login takes the longest

  // `ready` is done at the printer before its details are of any use. `silent` is what to look at when it never answers.
  var BRANDS = {
    creality: {
      silent: ['The IP address is the one on the printer’s screen, under Settings, then Network.']
    },
    flashforge: {
      ready: ['Open the network settings on the printer’s screen.', 'Turn on LAN-only mode.',
        'Leave the check code on the screen, you type it in next. Capital letters matter.'],
      silent: ['LAN-only mode is on.', 'The serial number has no typing mistake.', 'Flash Studio isn’t connected to it right now.'],
      code: 'check code'
    },
    bambu: {
      ready: ['On the printer’s screen, open Settings, then WLAN.', 'Turn on LAN Only and Developer Mode. That switches off Bambu Handy and the cloud for this printer.',
        'Put in a USB stick or memory card if there is none, the printer stores the files it is sent there.',
        'Leave the access code on the screen, you type it in next.'],
      silent: ['LAN Only and Developer Mode are both on.', 'The serial number has no typing mistake.'],
      code: 'access code'
    },
    moonraker: {
      ready: ['Open Mainsail or Fluidd in your browser and check that the printer shows up there.', 'Copy the address from the browser’s address bar.'],
      silent: ['The address opens Mainsail or Fluidd in your browser.', 'Moonraker’s port is in the address if it isn’t 7125.'],
      code: 'API key'
    },
    send_only: { silent: ['The address opens the printer’s own web page in your browser.'], code: 'API key or password' }
  };
  var ANY_BRAND = ['It is switched on and has finished starting up.', 'It is on the same network as this PC. Guest Wi-Fi is usually kept apart.'];

  function brand(kind) { return BRANDS[kind] || BRANDS.send_only; }

  function progress(at) {
    return h('ol', { 'class': 'setup-stages', 'aria-label': 'Steps' }, STAGES.map(function (name, i) {
      return h('li', { 'data-done': i < at && 'true', 'aria-current': i === at && 'step' }, name);
    }));
  }

  function needsPreparing(kind) { return !!brand(kind).ready; }

  function prepare(kind) {
    return h('div', { 'class': 'dialog-body' }, progress(1),
      h('ol', { 'class': 'setup-steps' }, brand(kind).ready.map(function (step) { return h('li', null, step); })));
  }

  // connected, refused (wrong code), silent (gave up waiting) or waiting
  function verdict(status, waitedMs) {
    var state = (status && status.state) || 'offline';
    if (state === 'needs_auth') return 'refused';
    if (state !== 'offline') return 'connected';
    return waitedMs >= PATIENCE_MS ? 'silent' : 'waiting';
  }

  // Watches one printer until it answers. `actions` are {fix, another, close}.
  function check(id, actions) {
    var started = Date.now(), shown = null;
    var body = h('div', { 'class': 'setup-result', role: 'status' });
    var foot = h('div', { 'class': 'dialog-foot' });
    var timer = setInterval(update, TICK_MS);

    function update() {
      var printer = store.printers.get(id);
      if (!printer) return;
      var now = verdict(printer.status, Date.now() - started);
      // The colours of the spools often come a moment after the first answer.
      var key = now + (now === 'connected' ? JSON.stringify(loaded(printer.status)) : printer.status.message || '');
      if (key === shown) return;
      shown = key;
      draw(printer, now);
    }

    function again() { started = Date.now(); shown = null; update(); }

    function draw(printer, now) {
      var name = printer.record.name, about = brand(printer.record.kind);
      body.dataset.result = now;
      if (now === 'waiting') {
        dom.replace(body, h('p', { 'class': 'found-status is-working' }, 'Connecting to ' + name));
        dom.replace(foot, dom.button('Close', null, actions.close));
      } else if (now === 'connected') {
        var spools = loaded(printer.status);
        dom.replace(body, [h('p', { 'class': 'setup-word' }, dom.icon('check'), name + ' is connected'),
          spools.length > 0 && h('p', { 'class': 'setup-spools' }, 'Loaded now', spools.map(function (color) { return format.swatch(color); })),
          printer.record.printer_preset ? h('p', null, 'Open a model in Prepare and press Print. You see the colours before anything starts.')
            : h('p', { 'class': 'warn' }, dom.icon('alert'), 'It has no printer preset yet, so nothing can be sliced for it. Pick one under Change details.')]);
        dom.replace(foot, [!printer.record.printer_preset && dom.button('Change details', null, actions.fix, 'btn--quiet push'),
          dom.button('Add another', 'plus', actions.another), dom.button('Done', null, actions.close, 'btn--primary')]);
      } else {
        var refused = now === 'refused';
        dom.replace(body, [h('p', { 'class': 'setup-word' }, dom.icon(refused ? 'lock' : 'offline'), refused ? name + ' turned the ' + (about.code || 'code') + ' down' : name + ' doesn’t answer'),
          printer.status.message && h('p', null, printer.status.message),
          refused ? h('p', null, 'Compare it with the one on the printer’s screen. Some printers make a new one when their network settings change.')
            : [h('p', null, 'Check these:'), h('ul', { 'class': 'setup-steps' }, ANY_BRAND.concat(about.silent).map(function (text) { return h('li', null, text); }))],
          h('p', { 'class': 'quiet' }, 'It is saved, and Maelstrom keeps trying while it is open.')]);
        dom.replace(foot, [dom.button('Close', null, actions.close, 'btn--quiet push'), !refused && dom.button('Wait longer', 'retry', again),
          dom.button('Change details', 'edit', actions.fix, 'btn--primary')]);
      }
    }

    update();
    return { nodes: [h('div', { 'class': 'dialog-body' }, progress(3), body), foot], stop: function () { clearInterval(timer); } };
  }

  function loaded(status) {
    return (status.slots || []).filter(function (s) { return s.loaded && s.color; }).map(function (s) { return s.color; });
  }

  Fleet.setup = { progress: progress, needsPreparing: needsPreparing, prepare: prepare, verdict: verdict, check: check, PATIENCE_MS: PATIENCE_MS };
})(window.Fleet);
