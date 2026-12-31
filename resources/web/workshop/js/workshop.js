// Ties the app's messages to the sections of the page.
(function (Workshop) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h;

  var content = document.getElementById('content'), nav = document.getElementById('sections');
  var actions = document.getElementById('actions'), notices = document.getElementById('notices');
  var shown = Workshop.sections[0], drawn = '';

  Workshop.state = null;

  var buttons = Workshop.sections.map(function (section) {
    var button = h('button', { type: 'button', onclick: function () { show(section); } }, section.name);
    nav.appendChild(button);
    return button;
  });

  function mark() { buttons.forEach(function (button, i) { button.setAttribute('aria-current', String(Workshop.sections[i] === shown)); }); }

  function show(section) {
    shown = section;
    notices.textContent = '';
    content.textContent = '';
    drawn = '';
    mark();
    redraw();
  }

  // The app sends everything whenever anything changed. Only what is on screen is drawn again, and only when it is
  // different, or a menu he has open would snap shut.
  function redraw() {
    var state = Workshop.state;
    if (!state) return;
    var key = shown.key + JSON.stringify(shown.part(state));
    if (key === drawn) return;
    var active = document.activeElement, focus = content.contains(active) && active.dataset.focus;
    var scrolled = {};
    content.querySelectorAll('[data-scroll]').forEach(function (node) { scrolled[node.dataset.scroll] = node.scrollTop; });
    dom.replace(actions, shown.actions ? shown.actions() : []);
    dom.replace(content, shown.draw(state));
    drawn = shown.key + JSON.stringify(shown.part(state)); // drawing can choose a print
    content.querySelectorAll('[data-scroll]').forEach(function (node) { node.scrollTop = scrolled[node.dataset.scroll] || 0; });
    var again = focus && content.querySelector('[data-focus="' + CSS.escape(focus) + '"]');
    if (again) again.focus({ preventScroll: true });
  }
  Workshop.redraw = redraw;

  function notice(text) {
    dom.replace(notices, h('div', { 'class': 'notice' }, dom.icon('alert'), h('p', null, text), dom.iconButton('Dismiss', 'close', function () { notices.textContent = ''; }, 'btn--quiet')));
  }

  function silent() {
    dom.replace(content, h('div', { 'class': 'nothing' }, h('strong', null, 'Can’t reach your workshop'), h('p', null, 'This page got no answer from Maelstrom itself.'),
      dom.button('Try again', 'retry', function () { content.textContent = ''; Fleet.bridge.retry(silent); }, 'btn--primary')));
  }

  Fleet.bridge.on('state', function (message) { Workshop.state = message; redraw(); });
  Fleet.bridge.on('found', function (message) { Workshop.onFound(message); redraw(); });
  Fleet.bridge.on('run', function (message) { Workshop.onRun(message); redraw(); });
  Fleet.bridge.on('spool.saved', function () { Workshop.editor.saved(); });
  Fleet.bridge.on('error', function (message) {
    drawn = ''; // a number that was refused goes back to the old one
    redraw();
    if (!Workshop.editor.onError(message.message)) notice(message.message);
  });

  ['dragover', 'drop'].forEach(function (type) { window.addEventListener(type, function (e) { e.preventDefault(); }); });
  mark();
  Fleet.bridge.start(silent);
})(window.Workshop);
