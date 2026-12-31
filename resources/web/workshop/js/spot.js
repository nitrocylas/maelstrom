// Where a spool is and how full. Also without a page, for node.
(function (root) {
  'use strict';

  function name(row, column) { return String.fromCharCode(65 + row) + (column + 1); }

  function all(rows, columns) {
    var found = [];
    for (var r = 0; r < rows; r++) for (var c = 0; c < columns; c++) found.push(name(r, c));
    return found;
  }

  // The first spot nobody has, behind `after` when there is one. '' when the shelf is full.
  function free(state, after) {
    var order = all(state.rows, state.columns);
    var open = order.filter(function (spot) { return !state.spools.some(function (s) { return s.spot === spot; }); });
    return open.filter(function (spot) { return order.indexOf(spot) > order.indexOf(after); })[0] || open[0] || '';
  }

  function where(state, spool) {
    var printer = state.printers.filter(function (p) { return p.id === spool.printer; })[0];
    if (!printer) return spool.spot || 'No spot yet';
    var slot = printer.slots.filter(function (s) { return s.unit === spool.unit && s.index === spool.index; })[0];
    return printer.name + (slot ? ', ' + slot.label : '');
  }

  function fullness(spool) { return Math.min(1, Math.max(0, spool.left_grams / spool.full_grams)); }

  // Loaded slots that none of his listed spools is in.
  function unknownSlots(state) {
    var found = [];
    state.printers.forEach(function (printer) {
      printer.slots.forEach(function (slot) {
        var known = state.spools.some(function (s) { return s.printer === printer.id && s.unit === slot.unit && s.index === slot.index; });
        if (slot.loaded && !known) found.push({ printer: printer, slot: slot });
      });
    });
    return found;
  }

  // What a scale shows, without the reel. null when that can't be right.
  function weighed(scale, reel) {
    var left = scale - reel;
    return isFinite(left) && scale > 0 && reel >= 0 && left >= 0 ? Math.round(left) : null;
  }

  root.spot = { name: name, all: all, free: free, where: where, fullness: fullness, unknownSlots: unknownSlots, weighed: weighed };
})(typeof module === 'object' ? module.exports : (window.Workshop = window.Workshop || {}));
