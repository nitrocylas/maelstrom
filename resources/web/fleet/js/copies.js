// Shares out several prints of the same thing. No page in here, so node can test it.
(function (root) {
  'use strict';

  // lanes: [{id, wait, each}] in seconds: how long the printer is busy with what it has, and one print on it.
  // The next one always goes where it would be done first. Gives back [{id, count, done}].
  function share(total, lanes) {
    var found = lanes.map(function (lane) { return { id: lane.id, count: 0, done: lane.wait }; });
    for (var left = lanes.length ? total : 0; left > 0; left--) {
      var best = 0;
      for (var i = 1; i < lanes.length; i++) if (found[i].done + lanes[i].each < found[best].done + lanes[best].each) best = i;
      found[best].count++;
      found[best].done += lanes[best].each;
    }
    return found;
  }

  root.copies = { share: share };
})(typeof module === 'object' ? module.exports : window.Fleet);
