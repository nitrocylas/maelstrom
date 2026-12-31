// What a print costs. No page in here, so node can test it.
(function (root) {
  'use strict';

  // filament: [{grams, perKg}], hours: print time, costs: the numbers he entered.
  function add(filament, hours, costs) {
    var sums = {
      filament: filament.reduce(function (sum, f) { return sum + f.grams / 1000 * f.perKg; }, 0),
      power: hours * costs.watts / 1000 * costs.power_per_kwh,
      packing: costs.packing
    };
    sums.total = sums.filament + sums.power + sums.packing;
    return sums;
  }

  // What is left of a sale.
  function profit(price, total, feePercent) { return price * (1 - feePercent / 100) - total; }

  // What he has to ask so that nothing is lost.
  function breakEven(total, feePercent) { return feePercent < 100 ? total / (1 - feePercent / 100) : Infinity; }

  // His own spool of that colour knows best what it cost. Spools without a price don't count.
  function perKg(spool, otherwise) {
    return spool && spool.price > 0 && spool.full_grams > 0 ? spool.price / spool.full_grams * 1000 : otherwise;
  }

  function dollars(value) { return (value < 0 ? '-$' : '$') + Math.abs(value).toFixed(2); }

  root.money = { add: add, profit: profit, breakEven: breakEven, perKg: perKg, dollars: dollars };
})(typeof module === 'object' ? module.exports : (window.Workshop = window.Workshop || {}));
