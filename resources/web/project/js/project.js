// The Project page: what is open, plate by plate. Ties the app's messages to the panel and the view.
(function (Project) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h;

  var area = document.getElementById('view');
  var view = new Project.View();
  var project = null;
  var chosen = 0;

  function message(title, text, button) {
    document.body.classList.add('alone');
    dom.replace(area, h('div', { 'class': 'nothing' }, h('strong', null, title), h('p', null, text), button));
  }

  function draw() {
    if (!project.plates.length) {
      message('Nothing open yet', 'Open a project or put a model on the plate, then it shows up here.',
        dom.button('Go to Prepare', null, function () { Fleet.bridge.post({ type: 'prepare.open' }); }, 'btn--primary'));
      return;
    }
    if (!area.contains(view.plates)) dom.replace(area, view.node);
    document.body.classList.remove('alone');
    chosen = Math.min(chosen, project.plates.length - 1);
    Project.panel.update(project, project.plates[chosen]);
    view.update(project, project.plates[chosen], choose);
  }

  function choose(plate) {
    chosen = plate;
    Fleet.bridge.post({ type: 'plate.choose', plate: plate });
    draw();
    var button = view.plates.children[plate];
    if (button) button.focus();
  }

  function silent() {
    message('Can’t reach the project', 'This page got no answer from Maelstrom itself.',
      dom.button('Try again', 'retry', function () { area.textContent = ''; Fleet.bridge.retry(silent); }, 'btn--primary'));
  }

  Fleet.bridge.on('state', function (m) {
    // Another project, or the plate he picked in Prepare in the meantime.
    if (!project || project.id !== m.id || m.chosen !== project.chosen) chosen = m.chosen;
    project = m;
    draw();
  });
  Fleet.bridge.on('visible', function (m) { if (!m.value) Project.panel.leave(); });

  ['dragover', 'drop'].forEach(function (type) { window.addEventListener(type, function (e) { e.preventDefault(); }); });
  Fleet.bridge.start(silent);
})(window.Project);
