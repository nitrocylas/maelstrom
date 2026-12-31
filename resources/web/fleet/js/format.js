// Turns protocol values into words: times, temperatures, colours, printer states.
(function (Fleet) {
  'use strict';

  // Every state gets an icon and a word, colour is only the third cue.
  var STATES = {
    offline:    { word: 'Offline', icon: 'offline' },
    needs_auth: { word: 'Needs access', icon: 'lock' },
    idle:       { word: 'Ready', icon: 'idle' },
    preparing:  { word: 'Preparing', icon: 'heat' },
    printing:   { word: 'Printing', icon: 'nozzle' },
    paused:     { word: 'Paused', icon: 'pause' },
    finished:   { word: 'Finished', icon: 'check' },
    error:      { word: 'Error', icon: 'alert' },
    busy:       { word: 'Busy', icon: 'clock' }
  };

  var STAGES = {
    waiting:   { word: 'Waiting', icon: 'clock' },
    slicing:   { word: 'Slicing', icon: 'nozzle' },
    review:    { word: 'Colours matched', icon: 'check' },
    uploading: { word: 'Sending', icon: 'upload' },
    starting:  { word: 'Starting', icon: 'play' },
    done:      { word: 'Done', icon: 'check' },
    failed:    { word: 'Failed', icon: 'alert' },
    cancelled: { word: 'Cancelled', icon: 'close' },
    queued:    { word: 'In the queue', icon: 'clock' }
  };

  var KINDS = {
    creality: 'Creality K2', flashforge: 'Flashforge', bambu: 'Bambu Lab',
    moonraker: 'Klipper (Moonraker)', send_only: 'Other'
  };

  // Only for saying a colour out loud, so a dozen names everyone knows is enough.
  var COLOR_NAMES = {
    Black: '#141414', 'Dark grey': '#4A4A4A', Grey: '#8E9089', 'Light grey': '#C4C7C9', White: '#FFFFFF',
    Red: '#C12E1F', Orange: '#FF6A13', Yellow: '#F4D32B', Green: '#1F9A4D', 'Light green': '#9BDD6B',
    Teal: '#12938C', 'Light blue': '#6FC3EA', Blue: '#1E57C8', 'Dark blue': '#1C2A5E', Purple: '#6A3CA5',
    Pink: '#F28BB2', Magenta: '#D6336C', Brown: '#7A4B2A', Beige: '#E8D8B4'
  };

  // Past this the two swatches look like different colours side by side.
  var NOTICEABLE_DISTANCE = 20;

  var LOW_SPOOL_PERCENT = 10;

  function state(key) { return STATES[key] || STATES.busy; }
  function stage(key) { return STAGES[key] || STAGES.waiting; }
  function kind(key) { return KINDS[key] || KINDS.send_only; }

  // What is wrong and what to do about it, empty when nothing is.
  function trouble(status) {
    var text = status.message || '', state = status.state || 'offline';
    if (!text && state === 'offline') text = 'No answer. Check that it is on and on the same network.';
    if (!text && state === 'needs_auth') text = 'The printer refused the saved code.';
    if (status.error_text) {
      if (text.indexOf(status.error_text) < 0) text = (text ? text + ' ' : '') + status.error_text;
    } else if (status.error_code && text.indexOf(status.error_code) < 0) {
      text = (text ? text + ' ' : '') + (state === 'error' ? 'Error ' : 'Warning ') + status.error_code;
    }
    return text;
  }

  // The number is only good for looking it up, so it is in the tooltip.
  function troubleHint(status) {
    var text = trouble(status);
    return status.error_code && text.indexOf(status.error_code) < 0 ? text + ' (' + status.error_code + ')' : text;
  }

  // A job the printer took. It can still turn it down a minute later, when it looks at the plate or the nozzles.
  function taken(status) {
    var stopped = status.state === 'paused' || status.state === 'error';
    if (stopped) return { stopped: true, icon: state(status.state).icon, word: state(status.state).word, why: trouble(status) || 'Check the printer’s screen.' };
    return { stopped: false, icon: 'check', word: status.state === 'printing' && status.layer > 0 ? 'Printing' : 'The printer has the job', why: '' };
  }

  // Printers report the folder and the ending too.
  function jobName(job) {
    return (job || '').split(/[\\/]/).pop().replace(/(\.gcode)?\.3mf$|\.gcode$/i, '');
  }

  function duration(seconds) {
    var minutes = Math.round(seconds / 60);
    if (minutes < 1) return 'under a minute';
    if (minutes < 60) return minutes + ' min';
    return Math.floor(minutes / 60) + ' h ' + String(minutes % 60).padStart(2, '0') + ' min';
  }

  function clock(secondsFromNow) {
    var now = new Date();
    var then = new Date(now.getTime() + secondsFromNow * 1000);
    var time = then.toLocaleTimeString([], { hour: 'numeric', minute: '2-digit' });
    if (then.toDateString() === now.toDateString()) return time;
    return then.toLocaleDateString([], { weekday: 'short' }) + ' ' + time;
  }

  function percent(fraction) {
    // Floor, so it never says 100% while the nozzle is still moving.
    return Math.floor(clamp01(fraction) * 100) + '%';
  }

  function clamp01(value) {
    return Math.min(1, Math.max(0, Number(value) || 0));
  }

  function grams(value) {
    return (value < 10 ? value.toFixed(1) : String(Math.round(value))) + ' g';
  }

  function color(value) {
    return /^#[0-9a-f]{6}$/i.test(value || '') ? value : null;
  }

  function toLab(hex) {
    var rgb = [1, 3, 5].map(function (at) {
      var c = parseInt(hex.substr(at, 2), 16) / 255;
      return c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4);
    });
    var xyz = [
      (0.4124 * rgb[0] + 0.3576 * rgb[1] + 0.1805 * rgb[2]) / 0.9505,
      0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2],
      (0.0193 * rgb[0] + 0.1192 * rgb[1] + 0.9505 * rgb[2]) / 1.089
    ].map(function (v) { return v > 0.008856 ? Math.cbrt(v) : 7.787 * v + 16 / 116; });
    return [116 * xyz[1] - 16, 500 * (xyz[0] - xyz[1]), 200 * (xyz[1] - xyz[2])];
  }

  // Plain Lab distance. The app does the real matching; this only picks which pair to point at.
  function colorDistance(a, b) {
    if (!color(a) || !color(b)) return Infinity;
    var p = toLab(a), q = toLab(b);
    return Math.hypot(p[0] - q[0], p[1] - q[1], p[2] - q[2]);
  }

  function colorName(hex) {
    if (!color(hex)) return 'Unknown colour';
    return Object.keys(COLOR_NAMES).reduce(function (best, name) {
      return colorDistance(hex, COLOR_NAMES[name]) < colorDistance(hex, COLOR_NAMES[best]) ? name : best;
    });
  }

  function slotName(slot) {
    if (!slot.loaded) return 'empty';
    var text = colorName(slot.color).toLowerCase() + ' ' + (slot.name || slot.material || 'unknown material');
    return slot.remaining_percent >= 0 ? text + ', ' + slot.remaining_percent + '% left' : text;
  }

  // Lightness where black and white text are equally readable on a colour.
  var INK_SWITCH_L = 49.5;

  // With a label the text sits on the colour itself, like the sticker on a spool.
  function swatch(hex, label) {
    var node = Fleet.dom.h('span', { 'class': 'swatch', 'aria-hidden': 'true' }, label);
    if (color(hex)) {
      node.style.backgroundColor = hex;
      node.style.color = toLab(hex)[0] > INK_SWITCH_L ? '#000' : '#fff';
    } else {
      node.classList.add('swatch--unknown');
      if (!label) node.textContent = '?';
    }
    return node;
  }

  // A swatch with a bar under it for what is left on the spool, for printers that say.
  function spool(slot, label) {
    var node = swatch(slot.color, label);
    if (slot.remaining_percent >= 0) {
      var left = Fleet.dom.h('span', { 'class': 'spool-left' + (slot.remaining_percent < LOW_SPOOL_PERCENT ? ' spool-left--low' : '') });
      left.style.setProperty('--left', Math.min(100, slot.remaining_percent) + '%');
      node.appendChild(left);
    }
    return node;
  }

  Fleet.format = {
    NOTICEABLE_DISTANCE: NOTICEABLE_DISTANCE, KINDS: KINDS, LOW_SPOOL_PERCENT: LOW_SPOOL_PERCENT,
    state: state, stage: stage, kind: kind, trouble: trouble, troubleHint: troubleHint, taken: taken, jobName: jobName, duration: duration, clock: clock, percent: percent, clamp01: clamp01,
    grams: grams, colorDistance: colorDistance, color: color, COLOR_NAMES: COLOR_NAMES, colorName: colorName, slotName: slotName, swatch: swatch, spool: spool
  };
})(window.Fleet);
