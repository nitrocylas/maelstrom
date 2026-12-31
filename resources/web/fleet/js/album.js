// The pictures the watch took of the last print. He slides to where the spaghetti starts and says so, which is how
// the watch learns what it missed. Opened from the watch settings on the Device page.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h;

  var ASK_AFTER_MS = 80; // sliding over a hundred pictures shouldn't ask for all of them

  var dialog = null, id = '', taken = [], at = 0, marked = -1, asking = 0;
  var photos = new Map(); // when it was taken -> data URL
  var picture, when, slider, before, after, starts, fine, said, title;

  function open(printer) {
    if (dialog) return;
    id = printer;
    taken = [];
    photos.clear();
    title = h('h2', { id: 'album-title', tabindex: -1, autofocus: true }, 'How did this print go?');
    picture = h('img', { alt: 'The print at this moment' });
    when = h('span', { 'class': 'album-when' });
    slider = h('input', { type: 'range', min: 0, step: 1, 'aria-label': 'Picture', oninput: function () { show(Number(slider.value)); } });
    before = dom.iconButton('Earlier', 'back', function () { show(at - 1); }, 'btn--quiet');
    after = dom.iconButton('Later', 'send', function () { show(at + 1); }, 'btn--quiet');
    starts = dom.button('Spaghetti starts here', 'alert', function () { mark(taken[at]); }, 'btn--primary');
    fine = dom.button('No spaghetti', 'check', function () { mark(0); });
    said = h('p', { 'class': 'album-said', role: 'status' });
    dialog = h('dialog', { 'class': 'dialog dialog--wide', 'aria-labelledby': 'album-title' },
      h('header', { 'class': 'dialog-head' }, title, dom.iconButton('Close', 'close', function () { dialog.close(); }, 'btn--quiet')),
      h('div', { 'class': 'dialog-body album' },
        h('p', { 'class': 'album-hint' }, 'Go to the first picture with loose strands. The pictures stay on this PC.'),
        h('div', { 'class': 'album-picture' }, picture), h('div', { 'class': 'album-row' }, before, slider, after, when)),
      h('div', { 'class': 'dialog-foot' }, said, fine, starts));
    dialog.addEventListener('close', function () { clearTimeout(asking); dialog.remove(); dialog = null; photos.clear(); });
    document.body.appendChild(dialog);
    lock(true);
    dialog.showModal();
    Fleet.bridge.post({ type: 'watch.album', id: id });
  }

  function lock(busy) { [slider, before, after, starts, fine].forEach(function (control) { control.disabled = busy; }); }

  function show(index) {
    at = Math.max(0, Math.min(taken.length - 1, index));
    slider.value = at;
    before.disabled = at === 0;
    after.disabled = at === taken.length - 1;
    dom.setText(when, new Date(taken[at] * 1000).toLocaleTimeString([], { hour: 'numeric', minute: '2-digit' }));
    draw();
    clearTimeout(asking);
    asking = setTimeout(function () {
      // The neighbours too, so stepping is immediate.
      [at, at + 1, at - 1].forEach(function (i) {
        if (i < 0 || i >= taken.length || photos.has(taken[i])) return;
        photos.set(taken[i], '');
        Fleet.bridge.post({ type: 'watch.photo', id: id, taken: taken[i] });
      });
    }, ASK_AFTER_MS);
  }

  // Until the right one is there the last one stays, that flickers less.
  function draw() {
    var photo = photos.get(taken[at]);
    if (photo) picture.src = photo;
    picture.classList.toggle('is-old', !photo);
    starts.setAttribute('aria-pressed', String(marked === taken[at]));
  }

  function mark(first) {
    lock(true);
    dom.setText(said, '');
    Fleet.bridge.post({ type: 'watch.mark', id: id, first: first });
  }

  function words() {
    if (marked < 0) return '';
    return marked === 0 ? 'Saved as a good print.' : 'Saved. Spaghetti from ' +
      new Date(marked * 1000).toLocaleTimeString([], { hour: 'numeric', minute: '2-digit' }) + ' on.';
  }

  Fleet.bridge.on('watch.album', function (message) {
    if (!dialog || message.id !== id) return;
    taken = message.taken || [];
    marked = message.marked;
    if (!taken.length) {
      dom.setText(said, 'There are no pictures of this print yet.');
      return;
    }
    if (message.job) dom.setText(title, 'How did ' + Fleet.format.jobName(message.job) + ' go?');
    slider.max = taken.length - 1;
    lock(false);
    dom.setText(said, words());
    // What went wrong is most often still there at the end.
    show(marked > 0 ? taken.indexOf(marked) : taken.length - 1);
  });

  Fleet.bridge.on('watch.photo', function (message) {
    if (!dialog || message.id !== id || !message.jpeg) return;
    photos.set(message.taken, 'data:image/jpeg;base64,' + message.jpeg);
    draw();
  });

  Fleet.bridge.on('watch.marked', function (message) {
    if (!dialog || message.id !== id) return;
    marked = message.marked;
    lock(false);
    show(at);
    dom.setText(said, message.error || words());
  });

  Fleet.album = { open: open };
})(window.Fleet);
