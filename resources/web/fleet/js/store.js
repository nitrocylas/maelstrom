// What the app last told us. Only the latest of everything, no history.
(function (Fleet) {
  'use strict';

  var ACTIVE_STAGES = ['waiting', 'slicing', 'review', 'uploading', 'starting'];
  var FREE_STATES = ['idle', 'finished'];
  var WORKING_STATES = ['preparing', 'printing', 'paused', 'busy'];
  var REACHABLE = function (state) { return state !== 'offline' && state !== 'needs_auth'; };

  var store = {
    loaded: false,
    printers: new Map(), // id -> {record, status, camera, queue, watch}
    presets: [],
    hostTypes: [],
    project: null,
    notify: true,        // Windows notifications
    jobs: new Map()      // printer id -> the last `job` message, plus our own `sent`
  };

  function load(message) {
    store.loaded = true;
    store.printers = new Map((message.printers || []).map(function (p) {
      return [p.record.id, { record: p.record, status: p.status || {}, camera: p.camera, queue: p.queue || [], watch: p.watch }];
    }));
    store.presets = message.presets || [];
    store.hostTypes = message.host_types || [];
    store.spools = message.spools || {};
    store.project = message.project || null;
    store.notify = message.notify !== false;
    store.copies = message.copies === true; // an older app only knows single jobs
    Array.from(store.jobs.keys()).forEach(function (id) {
      if (!store.printers.has(id)) store.jobs.delete(id);
    });
  }

  function setStatus(message) {
    var printer = store.printers.get(message.id);
    if (!printer) return null;
    printer.status = message.status || {};
    if (message.camera !== undefined) printer.camera = message.camera;
    if (message.watch !== undefined) printer.watch = message.watch;
    return printer;
  }

  function setQueue(message) {
    var printer = store.printers.get(message.printer);
    if (printer) printer.queue = message.jobs || [];
  }

  function setJob(message) {
    if (!store.printers.has(message.printer)) return;
    if (message.stage === 'cancelled') { store.jobs.delete(message.printer); return; }
    var before = store.jobs.get(message.printer) || {};
    store.jobs.set(message.printer, Object.assign({}, message, {
      plate: message.plate || before.plate, // not every failure comes with it, and Try again needs it
      sent: before.sent && message.stage === 'review' // clears once the upload really begins
    }));
  }

  function jobActive(job) { return !!job && ACTIVE_STAGES.indexOf(job.stage) >= 0; }

  function plateCount() {
    var plates = store.project && store.project.plates;
    return Array.isArray(plates) ? plates.length : Number(plates) || 1;
  }

  Object.assign(store, {
    load: load, setStatus: setStatus, setQueue: setQueue, setJob: setJob, jobActive: jobActive, plateCount: plateCount,
    isFree: function (status) { return FREE_STATES.indexOf(status.state) >= 0; },
    // Nothing is sent to it meanwhile, not even a file to store.
    isWorking: function (status) { return WORKING_STATES.indexOf(status.state) >= 0; },
    isReachable: function (status) { return REACHABLE(status.state || 'offline'); }
  });
  Fleet.store = store;
})(window.Fleet);
