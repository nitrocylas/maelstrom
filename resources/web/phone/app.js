// Asks the PC for the state every two seconds while he looks, and shows the page he is on.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h;
  var ASK_EVERY_MS = 2000;
  var AWAY_EVERY_MS = 5000;
  var MAX_NOTICES = 3;

  var view = document.getElementById('view');
  var tabs = document.getElementById('tabs');
  var notices = document.getElementById('notices');
  var state = null, timer = null, asking = false, away = null, lastNote = null;

  function notice(text) {
    if (Array.from(notices.children).some(function (n) { return n.dataset.text === text; })) return;
    while (notices.children.length >= MAX_NOTICES) notices.firstChild.remove();
    var node = h('div', { 'class': 'notice', 'data-text': text }, dom.icon('alert'), h('p', null, text), dom.iconButton('Dismiss', 'close', function () { node.remove(); }, 'btn--quiet'));
    notices.appendChild(node);
    return node;
  }

  // One tap on its way to the PC. The button waits with it, so an impatient second tap isn't a second command.
  function run(button, type, fields) {
    if (button) { button.disabled = true; button.setAttribute('aria-busy', 'true'); }
    return Fleet.api.tell(type, fields).catch(function (problem) { notice(problem.message); }).then(function () {
      if (button) { button.disabled = false; button.removeAttribute('aria-busy'); }
      ask();
    });
  }

  function draw() {
    if (!state) return;
    var parts = location.hash.replace(/^#\/?/, '').split('/');
    if (parts[0] !== 'printer') Fleet.printer.close();
    if (parts[0] === 'printer') Fleet.printer.show(view, state, decodeURIComponent(parts[1] || ''));
    else if (parts[0] === 'print') Fleet.print.show(view, state);
    else Fleet.printers.show(view, state);
    tabs.querySelectorAll('a').forEach(function (tab) {
      if ((tab.hash === '#/print') === (parts[0] === 'print')) tab.setAttribute('aria-current', 'page'); else tab.removeAttribute('aria-current');
    });
  }

  function take(fresh) {
    state = fresh;
    if (away) { away.remove(); away = null; }
    view.removeAttribute('aria-busy');
    // What was said before he opened the page is old news.
    if (lastNote !== null) state.notes.forEach(function (note) { if (note.id > lastNote) notice(note.text); });
    lastNote = Math.max.apply(null, [lastNote || 0].concat(state.notes.map(function (n) { return n.id; })));
    draw();
  }

  function next(wait) { clearTimeout(timer); timer = setTimeout(ask, wait); }

  function ask() {
    if (asking || document.hidden || !Fleet.api.isPaired()) return;
    asking = true;
    Fleet.api.state().then(function (fresh) { take(fresh); next(ASK_EVERY_MS); }, function (problem) {
      if (!Fleet.api.isPaired()) return;
      if (!away) away = notice(problem.message);
      if (!state) dom.replace(view, h('p', { 'class': 'quiet' }, 'Waiting for the PC.'));
      next(AWAY_EVERY_MS);
    }).finally(function () { asking = false; });
  }

  function begin() {
    dom.setHidden(tabs, false);
    view.setAttribute('aria-busy', 'true');
    view.dataset.page = '';
    dom.replace(view, h('p', { 'class': 'quiet' }, 'Asking the PC'));
    ask();
  }

  function pair() {
    clearTimeout(timer);
    state = null;
    Fleet.printer.close();
    dom.setHidden(tabs, true);
    view.dataset.page = 'pair';
    Fleet.pair.show(view, begin);
  }

  Fleet.app = { run: run, notice: notice };
  Fleet.api.whenLost(pair);
  dom.replace(tabs, [['#/', 'printer', 'Printers'], ['#/print', 'send', 'Print']].map(function (tab) {
    return h('a', { href: tab[0] }, dom.icon(tab[1]), h('span', null, tab[2]));
  }));
  window.addEventListener('hashchange', function () { draw(); window.scrollTo(0, 0); });
  document.addEventListener('visibilitychange', ask);
  if (Fleet.api.isPaired()) begin(); else pair();
})(window.Fleet);
