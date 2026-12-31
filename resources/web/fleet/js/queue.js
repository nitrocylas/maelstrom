// The jobs that wait for one printer: look, change the order, take one out. Starting the next one
// is the button in the printer's row, next to the state of that printer.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format, store = Fleet.store;

  var dialog = null;
  var body, title, problem;
  var printerId = null;
  var drawn = null;

  function open(id) {
    if (dialog) return;
    printerId = id;
    drawn = null;
    title = h('h2', { id: 'queue-title', tabindex: -1, autofocus: true });
    body = h('div', { 'class': 'dialog-body' });
    problem = h('p', { 'class': 'form-error', role: 'alert' });
    dialog = h('dialog', { 'class': 'dialog', 'aria-labelledby': 'queue-title' },
      h('header', { 'class': 'dialog-head' }, title,
        dom.iconButton('Close', 'close', function () { dialog.close(); }, 'btn--quiet')), body, problem);
    dialog.addEventListener('close', function () { dialog.remove(); dialog = null; });
    document.body.appendChild(dialog);
    update();
    dialog.showModal();
  }

  function update() {
    if (!dialog) return;
    var printer = store.printers.get(printerId);
    if (!printer) { dialog.close(); return; }
    dom.setText(title, 'Queue for ' + (printer.record.name || printer.record.host));
    var job = store.jobs.get(printerId);
    var inUse = store.jobActive(job) ? job.queued : '';
    var key = JSON.stringify([printer.queue, inUse]);
    if (key === drawn) return;
    drawn = key;

    // Redrawing would throw keyboard users back to the top. At the end of the list a button that
    // can't be used any more hands over to the other one.
    var focus = dialog.contains(document.activeElement) && document.activeElement.dataset.focus;
    dom.replace(body, printer.queue.length ? [
      h('p', { 'class': 'queue-hint' }, 'The first one starts when you press “Bed is clear, start” in the printer’s row.'),
      h('ul', { 'class': 'queue' }, printer.queue.map(function (queued, i) { return line(queued, i, printer.queue.length, queued.id === inUse); }))
    ] : h('p', { 'class': 'plain' }, 'Nothing is waiting for this printer.'));
    if (!focus) return;
    var again = body.querySelector('[data-focus="' + CSS.escape(focus) + '"]');
    if (again && again.disabled) again = again.parentNode.querySelector('button:not(:disabled)');
    (again || title).focus({ preventScroll: true });
  }

  function line(queued, place, count, inUse) {
    var facts = [queued.copies > 1 && queued.copies + ' to print, each', queued.seconds > 0 && format.duration(queued.seconds), queued.grams > 0 && format.grams(queued.grams)].filter(Boolean);
    var button = function (label, icon, key, disabled, onclick) {
      var node = dom.iconButton(label + ' ' + queued.title, icon, onclick, 'btn--quiet');
      node.title = label;
      node.disabled = disabled;
      node.dataset.focus = key + queued.id;
      return node;
    };
    return h('li', null,
      h('div', { 'class': 'queue-job' }, h('strong', null, queued.title),
        h('span', { 'class': queued.problem ? 'queue-problem' : 'quiet' }, queued.problem || (inUse ? 'Open right now' : facts.join(', ')))),
      button('Move up', 'up', 'up-', place === 0, function () { move(queued.id, place - 1); }),
      button('Move down', 'down', 'down-', place === count - 1, function () { move(queued.id, place + 1); }),
      button('Remove', 'close', 'remove-', inUse, function () { askRemove(queued); }));
  }

  function move(id, to) {
    problem.textContent = '';
    Fleet.bridge.post({ type: 'queue.move', printer: printerId, job: id, to: to });
  }

  function askRemove(queued) {
    var printer = printerId;
    problem.textContent = '';
    dom.confirmAction({
      title: 'Remove ' + queued.title + ' from the queue?', body: 'To print it later you have to slice it again.',
      keep: 'Keep it', confirm: 'Remove'
    }).then(function (yes) { if (yes) Fleet.bridge.post({ type: 'queue.remove', printer: printer, job: queued.id }); });
  }

  Fleet.queue = {
    open: open,
    update: update,
    // True when the dialog is open and shows it, a notice on the page would be behind it.
    onError: function (text) {
      if (dialog) problem.textContent = text;
      return !!dialog;
    }
  };
})(window.Fleet);
