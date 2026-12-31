// Reads a printer's MJPEG stream piece by piece. An <img> can show one by itself, but when the printer drops the
// connection it keeps the last picture up without a word, and that looked like a camera that works.
(function (root) {
  'use strict';

  var MAX_FRAME = 6 * 1024 * 1024; // bytes, far above any printer's picture
  var MARK = 0xFF, START = 0xD8, END = 0xD9;

  // Pictures follow each other with some text in between. Give it the bytes as they come, `found` gets whole JPEGs.
  function Cutter(found) {
    this.found = found;
    this.kept = new Uint8Array(0);
    this.from = 0; // how far `kept` was searched for the end
  }

  Cutter.prototype.add = function (bytes) {
    var all = new Uint8Array(this.kept.length + bytes.length);
    all.set(this.kept);
    all.set(bytes, this.kept.length);
    for (;;) {
      var start = mark(all, START, 0);
      if (start < 0) { all = all.slice(-1); this.from = 0; break; } // the first half of a mark may be at the end
      var end = mark(all, END, Math.max(start + 2, this.from));
      if (end < 0) {
        if (all.length - start > MAX_FRAME) all = new Uint8Array(0);
        else if (start > 0) all = all.slice(start);
        this.from = Math.max(0, all.length - 1);
        break;
      }
      this.found(all.slice(start, end + 2));
      all = all.slice(end + 2);
      this.from = 0;
    }
    this.kept = all;
  };

  function mark(bytes, kind, from) {
    for (var at = bytes.indexOf(MARK, from); at >= 0 && at + 1 < bytes.length; at = bytes.indexOf(MARK, at + 1))
      if (bytes[at + 1] === kind) return at;
    return -1;
  }

  // `events`: frame(bytes), closed() when the printer hung up, refused() when the page may not read it at all.
  // Calling what this returns ends it, and nothing is heard of it after that.
  function read(url, events) {
    var over = false, opened = false, stop = new AbortController();
    var cutter = new Cutter(function (frame) { if (!over) events.frame(frame); });
    fetch(url, { signal: stop.signal, cache: 'no-store' }).then(function (reply) {
      opened = true;
      if (!reply.ok || !reply.body) throw new Error('no stream');
      var reader = reply.body.getReader();
      return (function next() {
        return reader.read().then(function (part) {
          if (over || part.done) return;
          cutter.add(part.value);
          return next();
        });
      })();
    }).then(function () { finish('closed'); }, function () { finish(opened ? 'closed' : 'refused'); });

    function finish(how) {
      if (over) return;
      over = true;
      events[how]();
    }
    return function () { over = true; stop.abort(); };
  }

  // Lets one picture through every `gap` ms, as base64. The Creator's camera serves a single viewer, so while the
  // page is it, the app's watch over the print gets its pictures from here.
  function Sharer(gap, send) {
    this.gap = gap;
    this.send = send;
    this.next = 0;
  }

  Sharer.prototype.offer = function (bytes, now) {
    if (now < this.next) return;
    this.next = now + this.gap;
    var text = '';
    // A whole picture is too many arguments for one call.
    for (var at = 0; at < bytes.length; at += 8192) text += String.fromCharCode.apply(null, bytes.subarray(at, at + 8192));
    this.send(btoa(text));
  };

  root.Mjpeg = { Cutter: Cutter, Sharer: Sharer, read: read };
})(typeof window === 'undefined' ? globalThis : window.Fleet);
