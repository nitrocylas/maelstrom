// A pretend fleet for working on the page in a normal browser: two K2s, a Creator 5 Pro and a P1S.
// js/bridge.js loads this only without the app, or with ?mock in the address.
//   ?mock&theme=light   light theme        ?mock&empty     no printers yet
//   ?mock&states        the awkward states ?mock&silent    the app never answers
//   ?mock&spaghetti     K2 Left looks like it is failing, &spaghetti=paused when it was paused for him
//   ?mock&fast          slicing and uploads finish quickly
//   ?mock&model=<url>   K2 Left has a 3D shape, a model.js as PlateModel.cpp writes it
//   ?mock&plate         the Creator is done and takes no job until its plate is confirmed clear
//   ?mock&swapped       other filament is loaded than when the jobs were queued
(function () {
  'use strict';

  var options = new URLSearchParams(location.search);
  var TICK_MS = 2000;
  var STEP_MS = options.has('fast') ? 60 : 350;
  var FRAME_MS = 250;
  var KEPT_MESSAGES = 50;
  var handlers = [];
  var cameras = {}; // id -> stop function
  var jobs = {};

  document.documentElement.setAttribute('data-orca-theme', options.get('theme') || 'dark');

  function slot(unit, index, label, material, color, extra) {
    return Object.assign({
      unit: unit, index: index, label: label, loaded: !!material, external: false,
      material: material || '', name: '', color: color || '', remaining_percent: -1
    }, extra);
  }
  var SPOOLS = {
    creality: { colors: [], types: [['00001', 'Generic PLA', 'PLA'], ['00002', 'Generic PLA-Silk', 'PLA'], ['00003', 'Generic PETG', 'PETG'],
      ['00005', 'Generic TPU', 'TPU'], ['01001', 'Hyper PLA', 'PLA']].map(spoolType) },
    bambu: { colors: [], types: [['GFL99', 'Generic PLA', 'PLA'], ['GFG99', 'Generic PETG', 'PETG'], ['GFA01', 'Bambu PLA Matte', 'PLA']].map(spoolType) },
    flashforge: { colors: ['#FFFFFF', '#FFF245', '#21CC3D', '#2E54DD', '#FA6173', '#F82D29', '#8C8C89', '#1B1B1B'],
      types: [['', 'PLA', 'PLA'], ['', 'SILK', 'SILK'], ['', 'PETG', 'PETG']].map(spoolType) }
  };
  function spoolType(t) { return { id: t[0], name: t[1], material: t[2] }; }
  function temp(current, target) { return { current: current, target: target || 0 }; }
  function record(id, name, kind, host, serial, preset, hasCode) {
    return { id: id, name: name, kind: kind, host: host, serial: serial, host_type: '', printer_preset: preset, process_preset: '', has_code: hasCode };
  }

  var printers = [
    {
      record: record('p1', 'K2 Left', 'creality', '192.168.1.21', 'FC:EE:28:00:00:21', 'Creality K2 Plus 0.4 nozzle', false),
      camera: { kind: 'webrtc', url: '' },
      status: {
        state: 'printing', message: '', job_name: 'Controller stand, left half.gcode', progress: 0.623, layer: 187, total_layers: 296,
        seconds_left: 4980, nozzles: [temp(221, 220)], bed: temp(60, 60), chamber: temp(34), error_code: '',
        slots: [slot(1, 0, '1A', 'PLA', '#161616', { name: 'Hyper PLA', remaining_percent: 71 }), slot(1, 1, '1B', 'PLA', '#F2F2EE', { name: 'Hyper PLA' }),
          slot(1, 2, '1C', 'PLA', '#D3252C', { name: 'CR-PLA' }), slot(1, 3, '1D', 'PETG', '#2358B8')]
      }
    },
    {
      record: record('p2', 'K2 Right', 'creality', '192.168.1.22', 'FC:EE:28:00:00:22', 'Creality K2 Plus 0.4 nozzle', false),
      camera: { kind: 'webrtc', url: '' },
      status: {
        state: 'idle', message: '', job_name: '', progress: 0, layer: 0, total_layers: 0,
        seconds_left: -1, nozzles: [temp(27)], bed: temp(26), chamber: temp(27), error_code: '',
        slots: [slot(1, 0, '1A', 'PLA', '#111315'), slot(1, 1, '1B', 'PLA', '#E9572B'), slot(1, 2, '1C', 'PLA', '#FFFFFF'), slot(1, 3, '1D'),
          slot(2, 0, '2A', 'PLA', '#6D3FA8'), slot(2, 1, '2B', 'ABS', '#3A3F45'), slot(2, 2, '2C', 'PLA', '#59B7D9'), slot(2, 3, '2D')]
      }
    },
    {
      record: record('p3', 'Creator 5 Pro', 'flashforge', '192.168.1.40', 'SNMOCK0040', 'Flashforge Creator 5 Pro 0.4 nozzle', true),
      camera: options.get('mjpeg') ? { kind: 'mjpeg', url: options.get('mjpeg') } : { kind: 'frames', url: '' },
      status: {
        state: 'paused', message: 'Paused at the printer.', job_name: 'Card holder pop-up.gcode.3mf', progress: 0.318, layer: 64, total_layers: 210,
        seconds_left: 9120, nozzles: [temp(218, 220), temp(31), temp(150, 150), temp(30)], bed: temp(55, 55), chamber: temp(38, 40), error_code: 'E0118',
        slots: [slot(0, 1, 'Slot 1', 'PLA', '#1A1A1C'), slot(0, 2, 'Slot 2', 'PLA', '#F7F4EA'), slot(0, 3, 'Slot 3', 'PLA-CF', '#33383B'), slot(0, 4, 'Slot 4', 'PLA')]
      }
    },
    {
      record: record('p4', 'P1S', 'bambu', '192.168.1.50', '01P00MOCK0050', 'Bambu Lab P1S 0.4 nozzle', true),
      camera: { kind: 'frames', url: '' },
      status: {
        state: 'finished', message: '', job_name: 'Spool clip x12.gcode.3mf', progress: 1, layer: 88, total_layers: 88,
        seconds_left: 0, nozzles: [temp(64)], bed: temp(41), chamber: null, error_code: '',
        slots: [slot(0, 0, 'A1', 'PLA', '#0B0B0B', { name: 'PLA Basic', remaining_percent: 34 }), slot(0, 1, 'A2', 'PLA', '#EDE9DE', { name: 'PLA Matte', remaining_percent: 88 }),
          slot(0, 2, 'A3', 'PLA', '#8C2F6B', { name: 'PLA Basic', remaining_percent: 9 }), slot(0, 3, 'A4'), slot(255, 0, 'Ext', 'PETG', '#8FA3A8', { external: true })]
      }
    }
  ];

  var awkward = [
    { state: 'error', message: 'The nozzle is blocked. Clear it, then start the print again.', error_code: 'E0163', progress: 0.41, seconds_left: -1,
      job_name: '<img src=x onerror=alert(1)> a very long file name that goes on and on.gcode' },
    { state: 'offline' },
    { state: 'needs_auth', message: 'LAN-only mode is off. Turn it on in the printer’s network settings.', error_code: '' },
    { state: 'preparing', job_name: 'Dragon vase.gcode.3mf', progress: 0, seconds_left: 21000, nozzles: [temp(143, 220)], bed: temp(48, 60) }
  ];
  function setting(key, value, min, max, index, steps) {
    return { key: key, index: index || 0, value: value, min: min, max: max, steps: steps || [] };
  }
  function fans(part, side, chamber) {
    return [setting('part_fan', part, 0, 100), setting('side_fan', side, 0, 100), setting('chamber_fan', chamber, 0, 100)];
  }
  var SETTINGS = {
    p1: [setting('nozzle', 220, 0, 300), setting('bed', 60, 0, 100), setting('chamber', 0, 0, 60), setting('speed', 100, 10, 300),
      setting('flow', 100, 50, 150)].concat(fans(80, 30, 0)),
    p2: [setting('nozzle', 0, 0, 300), setting('bed', 0, 0, 100), setting('chamber', 0, 0, 60)].concat(fans(0, 0, 0)),
    p3: [220, 0, 150, 0].map(function (t, i) { return setting('nozzle', t, 0, 320, i); }).concat([setting('bed', 55, 0, 120), setting('chamber', 40, 0, 65),
      setting('speed', 100, 10, 200), setting('height_offset', 0.02, -0.5, 0.5), setting('part_fan', 100, 0, 100), setting('chamber_fan', 0, 0, 100)]),
    p4: [setting('nozzle', 0, 0, 300), setting('bed', 0, 0, 100), setting('speed', 100, 50, 166, 0, [50, 100, 124, 166])].concat(fans(0, 0, 0))
  };
  printers.forEach(function (p) { p.status.settings = SETTINGS[p.record.id]; });
  var LIGHTS = { p1: true, p2: false, p3: null, p4: false }; // null = no light we can switch
  printers.forEach(function (p) { p.status.light = LIGHTS[p.record.id]; p.status.slots_known = true; });
  printers.forEach(function (p) { p.status.slots.forEach(function (s) { s.editable = s.loaded; }); });
  if (options.has('states')) printers.forEach(function (p, i) { Object.assign(p.status, awkward[i]); });
  if (options.has('plate')) Object.assign(printers[2].status, { state: 'finished', plate_waiting: true, progress: 1, seconds_left: -1, error_code: '',
    message: 'The last print is still on the plate. Take it off and confirm that the plate is clear.' });
  var ANSWER = JSON.stringify(printers[1].status); // what a new printer says once it is reached
  if (options.has('empty')) printers = [];

  // Job ids by printer. The first one's file was deleted by hand in ?mock&states.
  var queues = {
    p1: [{ id: 'q1', title: 'Controller_stand_plate2', seconds: 11520, grams: 148, problem: '' }],
    p4: [{ id: 'q2', title: 'cover_back', seconds: 7500, grams: 61.4, problem: '' },
      { id: 'q3', title: 'cover_front', seconds: 8220, grams: 70.1, problem: '' },
      { id: 'q4', title: 'Card_holder_plate3', seconds: 14100, grams: 122, problem: '' }]
  };
  if (options.has('states')) queues.p1[0].problem = 'Its sliced file is gone. Remove it and slice it again.';
  var MAX_QUEUED = 10;

  var project = {
    name: 'Sea dragon', plates: 2,
    filaments: [
      { index: 0, material: 'PLA', color: '#121212', grams: 0 },
      { index: 1, material: 'PLA', color: '#7A2E6F', grams: 0 },
      { index: 2, material: 'PLA', color: '#F5F5F0', grams: 0 }
    ]
  };
  var USED_GRAMS = [61.4, 92.8, 4.2];
  var PLATE_FILAMENTS = { 1: 3, 2: 1 }; // how many of them each plate uses
  var FULL_SPOOL_GRAMS = 1000;
  var RUN_OUT_MARGIN = 1.1;
  // What the slicer found out per printer. The Creator changes tools, so it wastes next to nothing.
  var SLICED = {
    p1: { seconds: 13260, waste_grams: 6.2, filament_changes: 84 }, p2: { seconds: 12900, waste_grams: 6.2, filament_changes: 84 },
    p3: { seconds: 15480, waste_grams: 2.1, filament_changes: 84 }, p4: { seconds: 14700, waste_grams: 41.5, filament_changes: 84 }
  };
  var notify = true;
  var presets = [
    { name: 'Creality K2 Plus 0.4 nozzle', vendor: 'Creality' }, { name: 'Creality K2 Plus 0.6 nozzle', vendor: 'Creality' },
    { name: 'Flashforge Creator 5 Pro 0.4 nozzle', vendor: 'Flashforge' }, { name: 'Bambu Lab P1S 0.4 nozzle', vendor: 'BBL' }
  ];
  var neighbours = [
    { kind: 'creality', name: 'K2 Left', model: 'K2 Plus', host: '192.168.1.21', serial: 'FC:EE:28:00:00:21', needs_code: false },
    { kind: 'flashforge', name: 'Workshop C5P', model: 'Creator 5 Pro', host: '192.168.1.44', serial: 'SNMOCK0044', needs_code: true },
    { kind: 'bambu', name: '3DP-01P-044', model: 'P1S', host: '192.168.1.51', serial: '01P00MOCK0051', needs_code: true }
  ];

  if (options.has('model')) {
    // The bed as the app sends it, one line from corner to corner each.
    var edge = [[0.17, 0.62, 0.62, 0.93], [0.62, 0.93, 0.83, 0.45], [0.83, 0.45, 0.43, 0.27], [0.43, 0.27, 0.17, 0.62]];
    printers[0].bed = { fine: [], strong: [], edge: edge };
    printers[0].picture = { now: '', full: '', model: options.get('model'), bed: printers[0].bed };
  }

  function emit(message) {
    var copy = JSON.parse(JSON.stringify(message)); // the real bridge copies too, so shared objects can't hide a bug
    setTimeout(function () { handlers.forEach(function (fn) { fn(copy); }); }, 0);
  }
  function find(id) { return printers.filter(function (p) { return p.record.id === id; })[0]; }
  function sendStatus(p) { emit({ type: 'status', id: p.record.id, status: p.status, camera: p.camera, watch: p.watch, picture: p.picture, bed: p.bed }); }

  printers.forEach(function (p) {
    p.watch = { possible: p.camera.kind !== 'none', enabled: true, sensitivity: 'normal', pause: false,
      state: p.status.state === 'printing' ? 'watching' : 'waiting', alert: null, photos: p.status.state === 'printing' ? 5 : 0 };
  });
  if (options.has('spaghetti') && printers[0]) {
    var paused = options.get('spaghetti') === 'paused';
    printers[0].watch.alert = { key: 1, level: paused ? 'failing' : 'suspicious', paused: paused };
    if (paused) printers[0].status.state = 'paused';
  }

  // Our cover with a tangle beside it.
  function tangle() {
    var view = stage('p1'), c = view.canvas.getContext('2d');
    view.draw();
    c.strokeStyle = '#e8b0a4'; c.lineWidth = 2; c.beginPath(); c.moveTo(420, 240);
    for (var i = 0; i < 90; i++) c.lineTo(455 + 42 * Math.sin(i * 1.9) * Math.cos(i * 0.31), 218 + 30 * Math.cos(i * 2.3));
    c.stroke();
    return view.canvas.toDataURL('image/jpeg', 0.8).split(',')[1];
  }
  function queueOf(id) { return queues[id] || (queues[id] = []); }
  function sendQueue(id) { emit({ type: 'queue', printer: id, jobs: queueOf(id) }); }
  function sendState() {
    printers.forEach(function (p) { p.queue = queueOf(p.record.id); });
    emit({ type: 'state', printers: printers, presets: presets, host_types: ['octoprint', 'prusalink', 'duet', 'repetier'], project: project, notify: notify, spools: SPOOLS });
  }

  // A picture that visibly moves, so a frozen stream is easy to spot.
  function stage(id) {
    var canvas = document.createElement('canvas');
    canvas.width = 640;
    canvas.height = 360;
    var c = canvas.getContext('2d'), n = 0;
    return { canvas: canvas, draw: function () {
      n++;
      c.fillStyle = '#394a50'; c.fillRect(0, 0, 640, 360);
      c.fillStyle = '#222c30'; c.fillRect(90, 250, 460, 60);
      c.fillStyle = '#b9472f'; c.fillRect(250, 150, 140, 100);
      c.fillStyle = '#c9d2d4'; c.fillRect(230 + 150 * Math.abs(Math.sin(n / 8)), 70, 44, 78);
      c.fillStyle = '#fff'; c.font = '20px sans-serif'; c.fillText(find(id).record.name + ' (mock) ' + n, 16, 32);
    } };
  }

  function openCamera(id) {
    var camera = find(id).camera;
    emit({ type: 'camera.ready', id: id, kind: camera.kind, url: camera.url });
    if (camera.kind !== 'frames') return;
    var picture = stage(id);
    var timer = setInterval(function () {
      picture.draw();
      emit({ type: 'camera.frame', id: id, jpeg: picture.canvas.toDataURL('image/jpeg', 0.7).split(',')[1] });
    }, FRAME_MS);
    cameras[id] = function () { clearInterval(timer); };
  }

  // Stands in for the printer's end of the call.
  function answerCall(id, sdp) {
    var picture = stage(id), peer = new RTCPeerConnection();
    picture.draw();
    var timer = setInterval(picture.draw, 60);
    picture.canvas.captureStream(15).getTracks().forEach(function (track) { peer.addTrack(track); });
    cameras[id] = function () { clearInterval(timer); peer.close(); };
    peer.onicecandidate = function (e) {
      if (!e.candidate) emit({ type: 'camera.answer', id: id, sdp: peer.localDescription.sdp, error: '' });
    };
    peer.setRemoteDescription({ type: 'offer', sdp: sdp })
      .then(function () { return peer.createAnswer(); })
      .then(function (answer) { return peer.setLocalDescription(answer); })
      .catch(function (e) { emit({ type: 'camera.answer', id: id, sdp: '', error: String(e) }); });
  }

  // A new printer: "silent" never answers, "refuse" turns its code down, any other name connects.
  function answerLater(id) {
    setTimeout(function () {
      var p = find(id);
      if (!p || p.record.name === 'silent') return;
      p.status = p.record.name === 'refuse' ? { state: 'needs_auth', seconds_left: -1, nozzles: [], slots: [] }
        : Object.assign(JSON.parse(ANSWER), { state: 'idle' });
      sendStatus(p);
    }, 1200);
  }

  function closeCamera(id) {
    if (cameras[id]) cameras[id]();
    delete cameras[id];
  }

  function job(id, fields) {
    jobs[id] = Object.assign(jobs[id] || { type: 'job', printer: id, error: '', start: false, seconds: 0, grams: 0, assignments: [], unmatched: [], uncertain: false,
      waste_grams: -1, filament_changes: -1, low: [], title: project ? project.name.replace(/ /g, '_') : '', queued: '' }, fields);
    emit(jobs[id]);
  }

  function run(id, stageName, done) {
    var progress = 0, mine = jobs[id];
    (function tick() {
      if (jobs[id] !== mine) return;
      job(id, { stage: stageName, progress: Math.min(1, progress) });
      if (progress >= 1) {
        setTimeout(function () { if (jobs[id] === mine) done(); }, STEP_MS);
        return;
      }
      progress += 0.05 + Math.random() * 0.08;
      setTimeout(tick, STEP_MS);
    })();
  }

  function match(id, plate) {
    var taken = [], result = { assignments: [], unmatched: [], uncertain: false };
    project.filaments.slice(0, PLATE_FILAMENTS[plate]).forEach(function (f, i) {
      var filament = Object.assign({}, f, { grams: USED_GRAMS[i] });
      var best = (find(id).status.slots || []).filter(function (s) { return s.material === 'PLA' && s.color && taken.indexOf(s) < 0; })
        .map(function (s) { return { slot: s, distance: window.Fleet.format.colorDistance(s.color, f.color) }; })
        .sort(function (a, b) { return a.distance - b.distance; })[0];
      if (!best) { result.unmatched.push(filament); return; }
      if (best.distance > 20) result.uncertain = true;
      taken.push(best.slot);
      result.assignments.push({ filament: filament, slot: best.slot });
    });
    return result;
  }

  function lowSpools(assignments) {
    return assignments.map(function (a) {
      var needed = assignments.filter(function (b) { return b.slot.unit === a.slot.unit && b.slot.index === a.slot.index; })
        .reduce(function (sum, b) { return sum + b.filament.grams; }, 0);
      return { filament: a.filament.index, left: a.slot.remaining_percent / 100 * FULL_SPOOL_GRAMS, needed: needed };
    }).filter(function (low) { return low.left >= 0 && low.left < low.needed * RUN_OUT_MARGIN; });
  }

  function prepare(id, plate) {
    delete jobs[id];
    job(id, { stage: 'waiting', progress: 0, plate: plate });
    run(id, 'slicing', function () {
      var found = match(id, plate);
      var grams = USED_GRAMS.slice(0, PLATE_FILAMENTS[plate]).reduce(function (sum, g) { return sum + g; }, 0);
      job(id, Object.assign({ stage: 'review', progress: 1, grams: grams, low: lowSpools(found.assignments) }, SLICED[id], found));
    });
  }

  function send(id, start) {
    jobs[id].start = start;
    if (find(id).status.plate_waiting) {
      job(id, { stage: 'failed', error: find(id).status.message });
      return;
    }
    run(id, 'uploading', function () {
      if (options.has('states')) {
        job(id, { stage: 'failed', error: 'The printer took the file but never started. Turn on Developer Mode.' });
        return;
      }
      if (start) job(id, { stage: 'starting' });
      setTimeout(function () {
        if (!jobs[id]) return;
        var queued = jobs[id].queued;
        job(id, { stage: 'done' });
        delete jobs[id];
        if (queued) takeOut(id, queued);
        if (!start) return;
        Object.assign(find(id).status, { state: 'preparing', progress: 0, seconds_left: -1 });
        sendStatus(find(id));
      }, 800);
    });
  }

  function takeOut(id, queued) {
    queues[id] = queueOf(id).filter(function (q) { return q.id !== queued; });
    sendQueue(id);
  }

  function startQueued(id, queued) {
    var next = queueOf(id)[0];
    var name = find(id).record.name + ': ';
    if (!next || next.id !== queued) {
      sendQueue(id);
      emit({ type: 'error', message: name + 'Its queue changed, so nothing was started. Check which job is next.' });
      return;
    }
    delete jobs[id];
    job(id, Object.assign({ stage: 'review', progress: 1, plate: 1, title: next.title, queued: next.id, seconds: next.seconds, grams: next.grams }, match(id, 1)));
    if (!options.has('swapped')) { send(id, true); return; }
    emit({ type: 'error', message: name + 'Other filament is loaded than when you queued this job. Check the colours, then start it.' });
  }

  function verdict(id, plate) {
    if (id === 'p3' && plate === 2) return { printer: id, verdict: 'too_big', missing: [] };
    var found = match(id, plate);
    return { printer: id, verdict: found.unmatched.length ? 'missing' : found.uncertain ? 'close' : 'ready', missing: found.unmatched };
  }

  var phone = { on: false, busy: false, address: '', error: '', code: '', phones: [{ id: 'p1', name: 'NX789J', paired: 1797000000 }] };

  var receive = {
    'ready': function () {
      emit({ type: 'visible', value: true });
      sendState();
    },
    'printer.add': function (m) {
      var added = Object.assign({}, m.printer, { id: 'p' + Date.now(), has_code: !!m.printer.access_code });
      delete added.access_code;
      printers.push({ record: added, camera: { kind: 'none', url: '' }, status: { state: 'offline', seconds_left: -1, nozzles: [], slots: [] } });
      setTimeout(sendState, 400);
      answerLater(added.id);
    },
    'printer.update': function (m) {
      if (m.printer.name === 'fail') { emit({ type: 'error', message: 'Could not write fleet.json. The disk is full.' }); return; }
      var saved = find(m.printer.id).record;
      Object.assign(saved, m.printer, { has_code: (saved.has_code && !m.printer.clear_code) || !!m.printer.access_code });
      delete saved.access_code;
      delete saved.clear_code;
      setTimeout(sendState, 400);
      if (find(m.printer.id).status.state === 'needs_auth') { find(m.printer.id).status.state = 'offline'; answerLater(m.printer.id); }
    },
    'printer.remove': function (m) {
      printers = printers.filter(function (p) { return p.record.id !== m.id; });
      sendState();
    },
    'printer.control': function (m) {
      var p = find(m.id);
      if (jobs[m.id] && (jobs[m.id].stage === 'uploading' || jobs[m.id].stage === 'starting')) {
        emit({ type: 'error', message: 'A file is being sent to this printer. Cancel the sending first, or use the printer’s screen.' });
        return;
      }
      setTimeout(function () {
        p.status.state = { pause: 'paused', resume: 'printing', cancel: 'idle' }[m.action];
        sendStatus(p);
      }, 1200);
    },
    'printer.spool': function (m) {
      setTimeout(function () {
        var p = find(m.id), refused = m.spool.indexOf('TPU') >= 0;
        emit({ type: 'spool', id: m.id, unit: m.unit, index: m.index, error: refused ? 'The printer hasn’t taken the new filament. Check the slot on its screen before trying again.' : '' });
        if (refused) return;
        var type = SPOOLS[p.record.kind].types.filter(function (t) { return t.name === m.spool; })[0];
        Object.assign(p.status.slots.filter(function (s) { return s.unit === m.unit && s.index === m.index; })[0],
          { loaded: true, material: type.material, name: type.name, filament_id: type.id, color: m.color });
        sendStatus(p);
      }, 900);
    },
    'printer.light': function (m) {
      setTimeout(function () { find(m.id).status.light = m.value; sendStatus(find(m.id)); }, 600);
    },
    'printer.plate_clear': function (m) {
      setTimeout(function () { Object.assign(find(m.id).status, { state: 'idle', message: '', plate_waiting: false }); sendStatus(find(m.id)); }, 600);
    },
    'printer.adjust': function (m) {
      setTimeout(function () {
        var p = find(m.id);
        var tooCold = m.key === 'nozzle' && p.status.state === 'printing' && m.value < 160;
        emit({ type: 'adjusted', id: m.id, key: m.key, index: m.index,
          error: tooCold ? 'That is too cold to print with. Pause the print first if you want the nozzle to cool down.' : '' });
        if (tooCold) return;
        p.status.settings.filter(function (s) { return s.key === m.key && s.index === m.index; })[0].value = m.value;
        if (m.key === 'nozzle') p.status.nozzles[m.index].target = m.value;
        if (m.key === 'bed') p.status.bed.target = m.value;
        sendStatus(p);
      }, 900);
    },
    'watch.set': function (m) {
      Object.assign(find(m.id).watch, { enabled: m.enabled, sensitivity: m.sensitivity, pause: m.pause });
      sendStatus(find(m.id));
    },
    'mock.visible': function (m) { emit({ type: 'visible', value: m.value }); }, // only the checks send this one
    'watch.ignore': function (m) { find(m.id).watch.alert = null; sendStatus(find(m.id)); },
    'watch.album': function (m) {
      emit({ type: 'watch.album', id: m.id, job: find(m.id).status.job_name, marked: -1, taken: [0, 1, 2, 3, 4].map(function (i) { return 1797140000 + i * 60; }) });
    },
    'watch.photo': function (m) { emit({ type: 'watch.photo', id: m.id, taken: m.taken, jpeg: tangle() }); },
    'watch.mark': function (m) { emit({ type: 'watch.marked', id: m.id, marked: m.first, error: '' }); },
    'watch.picture': function (m) {
      emit({ type: 'watch.picture', id: m.id, key: 1, jpeg: tangle(), strands: [[0.63, 0.5, 0.8, 0.72]] });
    },
    'notify.set': function (m) { notify = m.value; },
    'discover': function () {
      neighbours.forEach(function (p, i) { setTimeout(function () { emit({ type: 'discover.found', printer: p }); }, 300 * (i + 1)); });
      setTimeout(function () { emit({ type: 'discover.done', error: '' }); }, 1400);
    },
    'camera.open': function (m) { closeCamera(m.id); openCamera(m.id); },
    'camera.offer': function (m) { answerCall(m.id, m.sdp); },
    'camera.close': function (m) { closeCamera(m.id); },
    'phone.get': function () { emit(Object.assign({ type: 'phone' }, phone)); },
    'phone.set': function (m) { phone.on = m.value; phone.address = m.value ? 'pc.tail1234.ts.net:13640' : ''; receive['phone.get'](); },
    'phone.code': function (m) { phone.code = m.value ? '482913' : ''; receive['phone.get'](); },
    'phone.forget': function (m) { phone.phones = phone.phones.filter(function (p) { return p.id !== m.phone; }); receive['phone.get'](); },
    'job.check': function (m) {
      var reachable = printers.filter(function (p) { return p.status.state !== 'offline' && p.status.state !== 'needs_auth'; });
      emit({
        type: 'check', plate: m.plate, filaments: project ? PLATE_FILAMENTS[m.plate] : 0,
        printers: project ? reachable.map(function (p) { return verdict(p.record.id, m.plate); }) : []
      });
    },
    'job.prepare': function (m) {
      if (project) { m.printers.forEach(function (id) { prepare(id, m.plate); }); return; }
      m.printers.forEach(function (id) { emit({ type: 'job', printer: id, stage: 'failed', error: 'There is nothing on the plate to print.' }); });
    },
    'job.assign': function (m) {
      var j = jobs[m.printer];
      var chosen = find(m.printer).status.slots.filter(function (s) { return s.unit === m.unit && s.index === m.index; })[0];
      var filament = j.assignments.map(function (a) { return a.filament; }).concat(j.unmatched)
        .filter(function (f) { return f.index === m.filament; })[0];
      var assignments = j.assignments.filter(function (a) { return a.filament.index !== m.filament; }).concat({ filament: filament, slot: chosen });
      job(m.printer, {
        assignments: assignments,
        low: lowSpools(assignments),
        unmatched: j.unmatched.filter(function (f) { return f.index !== m.filament; })
      });
    },
    'job.send': function (m) {
      m.printers.forEach(function (id) { send(id, m.start); });
    },
    'queue.add': function (m) {
      m.printers.forEach(function (id) {
        if (queueOf(id).length >= MAX_QUEUED) {
          emit({ type: 'error', message: find(id).record.name + ': Its queue is full. Print or remove one of the 10 jobs first.' });
          return;
        }
        queueOf(id).push({ id: 'q' + Date.now() + id, title: jobs[id].title, seconds: jobs[id].seconds, grams: jobs[id].grams, problem: '' });
        job(id, { stage: 'queued' });
        delete jobs[id];
        sendQueue(id);
      });
    },
    'queue.start': function (m) { startQueued(m.printer, m.job); },
    'queue.move': function (m) {
      var queue = queueOf(m.printer);
      var from = queue.map(function (q) { return q.id; }).indexOf(m.job);
      queue.splice(m.to, 0, queue.splice(from, 1)[0]);
      sendQueue(m.printer);
    },
    'queue.remove': function (m) { takeOut(m.printer, m.job); },
    'job.cancel': function (m) {
      job(m.printer, { stage: 'cancelled' });
      delete jobs[m.printer];
    }
  };

  var sent = window.__fleetSent = []; // the last few messages, for checking the page by hand
  window.__fleetEmit = emit;
  window.orca = {
    postMessage: function (message) {
      sent.push(message);
      if (sent.length > KEPT_MESSAGES) sent.shift();
      if (!options.has('silent') && receive[message.type]) receive[message.type](JSON.parse(JSON.stringify(message)));
    },
    onMessage: function (fn) { handlers.push(fn); }
  };

  setInterval(function () {
    printers.forEach(function (p) {
      var s = p.status;
      if (s.state === 'printing') {
        s.seconds_left = Math.max(0, s.seconds_left - TICK_MS / 1000);
        s.progress = Math.min(1, s.progress + 0.0002);
        s.nozzles[0].current = 219 + Math.round(Math.random() * 3);
      }
      sendStatus(p);
    });
  }, TICK_MS);
})();
