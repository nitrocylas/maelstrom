// The only file that talks to the app. See docs/HLSD/fleet.md for the messages.
(function (Fleet) {
  'use strict';

  var WX_CHECK_MS = 50;       // the host registers window.wx a moment after the page starts
  var READY_REPEAT_MS = 3000; // ask again if `ready` got lost on the way
  var GIVE_UP_MS = 12000;

  // Fleet's is for the Device page too. A page with its own names it in <html data-mock>.
  var OWN = document.documentElement.dataset.mock;
  var MOCK = OWN ? new URL(OWN, location.href).href : new URL('../mock.js', document.currentScript.src).href;

  var listeners = {};
  var answered = false;

  function on(type, fn) {
    (listeners[type] = listeners[type] || []).push(fn);
  }

  function post(message) {
    window.orca.postMessage(message);
  }

  function receive(payload) {
    // WebHosting.cpp hands over the bare object, the protocol doc says {data: obj}. Take both.
    var message = payload && !payload.type && payload.data ? payload.data : payload;
    if (!message || typeof message.type !== 'string') return;
    if (message.type === 'state') answered = true;
    (listeners[message.type] || []).forEach(function (fn) {
      // The bridge swallows exceptions, so without this a bug here would leave no trace.
      try { fn(message); } catch (e) { console.error('fleet: ' + message.type, e); }
    });
  }

  function sayReady(onSilence) {
    var started = Date.now(), lastAsked = 0;
    (function tick() {
      if (answered) return;
      if (Date.now() - started > GIVE_UP_MS) { onSilence(); return; }
      if ((window.wx || Fleet.mocked) && Date.now() - lastAsked > READY_REPEAT_MS) {
        lastAsked = Date.now();
        post({ type: 'ready' });
      }
      setTimeout(tick, WX_CHECK_MS);
    })();
  }

  function start(onSilence) {
    function connect() {
      window.orca.onMessage(receive);
      sayReady(onSilence);
    }
    // window.orca is there before any page script when the app hosts us, window.wx may still be
    // on its way. Checking wx alone could show made-up printers inside the real app.
    var hosted = window.orca || window.wx;
    if (hosted && !/[?&]mock\b/.test(location.search)) { connect(); return; }
    var script = document.createElement('script');
    script.src = MOCK;
    script.onload = function () { Fleet.mocked = true; connect(); };
    script.onerror = onSilence;
    document.head.appendChild(script);
  }

  Fleet.bridge = { on: on, post: post, start: start, retry: sayReady };
})(window.Fleet);
