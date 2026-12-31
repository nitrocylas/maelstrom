// A pretend workshop for a normal browser. bridge.js loads it only without the app, or with ?mock in the address.
//   ?mock&empty  nothing yet    ?mock&single  a printer with one nozzle    ?mock&theme=light
(function () {
  'use strict';

  var options = new URLSearchParams(location.search), handlers = [], empty = options.has('empty');
  document.documentElement.setAttribute('data-orca-theme', options.get('theme') || 'dark');

  function spool(id, spot, color, name, left, extra) {
    return Object.assign({ id: id, brand: 'Bambu', material: 'PLA', name: name, color: color, full_grams: 1000, left_grams: left, reel_grams: 250, price: 20,
      opened: left < 1000, spot: spot, printer: '', unit: -1, index: -1 }, extra);
  }
  function slot(unit, index, label, color, material) {
    return { unit: unit, index: index, label: label, loaded: !!color, external: false, material: material || 'PLA', name: '', color: color || '', remaining_percent: -1 };
  }

  var spools = empty ? [] : [
    spool('s1', 'A1', '#141416', 'Black', 820), spool('s2', 'A2', '#FFFFFF', 'Jade white', 1000), spool('s3', 'A3', '#FCEE0A', 'Yellow', 430),
    spool('s4', 'A4', '#C12E1F', 'Red', 60), spool('s5', 'A6', '#00C1AE', 'Turquoise', 910, { printer: 'p1', unit: 1, index: 1 }),
    spool('s6', 'B1', '#1E57C8', 'Cobalt blue', 1000), spool('s7', 'B7', '#FF37AF', 'Hot pink', 655), spool('s8', 'B8', '#6A3CA5', '', 340, { brand: 'Creality' }),
    spool('s9', 'C2', '#161616', 'Black', 720, { material: 'PETG', printer: 'p2', unit: 0, index: 1 }), spool('s10', 'C3', '#F28BB2', 'Sakura pink', 1000),
    spool('s11', '', '#8E9089', 'Grey', 500)];
  var printers = [
    { id: 'p1', name: 'K2 1', slots: [slot(1, 0, '1A', '#FCEE0A'), slot(1, 1, '1B', '#00C1AE'), slot(1, 2, '1C'), slot(1, 3, '1D', '#000000')] },
    { id: 'p2', name: 'Creator 5 Pro', slots: [slot(0, 1, 'Slot 1', '#161616', 'PETG'), slot(0, 2, 'Slot 2', '#F7F4EA')] }];
  var state = {
    type: 'state', rows: 3, columns: 15, spools: spools, printers: empty ? [] : printers,
    runs: empty ? [] : [
      { id: 'r1', title: 'mortal_kombat_disc_side', printer: 'Creator 5 Pro', how: 'printing', when: 1797190000, seconds: 6400, grams: 331, progress: 0.32, filaments: [{ material: 'PLA', color: '#141416', grams: 250, spool: 's1' }, { material: 'PLA', color: '#FCEE0A', grams: 81, spool: 's3' }], remark: '', can_open: true, picture: '' },
      { id: 'r2', title: 'cyberpunk_cover_DISC', printer: 'K2 1', how: 'done', when: 1797150000, seconds: 31200, grams: 118, progress: 1, filaments: [{ material: 'PLA', color: '#FCEE0A', grams: 118, spool: 's3' }], remark: '', can_open: true, picture: '' },
      { id: 'r3', title: 'cyberpunk_cover_DISC', printer: 'K2 2', how: 'stopped', when: 1797100000, seconds: 9100, grams: 118, progress: 0.31, filaments: [{ material: 'PLA', color: '#FCEE0A', grams: 118, spool: '' }], remark: 'Came off the plate', can_open: false, picture: '' }],
    project: empty ? null : {
      name: 'cyberpunk_cover_DISC', file: 'C:\\covers\\cyberpunk_cover_DISC.3mf',
      plates: [{ name: 'Cover', seconds: 31200, filaments: [{ type: 'PLA', color: '#FCEE0A', grams: 90 }, { type: 'PLA', color: '#141416', grams: 28 }] },
        { name: 'Glue-ins', seconds: 0, filaments: [{ type: 'PLA', color: '#FF6A13', grams: 0 }] }],
      needs: [
        { color: '#FCEE0A', material: 'PLA', grams: 90, advice: { how: 'same', spools: [{ spool: 's3', how: 'same' }], buy: [] } },
        { color: '#B02418', material: 'PLA', grams: 75, advice: { how: 'shade', spools: [{ spool: 's4', how: 'shade' }], buy: [] } },
        { color: '#FF6A13', material: 'PLA', grams: 12, advice: { how: 'none', spools: [{ spool: 's4', how: 'none' }], buy: [{ line: 'PLA Basic', name: 'Orange', code: '10300', color: '#FF6A13' }] } }]
    },
    nozzles: empty || options.has('single') ? null : {
      preset: 'Flashforge Creator 5 Pro 0.4 nozzle', changed: false, count: 4, loaded: [slot(0, 1, '1', '#FFF245'), slot(0, 2, '2', '#1B1B1B'), slot(0, 3, '3', '#F82D29'), slot(0, 4, '4')],
      rows: [{ key: 'z_hop', label: 'Z hop', unit: 'mm', values: [0.9, 0.9, 0.4, 0.9] }, { key: 'retraction_length', label: 'Retraction', unit: 'mm', values: [0.8, 0.8, 0.8, 0.8] }]
    },
    costs: { filament_per_kg: 20, watts: 150, power_per_kwh: 0.17, packing: 3, fee_percent: 13, prices: {} }
  };

  function emit(message) { var text = JSON.stringify(message); setTimeout(function () { handlers.forEach(function (fn) { fn(JSON.parse(text)); }); }, 20); }
  function run(id) { return state.runs.filter(function (r) { return r.id === id; })[0]; }
  function row(key) { return state.nozzles.rows.filter(function (r) { return r.key === key; })[0]; }

  var receive = {
    ready: function () { emit(state); },
    'spool.put': function (m) {
      if (!(m.spool.left_grams <= m.spool.full_grams)) { emit({ type: 'error', message: 'There can’t be more on it than when it was full.' }); return; }
      var old = state.spools.filter(function (s) { return s.id === m.spool.id; })[0];
      if (old) Object.assign(old, m.spool); else state.spools.push(Object.assign(m.spool, { id: 'n' + state.spools.length }));
      emit(state);
      emit({ type: 'spool.saved' });
    },
    'spool.remove': function (m) { state.spools = state.spools.filter(function (s) { return s.id !== m.id; }); emit(state); },
    'shelf.resize': function (m) { state.rows = m.rows; state.columns = m.columns; emit(state); },
    'spool.find': function (m) { emit({ type: 'found', color: m.color, material: m.material, advice: { how: 'shade', spools: [{ spool: 's7', how: 'shade' }], buy: [] } }); },
    'run.show': function (m) {
      emit({ type: 'run', id: m.id, noted: true, other: m.id === 'r3' ? { printer: 'K2 1', when: 1797150000 } : null,
        differences: m.id === 'r3' ? [{ label: 'Bed temperature', 'this': '50', other: '60' }, { label: 'Brim', 'this': 'None', other: 'Outside' }] : [] });
    },
    'run.judge': function (m) { Object.assign(run(m.id), { how: m.bad ? 'bad' : run(m.id).how === 'bad' ? 'done' : run(m.id).how, remark: m.remark }); emit(state); },
    'cost.set': function (m) { if (m.project) state.costs.prices[m.project] = m.value; else state.costs[m.key] = m.value; emit(state); },
    'nozzle.set': function (m) { row(m.key).values[m.nozzle] = m.value; state.nozzles.changed = true; emit(state); },
    'nozzle.even': function (m) { var r = row(m.key); r.values = r.values.map(function () { return r.values[m.nozzle]; }); state.nozzles.changed = true; emit(state); },
    'nozzle.save': function () { state.nozzles.changed = false; emit(state); }
  };

  window.__sent = [];
  window.orca = {
    postMessage: function (message) {
      window.__sent.push(message);
      if (!options.has('silent') && receive[message.type]) receive[message.type](JSON.parse(JSON.stringify(message)));
    },
    onMessage: function (fn) { handlers.push(fn); }
  };
})();
