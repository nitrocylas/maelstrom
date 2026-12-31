// The plate, big, with its buttons and what it takes to print it.
(function (Project) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h, format = Fleet.format;

  function post(message) { Fleet.bridge.post(message); }

  function figure(text, label) {
    return h('div', null, h('strong', null, text), h('span', null, label));
  }

  function View() {
    this.scene = new window.Home.Scene();
    this.plates = h('div', { 'class': 'plates', role: 'group', 'aria-label': 'Plate' });
    this.totals = h('section', { 'class': 'totals', 'aria-label': 'What it takes' });
    this.node = [h('div', { 'class': 'bed' }, this.scene.node), this.plates, this.totals];
  }

  View.prototype.update = function (project, plate, choose) {
    this.scene.show(plate.picture, project.bed);
    dom.setHidden(this.plates, project.plates.length < 2);
    dom.replace(this.plates, project.plates.map(function (p, at) {
      return h('button', { type: 'button', 'class': 'plate', 'aria-pressed': String(p === plate), 'aria-label': 'Plate ' + (at + 1), title: p.name || '',
        onclick: function () { choose(at); } }, String(at + 1));
    }));
    this.drawTotals(project, plate);
  };

  View.prototype.drawTotals = function (project, plate) {
    if (plate.slicing) {
      dom.replace(this.totals, figure('Slicing', 'Time and weight come next'));
    } else if (plate.seconds <= 0) {
      dom.replace(this.totals, [h('span', null, plate.filaments.length ? 'Slice it to see time and weight' : 'This plate is empty'),
        plate.filaments.length ? dom.button('Slice', null, function () { post({ type: 'plate.slice', plate: project.plates.indexOf(plate) }); }, 'btn--primary') : null]);
    } else {
      var cost = Project.money(plate.cost);
      dom.replace(this.totals, [figure(format.duration(plate.seconds), 'Print time'), figure(format.grams(plate.grams), 'Filament'),
        cost ? figure(cost, 'Filament cost') : null]);
    }
  };

  Project.View = View;
})(window.Project);
