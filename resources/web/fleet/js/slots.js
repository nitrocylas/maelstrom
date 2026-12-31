// Colour and type of the filament in one slot. He clicks the slot, picks both, and the app tells the printer.
// Which types and colours there are comes from the app (store.spools), every brand has its own list.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format, store = Fleet.store;
  var ANSWER_TIMEOUT_MS = 40000; // the app can be busy reading the printer first
  var BUSY = ['printing', 'preparing'];

  var dialog = null, waiting = null; // waiting: the timer while the printer hasn't confirmed
  var printerId, place, picked;      // place: unit and index of the slot, picked: the colour
  var typeSelect, own, save, name, hint, problem;

  function choicesOf(printer) { return printer && (store.spools || {})[printer.record.kind]; }

  // The entry in a printer's list of slots, a button when it can be changed.
  function item(id, slot, words, children) {
    var look = slot.loaded ? 'slot' : 'slot slot--empty';
    if (!slot.editable || !choicesOf(store.printers.get(id)))
      return h('li', { 'class': look, title: words }, children, h('span', { 'class': 'sr' }, words));
    return h('li', null, h('button', { type: 'button', 'class': look + ' slot--edit', title: words + '. Click to change.',
      onclick: function () { open(id, slot); } }, children, h('span', { 'class': 'sr' }, words + '. Change')));
  }

  function currentType(types, slot) {
    return types.filter(function (t) { return t.id && t.id === slot.filament_id; })[0] ||
      types.filter(function (t) { return t.name === slot.name; })[0] ||
      types.filter(function (t) { return t.material === slot.material; })[0] || types[0];
  }

  function open(id, slot) {
    if (dialog) return;
    var printer = store.printers.get(id), choices = choicesOf(printer), free = !choices.colors.length;
    var colors = free ? Object.keys(format.COLOR_NAMES).map(function (key) { return format.COLOR_NAMES[key]; }) : choices.colors;
    printerId = id;
    place = { unit: slot.unit, index: slot.index };
    picked = format.color(slot.color) && (free || colors.indexOf(slot.color) >= 0) ? slot.color : null;

    typeSelect = h('select', { id: 'spool-type', autofocus: true }, choices.types.map(function (t) { return h('option', { value: t.name }, t.name); }));
    typeSelect.value = currentType(choices.types, slot).name;
    own = free && h('input', { type: 'color', id: 'spool-own', value: (picked || '#808080').toLowerCase(),
      oninput: function () { pick(own.value.toUpperCase()); } });
    name = h('span', { 'class': 'spool-picked' });
    hint = h('p', { 'class': 'field-hint' });
    problem = h('p', { 'class': 'form-error', role: 'alert' });
    save = dom.button('Save to printer', 'check', null, 'btn--primary');
    save.type = 'submit';

    dialog = h('dialog', { 'class': 'dialog', 'aria-labelledby': 'spool-title' },
      h('form', { method: 'dialog', onsubmit: function (e) { e.preventDefault(); apply(); } },
        h('header', { 'class': 'dialog-head' },
          h('h2', { id: 'spool-title' }, (printer.record.name || printer.record.host) + ', ' + slot.label),
          dom.iconButton('Close', 'close', function () { dialog.close(); }, 'btn--quiet')),
        h('div', { 'class': 'dialog-body spool-form' },
          h('div', { 'class': 'field' }, h('label', { 'for': 'spool-type' }, 'Filament'), typeSelect),
          h('fieldset', { 'class': 'spool-colors' }, h('legend', null, 'Colour ', name),
            h('div', { 'class': 'spool-grid' }, colors.map(colorChoice)),
            free && h('div', { 'class': 'spool-own' }, own, h('label', { 'for': 'spool-own' }, 'Any other colour'))),
          hint),
        problem,
        h('footer', { 'class': 'dialog-foot' }, dom.button('Cancel', null, function () { dialog.close(); }, 'btn--quiet'), save)));
    dialog.addEventListener('close', function () { stopWaiting(); dialog.remove(); dialog = null; });
    document.body.appendChild(dialog);
    draw();
    dialog.showModal();
  }

  function colorChoice(hex) {
    var label = h('label', { 'class': 'spool-color', title: format.colorName(hex) },
      h('input', { type: 'radio', name: 'spool-color', value: hex, checked: hex === picked, 'aria-label': format.colorName(hex) + ' ' + hex,
        onchange: function () { pick(hex); } }));
    label.style.backgroundColor = hex;
    return label;
  }

  function pick(hex) {
    picked = hex;
    if (own) own.value = hex.toLowerCase();
    dialog.querySelectorAll('[name="spool-color"]').forEach(function (radio) { radio.checked = radio.value === hex; });
    draw();
  }

  function draw() {
    var printer = store.printers.get(printerId);
    if (!printer) { dialog.close(); return; }
    var state = printer.status.state, busy = BUSY.indexOf(state) >= 0, gone = !store.isReachable(printer.status);
    dom.setText(name, picked ? format.colorName(picked) + ' ' + picked : 'Pick one');
    dom.setText(hint, gone ? 'The printer isn’t answering right now.' :
      busy ? 'It is printing. Slots can be changed once the print is done, or while it is paused.' : '');
    dom.setHidden(hint, !hint.textContent);
    save.disabled = waiting !== null || !picked || busy || gone;
    dom.setText(save.lastChild, waiting !== null ? 'Saving' : 'Save to printer');
  }

  function apply() {
    if (save.disabled) return;
    problem.textContent = '';
    waiting = setTimeout(function () { settle('No answer yet. Check the slot on the printer before trying again.'); }, ANSWER_TIMEOUT_MS);
    draw();
    Fleet.bridge.post({ type: 'printer.spool', id: printerId, unit: place.unit, index: place.index, spool: typeSelect.value, color: picked });
  }

  function stopWaiting() {
    clearTimeout(waiting);
    waiting = null;
  }

  function settle(error) {
    stopWaiting();
    if (!error) { dialog.close(); return; }
    problem.textContent = error;
    draw();
  }

  Fleet.slots = {
    item: item,
    update: function () { if (dialog) draw(); },
    onSet: function (message) {
      var mine = dialog && waiting !== null && message.id === printerId && message.unit === place.unit && message.index === place.index;
      if (mine) settle(message.error);
      else if (message.error) Fleet.app.notice(message.error); // he closed the dialog in the meantime
    }
  };
})(window.Fleet);
