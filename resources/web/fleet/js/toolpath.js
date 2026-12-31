// Print progress as one hexagonal toolpath, wound from the outer wall in to the nozzle,
// the same three-sided winding as the logo.
(function (Fleet) {
  'use strict';

  var svg = Fleet.dom.svg;
  var CENTER = 50;
  var OUTER_RADIUS = 46;
  var INNER_RADIUS = 13;
  var CORNER = 0.22; // how much of each side the rounded corner eats

  function point(step, steps) {
    var radius = OUTER_RADIUS - (OUTER_RADIUS - INNER_RADIUS) * step / steps;
    var angle = (step * 60 - 90) * Math.PI / 180;
    return [CENTER + radius * Math.cos(angle), CENTER + radius * Math.sin(angle)];
  }

  function between(a, b, t) {
    return (a[0] + (b[0] - a[0]) * t).toFixed(2) + ' ' + (a[1] + (b[1] - a[1]) * t).toFixed(2);
  }

  function spiral(turns) {
    var steps = turns * 6;
    var path = 'M' + between(point(0, steps), point(0, steps), 0);
    for (var i = 1; i < steps; i++) {
      var before = point(i - 1, steps), corner = point(i, steps), after = point(i + 1, steps);
      path += 'L' + between(corner, before, CORNER) + 'Q' + between(corner, corner, 0) + ' ' + between(corner, after, CORNER);
    }
    return path + 'L' + between(point(steps, steps), point(steps, steps), 0);
  }

  function create(turns) {
    var d = spiral(turns);
    var width = (OUTER_RADIUS - INNER_RADIUS) / turns * 0.56;
    var laid = svg('path', { 'class': 'toolpath-laid', d: d, pathLength: 1, 'stroke-width': width });
    var root = svg('svg', { 'class': 'toolpath', viewBox: '0 0 100 100', 'aria-hidden': 'true' });
    root.appendChild(svg('path', { 'class': 'toolpath-plan', d: d, 'stroke-width': width }));
    root.appendChild(laid);
    root.appendChild(svg('circle', { 'class': 'toolpath-nozzle', cx: CENTER, cy: CENTER, r: 6 }));

    var shown = -1;
    return {
      node: root,
      set: function (fraction) {
        // A tenth of a percent is under a pixel of path, not worth a repaint.
        var next = Math.round(Fleet.format.clamp01(fraction) * 1000) / 1000;
        if (next === shown) return;
        shown = next;
        laid.style.strokeDashoffset = String(1 - next);
        laid.style.visibility = next > 0 ? 'visible' : 'hidden'; // round caps draw a dot at 0
      }
    };
  }

  Fleet.toolpath = { create: create };
})(window.Fleet);
