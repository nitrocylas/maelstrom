// A camera that is plugged into this PC and looks at a printer, next to the printer's own. Which one belongs to
// which printer stays here, nothing of it goes to the app or the printer.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h;

  var KEY = 'fleet.pcCameras'; // printer id -> { device, label, turned }
  var QUARTER = 90, FULL = 360;
  var WANTED = { width: { ideal: 1280 }, height: { ideal: 720 }, frameRate: { ideal: 15, max: 30 } }; // sharp enough, easy on the PC

  function saved() {
    try { return JSON.parse(localStorage.getItem(KEY)) || {}; } catch (e) { return {}; }
  }

  function save(id, choice) {
    var all = saved();
    if (choice) all[id] = choice; else delete all[id];
    try { localStorage.setItem(KEY, JSON.stringify(all)); } catch (e) { /* storage is off, he picks it again next time */ }
  }

  function cameras() {
    return navigator.mediaDevices.enumerateDevices().then(function (all) {
      return all.filter(function (device) { return device.kind === 'videoinput'; });
    });
  }

  // Windows hands out new ids now and then, the name is still the same.
  function find(list, choice) {
    return list.filter(function (d) { return d.deviceId && d.deviceId === choice.device; })[0] ||
      list.filter(function (d) { return d.label && d.label === choice.label; })[0];
  }

  // `changed` hears when a camera was picked or taken away.
  function PcCamera(id, changed) {
    var self = this;
    this.id = id;
    this.changed = changed;
    this.choice = saved()[id] || null;
    this.running = false;

    this.video = h('video', { autoplay: true, playsinline: true, 'aria-label': 'Camera on this PC' });
    this.video.muted = true;
    this.video.onplaying = function () { self.show('live'); };
    this.note = h('span', { 'class': 'cam-note' });
    this.again = dom.button('Try again', 'retry', function () { self.stop(); self.run(true); }, 'btn--quiet');
    this.frame = h('div', { 'class': 'cam pc-cam' }, h('div', { 'class': 'pc-cam-picture' }, this.video), this.note, this.again,
      h('div', { 'class': 'cam-tools' },
        dom.iconButton('Turn the picture', 'rotate', function () { self.turn(); }),
        dom.iconButton('Take this camera away', 'close', function () { self.remove(); })));
    this.node = h('div', { 'class': 'cam-cell' }, this.frame);
    this.show('off');
  }

  PcCamera.possible = function () { return !!(navigator.mediaDevices && navigator.mediaDevices.getUserMedia); };

  PcCamera.prototype.isChosen = function () { return !!this.choice; };

  PcCamera.prototype.show = function (state, note) {
    this.frame.dataset.state = state;
    dom.setText(this.note, note || '');
    this.frame.dataset.turned = String(this.choice && this.choice.turned || 0);
  };

  // Only while somebody looks, the lamp of the camera goes off with it.
  PcCamera.prototype.run = function (on) {
    if (!on || !this.choice) { this.stop(); return; }
    if (this.running) return;
    var self = this, turn = this.running = {};
    this.show('waiting', 'Connecting');
    cameras().then(function (list) {
      var device = find(list, self.choice);
      // Without permission so far they have no names, then the saved id is the best guess.
      var which = device ? device.deviceId : self.choice.device;
      return navigator.mediaDevices.getUserMedia({ audio: false, video: Object.assign({ deviceId: { exact: which } }, WANTED) });
    }).then(function (stream) {
      if (self.running !== turn) { end(stream); return; } // left in the meantime
      self.video.srcObject = stream;
      stream.getVideoTracks()[0].onended = function () { if (self.running === turn) self.fail('The camera was unplugged.'); };
    }).catch(function (error) {
      if (self.running === turn) self.fail(why(error));
    });
  };

  PcCamera.prototype.stop = function () {
    this.running = false;
    end(this.video.srcObject);
    this.video.srcObject = null;
    this.show('off');
  };

  PcCamera.prototype.fail = function (text) {
    end(this.video.srcObject);
    this.video.srcObject = null;
    this.show('error', text); // still `running`, so a status update doesn't try again every two seconds
  };

  PcCamera.prototype.turn = function () {
    this.choice.turned = ((this.choice.turned || 0) + QUARTER) % FULL;
    save(this.id, this.choice);
    this.frame.dataset.turned = String(this.choice.turned);
  };

  PcCamera.prototype.remove = function () {
    this.stop();
    this.choice = null;
    save(this.id, null);
    this.changed();
  };

  // Asks for any camera first, before that Windows keeps the names to itself.
  PcCamera.prototype.pick = function () {
    var self = this;
    navigator.mediaDevices.getUserMedia({ audio: false, video: true }).then(function (stream) {
      return cameras().then(function (list) { end(stream); return list; }, function (error) { end(stream); throw error; });
    }, function (error) {
      // The first one may be busy or a headset that is switched off, the others are still worth a try.
      return cameras().then(function (list) {
        if (!list.some(function (d) { return d.label; })) throw error;
        return list;
      });
    }).then(function (list) { self.choose(list); }).catch(function (error) { Fleet.app.notice(why(error)); });
  };

  PcCamera.prototype.choose = function (list) {
    var self = this;
    var dialog = h('dialog', { 'class': 'dialog pc-cam-dialog', 'aria-label': 'Pick a camera' },
      h('header', { 'class': 'dialog-head' }, h('h2', null, 'Pick a camera'), dom.iconButton('Close', 'close', function () { dialog.close(); }, 'btn--quiet')),
      h('div', { 'class': 'dialog-body' }, h('p', null, 'It shows next to the printer’s own camera.'),
      h('ul', { 'class': 'pc-cams' }, list.map(function (device) {
        return h('li', null, dom.button(device.label || 'Camera', 'camera', function () {
          self.stop();
          self.choice = { device: device.deviceId, label: device.label, turned: 0 };
          save(self.id, self.choice);
          dialog.close();
          self.changed();
        }));
      }))));
    dialog.addEventListener('close', function () { dialog.remove(); });
    document.body.appendChild(dialog);
    dialog.showModal();
  };

  function end(stream) {
    if (stream) stream.getTracks().forEach(function (track) { track.onended = null; track.stop(); });
  }

  function why(error) {
    switch (error && error.name) {
      case 'NotFoundError': case 'OverconstrainedError': return 'The camera isn’t plugged in.';
      case 'NotReadableError': case 'AbortError': return 'Another program is using the camera.';
      case 'NotAllowedError': return 'Windows doesn’t let Maelstrom use the camera. Look under Privacy, Camera.';
      default: return 'The camera didn’t start.';
    }
  }

  Fleet.PcCamera = PcCamera;
})(window.Fleet);
