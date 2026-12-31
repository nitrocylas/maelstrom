// The only file that talks to Maelstrom on the PC.
(function (Fleet) {
  'use strict';

  var KEY_NAME = 'maelstrom-key';
  var ANSWER_LIMIT_MS = 40000; // Maelstrom gives up on itself after 25 s and says so
  var AWAY = 'Can’t reach the PC. Check that it is on, Maelstrom is open and Tailscale is connected on both.';

  // In the Android app the key lives in the app, which needs it for notifications too.
  var app = window.MaelstromApp;
  var onLost = function () {};

  function key() { return app ? app.key() : localStorage.getItem(KEY_NAME) || ''; }

  function setKey(value) {
    if (app) app.setKey(value);
    else if (value) localStorage.setItem(KEY_NAME, value);
    else localStorage.removeItem(KEY_NAME);
  }

  function call(path, options) {
    var stop = new AbortController();
    var timer = setTimeout(function () { stop.abort(); }, ANSWER_LIMIT_MS);
    options = Object.assign({ signal: stop.signal, cache: 'no-store' }, options);
    options.headers = Object.assign({ Authorization: 'Bearer ' + key() }, options.headers);
    return fetch(path, options).catch(function () {
      var away = new Error(AWAY);
      away.away = true;
      throw away;
    }).then(function (answer) {
      if (answer.status === 401) {
        setKey('');
        onLost();
        throw new Error('This phone isn’t paired any more.');
      }
      return answer;
    }).finally(function () { clearTimeout(timer); });
  }

  function read(answer) {
    if (!answer.ok && answer.status !== 403) throw new Error('Maelstrom couldn’t do that (' + answer.status + ').');
    return answer.json().then(function (message) {
      if (message.error) throw new Error(message.error);
      return message;
    });
  }

  function post(path, message) {
    return call(path, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(message) }).then(read);
  }

  function query(path, fields) {
    return path + '?' + Object.keys(fields).map(function (name) { return name + '=' + encodeURIComponent(fields[name]); }).join('&');
  }

  // An <img> can't send the key along, so pictures are fetched. Whoever gets one lets go of it with URL.revokeObjectURL().
  function picture(path, fields) {
    return call(query(path, fields)).then(function (answer) {
      if (!answer.ok) return answer.text().then(function (why) { throw new Error(why || 'No picture'); });
      return answer.blob();
    }).then(function (bytes) { return URL.createObjectURL(bytes); });
  }

  Fleet.api = {
    isPaired: function () { return key() !== ''; },
    whenLost: function (fn) { onLost = fn; },
    pair: function (code) {
      var name = (app && app.phoneName()) || 'Browser';
      return post('/api/pair', { code: code, name: name }).then(function (answer) { setKey(answer.key); });
    },
    state: function () { return call('/api/state').then(read); },
    spools: function () { return call('/api/spools').then(read); },
    files: function (fields) { return call(query('/api/files', fields)).then(read); },
    tell: function (type, fields) { return post('/api/do', Object.assign({ type: type }, fields)); },
    picture: picture
  };
})(window.Fleet);
