// One live view per printer. A stream only exists while its tile is switched on, on screen and
// the page is visible: an hours-long stream nobody looks at is what eats the memory.
(function (Fleet) {
  'use strict';

  var h = Fleet.dom.h;

  var ANSWER_TIMEOUT_MS = 15000;
  // Windows can sit on "gathering" for seconds because of one dead adapter, long after the
  // address we need has turned up.
  var ICE_SETTLE_MS = 800;
  var ICE_TIMEOUT_MS = 4000;
  var SCROLL_AWAY_MS = 800;       // scrolling past shouldn't hang up and redial
  var RECONNECT_MS = 3000;
  // The Creator's camera takes its time while the printer is busy, and hangs up now and then. It always comes back.
  var MJPEG_TIMEOUT_MS = 30000;
  var MAX_RECONNECTS = 3;
  var SHARE_MS = 8000;            // the watch over the print looks every 10 s
  var STEADY_MS = 60000;          // live this long means the next drop is a new problem
  // The app redials a camera that went quiet for 15 s by itself. Only speak up when that didn't help.
  var FRAME_STALL_MS = 25000;
  var MAX_FRAME_CHARS = 6 * 1024 * 1024; // base64, far above any printer's JPEG
  var WANTED_KEY = 'fleet.cameras';

  var views = new Map(); // printer id -> view
  var appVisible = true;  // the view inside the app never hears that its tab was left, so the app says it

  // The app destroys the page when the tab is left, so which cameras were on has to live somewhere.
  function readWanted() {
    try { return JSON.parse(localStorage.getItem(WANTED_KEY)) || []; } catch (e) { return []; }
  }

  function saveWanted() {
    var ids = [];
    views.forEach(function (view, id) { if (view.wanted) ids.push(id); });
    try { localStorage.setItem(WANTED_KEY, JSON.stringify(ids)); } catch (e) { /* storage is off, they just start off next time */ }
  }

  function kindOf(camera) {
    return (typeof camera === 'string' ? camera : camera && camera.kind) || 'none';
  }

  // With `remember` off it starts switched off and nobody hears about it later.
  function CameraView(id, remember) {
    var self = this;
    this.id = id;
    this.name = '';
    this.available = false;
    this.onScreen = false;
    this.remember = remember;
    this.wanted = remember && readWanted().indexOf(id) >= 0;
    this.open = false;
    this.failed = false;
    this.reconnects = 0;

    this.picture = h('div', { 'class': 'cam-picture' });
    this.note = h('span', { 'class': 'cam-note' });
    this.retry = Fleet.dom.button('Try again', 'retry', function () { self.turn(true); }, 'btn--quiet');
    this.offButton = Fleet.dom.iconButton('Turn camera off', 'close', function () { self.turn(false); });
    this.sizeButton = Fleet.dom.iconButton('Enlarge camera', 'expand', function () { self.toggleLarge(); });
    this.onButton = Fleet.dom.button('Camera', 'camera', function () { self.turn(true); }, 'cam-on');
    this.frame = h('div', { 'class': 'cam' }, this.picture, this.note, this.retry,
      h('div', { 'class': 'cam-tools' }, this.sizeButton, this.offButton), this.onButton);
    this.frame.addEventListener('toggle', function (e) { if (e.newState === 'closed') self.shrunk(); });
    this.node = h('div', { 'class': 'cam-cell' }, this.frame);
    this.node.fleetCamera = this;
    watcher.observe(this.node);
    views.set(id, this);
    this.show('off');
  }

  CameraView.prototype.update = function (name, camera, reachable) {
    this.name = name;
    this.available = reachable && kindOf(camera) !== 'none';
    if (!this.available) this.failed = false; // it may work again once the printer is back
    this.node.classList.toggle('cam-cell--none', !this.available);
    this.onButton.setAttribute('aria-label', 'Show camera of ' + name);
    this.sync();
  };

  CameraView.prototype.turn = function (on) {
    this.wanted = on;
    this.failed = false;
    this.reconnects = 0;
    if (this.remember) saveWanted();
    if (!on && this.frame.matches(':popover-open')) this.frame.hidePopover();
    this.sync();
    (on ? this.offButton : this.onButton).focus({ preventScroll: true });
  };

  CameraView.prototype.sync = function () {
    var self = this;
    clearTimeout(this.leaveTimer);
    var run = this.wanted && !this.failed && this.available && appVisible && !document.hidden;
    if (run && this.onScreen) {
      if (!this.open && !this.reconnectTimer) this.connect();
    } else if (this.open && run) {
      this.leaveTimer = setTimeout(function () { self.disconnect(); }, SCROLL_AWAY_MS);
    } else {
      this.disconnect();
    }
    if (!this.wanted) this.show('off');
  };

  CameraView.prototype.show = function (state, note) {
    this.frame.dataset.state = state;
    this.note.textContent = note || '';
  };

  CameraView.prototype.connect = function () {
    this.open = true;
    this.show('waiting', 'Connecting');
    this.expectPicture();
    Fleet.bridge.post({ type: 'camera.open', id: this.id });
  };

  CameraView.prototype.disconnect = function () {
    clearTimeout(this.leaveTimer);
    clearTimeout(this.reconnectTimer);
    this.reconnectTimer = null;
    if (!this.open) return;
    this.open = false;
    this.release();
    Fleet.bridge.post({ type: 'camera.close', id: this.id });
  };

  // Lets go of the decoder, the socket and the last frame. Removing the element alone leaves
  // an MJPEG connection running until the garbage collector gets to it.
  CameraView.prototype.release = function () {
    clearTimeout(this.answerTimer);
    if (this.stopReading) this.stopReading();
    this.stopReading = null;
    if (this.peer) {
      this.peer.ontrack = this.peer.onconnectionstatechange = null;
      this.peer.close();
      this.peer = null;
    }
    if (this.media) {
      this.media.onload = this.media.onerror = this.media.onplaying = null;
      if (this.media.srcObject) {
        this.media.srcObject.getTracks().forEach(function (track) { track.stop(); });
        this.media.srcObject = null;
      } else {
        this.media.removeAttribute('src');
      }
      this.media.remove();
      this.media = null;
    }
    this.decoding = false;
  };

  CameraView.prototype.fail = function (why) {
    var self = this;
    var wasLive = this.frame.dataset.state === 'live';
    this.disconnect();
    if (wasLive && Date.now() - this.liveSince > STEADY_MS) this.reconnects = 0;
    // The Creator's camera turns everybody away while it has a viewer and for some seconds after.
    if (this.reconnects < MAX_RECONNECTS ? wasLive || this.patient : wasLive && this.patient) {
      this.reconnects++;
      this.show('waiting', 'Reconnecting');
      this.reconnectTimer = setTimeout(function () { self.reconnectTimer = null; self.sync(); }, RECONNECT_MS);
      return;
    }
    // Stays failed until he asks again, so a status update doesn't redial every few seconds.
    this.failed = true;
    this.show('error', why);
  };

  CameraView.prototype.live = function () {
    clearTimeout(this.answerTimer);
    this.liveSince = Date.now();
    if (this.patient) this.reconnects = 0;
    this.show('live');
  };

  CameraView.prototype.expectPicture = function (limit) {
    var self = this;
    clearTimeout(this.answerTimer);
    this.answerTimer = setTimeout(function () {
      // A K2's camera program can lock up: it still takes the call, then never sends a picture.
      var stuck = self.peer && self.peer.connectionState === 'connected';
      self.fail(stuck ? 'The printer’s camera is stuck. Restart the printer once it’s done printing.' : 'The camera didn’t answer.');
    }, limit || ANSWER_TIMEOUT_MS);
  };

  CameraView.prototype.expectNextFrame = function () {
    var self = this;
    clearTimeout(this.answerTimer);
    this.answerTimer = setTimeout(function () { self.fail('The camera stopped sending pictures.'); }, FRAME_STALL_MS);
  };

  CameraView.prototype.image = function () {
    var self = this;
    this.media = h('img', { alt: 'Live view of ' + this.name, decoding: 'async' });
    this.media.onerror = function () { self.fail('The camera picture didn’t load.'); };
    this.picture.appendChild(this.media);
    return this.media;
  };

  CameraView.prototype.canvas = function () {
    this.media = h('canvas', { role: 'img', 'aria-label': 'Live view of ' + this.name });
    this.picture.appendChild(this.media);
    return this.media;
  };

  CameraView.prototype.ready = function (kind, url, wantsPictures) {
    var self = this;
    this.release();
    this.patient = kind === 'mjpeg';
    this.expectPicture(this.patient ? MJPEG_TIMEOUT_MS : 0);
    if (kind === 'mjpeg') {
      if (!/^(https?:\/\/|data:image\/)/i.test(url || '')) { this.fail('The printer gave no usable camera address.'); return; }
      var sharer = wantsPictures && new Fleet.Mjpeg.Sharer(SHARE_MS, function (jpeg) {
        Fleet.bridge.post({ type: 'camera.still', id: self.id, jpeg: jpeg });
      });
      this.stopReading = Fleet.Mjpeg.read(url, {
        frame: function (bytes) {
          self.frameOf(bytes);
          if (sharer) sharer.offer(bytes, Date.now());
        },
        closed: function () { self.fail('The printer closed its camera.'); },
        // Not every camera lets a page read it. Showing it still works, only without noticing when it stops.
        refused: function () { self.image().onload = function () { self.live(); }; self.media.src = url; }
      });
    } else if (kind === 'webrtc') {
      this.offer();
    } else if (kind !== 'frames') {
      this.fail('This printer has no camera.');
    }
  };

  CameraView.prototype.offer = function () {
    var self = this;
    var peer = this.peer = new RTCPeerConnection(); // same network, so no STUN server to ask
    var video = this.media = h('video', { autoplay: true, playsinline: true, 'aria-label': 'Live view of ' + this.name });
    video.muted = true;
    video.onplaying = function () { self.live(); };
    this.picture.appendChild(video);
    peer.addTransceiver('video', { direction: 'recvonly' });
    peer.ontrack = function (e) { video.srcObject = e.streams[0] || new MediaStream([e.track]); };
    peer.onconnectionstatechange = function () {
      if (peer.connectionState === 'failed') self.fail('The camera connection dropped.');
    };
    peer.createOffer()
      .then(function (offer) { return peer.setLocalDescription(offer); })
      .then(function () { return iceFinished(peer); })
      .then(function () {
        // The printer can't take candidates one by one, so the offer has to carry them all.
        // They come out as <uuid>.local names. A K2 reportedly wants a plain IP (not checked on
        // a real printer), and only the app can put that in.
        if (self.peer === peer) Fleet.bridge.post({ type: 'camera.offer', id: self.id, sdp: peer.localDescription.sdp });
      })
      .catch(function () { if (self.peer === peer) self.fail('The live view couldn’t start.'); });
  };

  function iceFinished(peer) {
    return new Promise(function (resolve) {
      if (peer.iceGatheringState === 'complete') { resolve(); return; }
      var settle = null;
      var limit = setTimeout(finish, ICE_TIMEOUT_MS);
      function finish() {
        clearTimeout(limit);
        clearTimeout(settle);
        peer.onicecandidate = null;
        resolve();
      }
      peer.onicecandidate = function (e) {
        if (!e.candidate) finish();
        else if (!settle) settle = setTimeout(finish, ICE_SETTLE_MS);
      };
    });
  }

  CameraView.prototype.answer = function (sdp, error) {
    var self = this, peer = this.peer;
    if (!peer || peer.signalingState !== 'have-local-offer') return; // answer to a view that was closed again
    if (error || !sdp) { this.fail(error || 'The camera didn’t answer.'); return; }
    peer.setRemoteDescription({ type: 'answer', sdp: sdp }).catch(function () {
      if (self.peer === peer) self.fail('The camera sent an answer this app can’t use.');
    });
  };

  // Frames replace each other. One that comes in while the last is still decoding is dropped.
  CameraView.prototype.jpeg = function (base64) {
    if (this.decoding || typeof base64 !== 'string' || base64.length > MAX_FRAME_CHARS) return;
    var bytes;
    try { bytes = Uint8Array.from(atob(base64), function (c) { return c.charCodeAt(0); }); } catch (e) { return; }
    this.frameOf(bytes);
  };

  // Drawn over the last one only once it's decoded. An <img> that gets a new address goes blank until then, and with a
  // picture or two a second that was a flicker.
  CameraView.prototype.frameOf = function (bytes) {
    var self = this;
    if (this.decoding) return;
    var canvas = this.media || this.canvas();
    this.decoding = true;
    createImageBitmap(new Blob([bytes], { type: 'image/jpeg' })).then(function (picture) {
      if (self.media === canvas) {
        if (canvas.width !== picture.width || canvas.height !== picture.height) {
          canvas.width = picture.width;
          canvas.height = picture.height;
        }
        canvas.getContext('2d').drawImage(picture, 0, 0);
        self.decoding = false;
        if (self.frame.dataset.state !== 'live') self.live();
        self.expectNextFrame();
      }
      picture.close();
    }).catch(function () {
      if (self.media === canvas) self.decoding = false; // a broken picture, the next one may be fine
    });
  };

  // A popover goes to the top layer without moving in the document, so the stream keeps running,
  // and Esc or a click beside it closes it for free.
  CameraView.prototype.toggleLarge = function () {
    if (this.frame.matches(':popover-open')) { this.frame.hidePopover(); return; }
    this.frame.popover = 'auto';
    this.frame.showPopover();
    Fleet.dom.replace(this.sizeButton, Fleet.dom.icon('shrink'));
    this.label('Make camera small');
    this.sizeButton.focus();
  };

  CameraView.prototype.shrunk = function () {
    this.frame.popover = null;
    Fleet.dom.replace(this.sizeButton, Fleet.dom.icon('expand'));
    this.label('Enlarge camera');
  };

  CameraView.prototype.label = function (text) {
    this.sizeButton.title = text;
    this.sizeButton.setAttribute('aria-label', text);
  };

  CameraView.prototype.destroy = function () {
    this.disconnect();
    watcher.unobserve(this.node);
    views.delete(this.id);
  };

  var watcher = new IntersectionObserver(function (entries) {
    entries.forEach(function (entry) {
      var view = entry.target.fleetCamera;
      // The enlarged view leaves its cell empty but is very much on screen.
      view.onScreen = entry.isIntersecting || view.frame.matches(':popover-open');
      view.sync();
    });
  });

  function forOpen(fn) {
    return function (message) {
      var view = views.get(message.id);
      if (view && view.open) fn(view, message);
    };
  }

  Fleet.bridge.on('camera.ready', forOpen(function (view, m) { view.ready(m.kind, m.url, m.share === true); }));
  Fleet.bridge.on('camera.answer', forOpen(function (view, m) { view.answer(m.sdp, m.error); }));
  Fleet.bridge.on('camera.frame', forOpen(function (view, m) { view.jpeg(m.jpeg); }));

  function syncAll() { views.forEach(function (view) { view.sync(); }); }

  Fleet.bridge.on('visible', function (m) { appVisible = m.value !== false; syncAll(); });
  document.addEventListener('visibilitychange', syncAll);
  window.addEventListener('pagehide', function () { views.forEach(function (view) { view.disconnect(); }); });

  Fleet.camera = { create: function (id, remember) { return new CameraView(id, remember !== false); } };
})(window.Fleet);
