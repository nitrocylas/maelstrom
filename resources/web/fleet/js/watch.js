// What the app says about a print it watches through the camera: the warning with the picture it is about, and how
// closely it should look. Older versions of the app don't send `watch`, then none of this shows up.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h;

  var pictures = new Map(); // printer id -> the last `watch.picture` message
  var cards = new Set();

  var SENSITIVITY = [['low', 'Low'], ['normal', 'Normal'], ['high', 'High']];
  var STATES = {
    waiting: 'Starts by itself with the next print.',
    watching: 'Looking at the camera every 10 seconds.',
    no_picture: 'No pictures from this camera right now, so nobody is watching.'
  };

  // The warning. Hidden as long as everything looks fine.
  function WatchCard(id) {
    this.id = id;
    this.picture = h('div', { 'class': 'watch-picture' });
    this.title = h('strong');
    this.text = h('p');
    this.pause = dom.button('Pause print', 'pause', this.pausePrint.bind(this), 'btn--primary');
    this.ignore = dom.button('It’s fine', 'check', this.letItRun.bind(this));
    this.node = h('section', { 'class': 'watch', role: 'alert', hidden: true }, this.picture,
      h('div', { 'class': 'watch-words' }, this.title, this.text, h('div', { 'class': 'watch-buttons' }, this.pause, this.ignore)));
    cards.add(this);
  }

  WatchCard.prototype.update = function (printer) {
    var alert = printer.watch && printer.watch.alert, state = printer.status.state;
    if (!alert) this.dismissed = null;
    var show = !!alert && alert.key !== this.dismissed;
    dom.setHidden(this.node, !show);
    if (!show) return;

    var failing = alert.level === 'failing', running = state === 'printing';
    this.key = alert.key;
    this.node.dataset.level = alert.level;
    dom.setText(this.title, failing ? 'This print is failing' : 'This print may be failing');
    dom.setText(this.text, alert.paused ? 'It looks like spaghetti, so the print was paused for you. Check the bed, then go on or cancel.'
      : running ? 'It looks like loose strands in the marked spot. Have a look before it gets worse.'
      : 'The print is stopped. Check the bed before you go on.');
    dom.setHidden(this.pause, !running);
    if (!running) this.setBusy(false);
    this.drawPicture();
  };

  WatchCard.prototype.drawPicture = function () {
    var known = pictures.get(this.id), fits = known && known.key === this.key;
    dom.setHidden(this.picture, !fits);
    if (!fits) {
      if (this.asked !== this.key) Fleet.bridge.post({ type: 'watch.picture', id: this.id });
      this.asked = this.key;
      return;
    }
    if (this.drawn === known) return;
    this.drawn = known;
    var percent = function (value) { return (Fleet.format.clamp01(value) * 100).toFixed(1) + '%'; };
    dom.replace(this.picture, [h('img', { alt: 'What the camera saw', src: 'data:image/jpeg;base64,' + known.jpeg })].concat(
      (known.strands || []).map(function (s) {
        return h('i', { style: 'left:' + percent(s[0]) + ';top:' + percent(s[1]) + ';width:' + percent(s[2] - s[0]) + ';height:' + percent(s[3] - s[1]) });
      })));
  };

  WatchCard.prototype.setBusy = function (busy) {
    this.pause.disabled = busy;
    this.pause.setAttribute('aria-busy', String(busy));
  };

  WatchCard.prototype.pausePrint = function () {
    this.setBusy(true);
    Fleet.bridge.post({ type: 'printer.control', id: this.id, action: 'pause' });
  };

  WatchCard.prototype.letItRun = function () {
    this.dismissed = this.key; // at once, the app only says it with the next status
    dom.setHidden(this.node, true);
    Fleet.bridge.post({ type: 'watch.ignore', id: this.id });
  };

  // Something he asked for didn't work.
  WatchCard.prototype.release = function () { this.setBusy(false); };
  WatchCard.prototype.destroy = function () { cards.delete(this); this.node.remove(); };

  Fleet.bridge.on('watch.picture', function (message) {
    pictures.set(message.id, message);
    cards.forEach(function (card) { if (card.id === message.id && !card.node.hidden) card.drawPicture(); });
  });

  // On or off, how easily it warns, and whether it may pause.
  function WatchSettings(getId) {
    var self = this;
    this.getId = getId;
    this.on = h('input', { type: 'checkbox', onchange: function () { self.send(); } });
    this.pause = h('input', { type: 'checkbox', onchange: function () { self.send(); } });
    this.levels = SENSITIVITY.map(function (level) {
      return h('button', { type: 'button', 'class': 'pick', onclick: function () { self.level = level[0]; self.send(); } }, h('span', null, level[1]));
    });
    this.state = h('p', { 'class': 'watch-state' });
    this.teach = dom.button('It missed something?', 'camera', function () { Fleet.album.open(self.getId()); }, 'btn--quiet watch-teach');
    this.more = h('div', { 'class': 'watch-more' },
      h('div', { 'class': 'watch-level' }, h('span', null, 'Sensitivity'), h('div', { 'class': 'picker', role: 'group', 'aria-label': 'Sensitivity' }, this.levels)),
      h('label', { 'class': 'check' }, this.pause, 'Pause by itself when it’s sure'));
    this.node = h('section', { hidden: true }, h('h2', null, dom.icon('camera'), 'Spaghetti watch'),
      h('div', { 'class': 'watch-set' }, h('label', { 'class': 'check' }, this.on, 'Watch prints on this printer'), this.state, this.more, this.teach));
  }

  WatchSettings.prototype.update = function (printer) {
    var watch = printer && printer.watch;
    dom.setHidden(this.node, !watch || !watch.possible);
    if (!watch) return;
    this.level = watch.sensitivity;
    this.on.checked = !!watch.enabled;
    this.pause.checked = !!watch.pause;
    dom.setHidden(this.teach, !watch.photos); // none yet, or an older app that doesn't keep any
    this.draw(watch.state);
  };

  WatchSettings.prototype.draw = function (state) {
    var self = this;
    this.levels.forEach(function (button, i) { button.setAttribute('aria-pressed', String(SENSITIVITY[i][0] === self.level)); });
    dom.setHidden(this.more, !this.on.checked);
    if (state !== undefined) dom.setText(this.state, this.on.checked && STATES[state] || '');
    dom.setHidden(this.state, !this.on.checked || !this.state.textContent);
  };

  WatchSettings.prototype.send = function () {
    this.draw();
    Fleet.bridge.post({ type: 'watch.set', id: this.getId(), enabled: this.on.checked, sensitivity: this.level, pause: this.pause.checked });
  };

  Fleet.WatchCard = WatchCard;
  Fleet.WatchSettings = WatchSettings;
})(window.Fleet);
