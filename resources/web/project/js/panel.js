// The panel on the left: what the project is set up for, what it takes, where it was printed, and his notes.
window.Project = window.Project || {};

(function (Project) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h, format = Fleet.format;

  var NOTES_PAUSE_MS = 700; // after the last key, so not every letter goes to the app
  var HOW = {
    printing: { icon: 'nozzle', text: function () { return 'Printing now'; } },
    done: { icon: 'check', text: function (run) { return day(run.when) + (run.seconds > 0 ? ', ' + format.duration(run.seconds) : ''); } },
    stopped: { icon: 'close', text: function (run) { return day(run.when) + ', stopped at ' + format.percent(run.progress); } }
  };

  // `when` is in seconds, like everything with a time from the app.
  function day(when) {
    var date = new Date(when * 1000), today = new Date();
    var days = Math.round((new Date(today.getFullYear(), today.getMonth(), today.getDate()) -
      new Date(date.getFullYear(), date.getMonth(), date.getDate())) / 86400000);
    if (days <= 0) return 'Today';
    if (days === 1) return 'Yesterday';
    return date.toLocaleDateString(undefined, { month: 'short', day: 'numeric' });
  }

  function money(value) {
    return value > 0 ? '$' + value.toFixed(2) : '';
  }

  function section(icon, title, body) {
    return h('section', null, h('h2', null, dom.icon(icon), title), body);
  }

  var printer = h('dd'), quality = h('dd');
  var mix = h('div', { 'class': 'mix', 'aria-hidden': 'true' });
  var filaments = h('ul', { 'class': 'rows' });
  var noFilament = h('p', { 'class': 'empty' }, 'Nothing on this plate');
  var runs = h('ul', { 'class': 'rows' });
  var noRuns = h('p', { 'class': 'empty' }, 'Not printed from here yet');
  var notes = h('textarea', { 'aria-label': 'Notes', placeholder: 'Which spool, which side up, what to change next time', spellcheck: 'true' });
  var files = dom.button('Pictures and files', 'edit', function () { Fleet.bridge.post({ type: 'files.open' }); }, 'btn--quiet');
  files.title = 'Photos, manuals and model info that are saved inside the project';
  var typing = 0;
  var shown = ''; // the project the notes belong to

  function sendNotes() {
    if (!typing) return;
    clearTimeout(typing);
    typing = 0;
    Fleet.bridge.post({ type: 'notes.set', id: shown, text: notes.value });
  }
  notes.addEventListener('input', function () {
    clearTimeout(typing);
    typing = setTimeout(sendNotes, NOTES_PAUSE_MS);
  });
  notes.addEventListener('blur', sendNotes);

  document.getElementById('panel').append(
    section('printer', 'Set up for', h('dl', { 'class': 'facts' }, h('dt', null, 'Printer'), printer, h('dt', null, 'Quality'), quality)),
    section('spool', 'Filament', [mix, filaments, noFilament]),
    section('clock', 'Printed on', [runs, noRuns]),
    section('edit', 'Notes', h('div', { 'class': 'notes' }, notes, files)));

  function chip(color) {
    var node = h('i', { 'class': 'chip' });
    node.style.setProperty('--c', color);
    return node;
  }

  function drawFilaments(plate) {
    var used = plate.filaments, weighed = used.some(function (f) { return f.grams > 0; });
    dom.setHidden(mix, !weighed);
    dom.setHidden(noFilament, used.length > 0);
    dom.replace(mix, used.map(function (f) {
      var part = h('i');
      part.style.setProperty('--c', f.color);
      part.style.flexGrow = f.grams;
      return part;
    }));
    dom.replace(filaments, used.map(function (f) {
      return h('li', { title: f.name }, chip(f.color), h('span', { 'class': 'name' }, format.colorName(f.color) + ' ' + f.type),
        h('span', null, weighed ? format.grams(f.grams) : ''), h('span', { 'class': 'side-text cost' }, money(f.cost)));
    }));
  }

  function drawRuns(history) {
    dom.setHidden(noRuns, history.length > 0);
    dom.replace(runs, history.map(function (run) {
      var how = HOW[run.how] || HOW.done;
      return h('li', { 'data-how': run.how }, dom.icon(how.icon), h('span', { 'class': 'name' }, run.printer), h('span', { 'class': 'side-text' }, how.text(run)));
    }));
  }

  Project.money = money;
  Project.panel = {
    update: function (project, plate) {
      if (shown !== project.id) { sendNotes(); shown = project.id; }
      dom.setText(printer, project.printer);
      printer.title = project.printer;
      dom.setText(quality, project.quality);
      quality.title = project.quality;
      drawFilaments(plate);
      drawRuns(project.history);
      // What he is typing right now is newer than what the app has.
      if (!typing && document.activeElement !== notes) notes.value = project.notes;
    },
    // The next project must not get the last words about this one.
    leave: sendNotes
  };
})(window.Project);
