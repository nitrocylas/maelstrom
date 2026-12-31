// The window to add or change a spool.
(function (Workshop) {
  'use strict';

  var Fleet = window.Fleet, dom = Fleet.dom, h = dom.h, format = Fleet.format, spot = Workshop.spot;

  var MATERIALS = ['PLA', 'PLA-CF', 'PETG', 'PETG-CF', 'ABS', 'ASA', 'TPU', 'PA', 'PC', 'PVA'];
  var DEFAULT_COLOR = '#9A9A9A';

  var dialog = null, problem = null, afterSave = null;

  function field(label, input, hint, wide) {
    return h('label', { 'class': 'field' + (wide ? ' field--wide' : '') }, h('span', { 'class': 'field-name' }, label), input, hint && h('span', { 'class': 'field-hint' }, hint));
  }
  function number(value, attributes) { return h('input', Object.assign({ type: 'number', min: 0, step: 'any', value: value }, attributes)); }
  function select(value, options) {
    var node = h('select', null, options.map(function (o) { return h('option', { value: o[0] }, o[1]); }));
    node.value = value;
    return node;
  }

  // `fields` is a spool from the app, or what is known about a new one.
  function open(state, fields) {
    if (dialog) return;
    var isNew = !fields.id;
    var spool = Object.assign({ brand: '', material: 'PLA', name: '', color: DEFAULT_COLOR, full_grams: 1000, left_grams: 1000, reel_grams: 0, price: 0,
      opened: false, spot: spot.free(state), printer: '', unit: -1, index: -1 }, fields);

    var color = h('input', { type: 'color', value: spool.color || DEFAULT_COLOR, 'aria-label': 'Colour' });
    var colorWord = h('span', { 'class': 'quiet' });
    function sayColor() { colorWord.textContent = format.colorName(color.value.toUpperCase()); }
    color.addEventListener('input', sayColor);
    sayColor();

    var material = h('input', { type: 'text', value: spool.material, list: 'materials', required: true });
    var name = h('input', { type: 'text', value: spool.name, placeholder: 'Cherry red', autofocus: isNew });
    var brand = h('input', { type: 'text', value: spool.brand, list: 'brands' });
    var full = number(spool.full_grams), left = number(Math.round(spool.left_grams)), price = number(spool.price || '', { placeholder: 'Not known' });
    var scale = number('', { placeholder: 'On the scale', 'aria-label': 'Grams on the scale' });
    var reel = number(spool.reel_grams || '', { placeholder: 'Empty reel', 'aria-label': 'Grams of the empty reel' });
    var brandNew = h('input', { type: 'checkbox', checked: !spool.opened });
    var slots = [['', 'On the shelf']];
    state.printers.forEach(function (p) {
      p.slots.forEach(function (s) { slots.push([[p.id, s.unit, s.index].join('|'), p.name + ', ' + s.label + (s.loaded ? ' (' + format.colorName(s.color).toLowerCase() + ')' : '')]); });
    });
    var taken = state.spools.filter(function (s) { return s.id !== spool.id; }).map(function (s) { return s.spot; });
    var places = spot.all(state.rows, state.columns).filter(function (s) { return taken.indexOf(s) < 0; });
    var place = select(spool.spot, [['', 'None']].concat(places.map(function (s) { return [s, s]; })));
    var printer = select(spool.printer ? [spool.printer, spool.unit, spool.index].join('|') : '', slots);

    function weigh() {
      if (!scale.value) return;
      var grams = spot.weighed(Number(scale.value), Number(reel.value) || 0);
      problem.textContent = grams === null ? 'The reel can’t weigh more than the whole spool.' : '';
      if (grams === null) return;
      left.value = grams;
      brandNew.checked = false;
    }
    scale.addEventListener('input', weigh);
    reel.addEventListener('input', weigh);
    function fillUp() { if (brandNew.checked) left.value = full.value; }
    brandNew.addEventListener('change', fillUp);
    full.addEventListener('input', fillUp);
    left.addEventListener('input', function () { if (Number(left.value) < Number(full.value)) brandNew.checked = false; });

    function save(next) {
      var slot = printer.value ? printer.value.split('|') : null;
      afterSave = next;
      problem.textContent = '';
      Fleet.bridge.post({ type: 'spool.put', spool: {
        id: spool.id || '', brand: brand.value.trim(), material: material.value.trim(), name: name.value.trim(), color: color.value,
        full_grams: Number(full.value) || 0, left_grams: Number(left.value) || 0, reel_grams: Number(reel.value) || 0, price: Number(price.value) || 0,
        opened: !brandNew.checked, spot: place.value, printer: slot ? slot[0] : '', unit: slot ? Number(slot[1]) : -1, index: slot ? Number(slot[2]) : -1
      } });
    }

    // The next one of a pack only differs in its spot.
    function another() {
      var same = { brand: brand.value, material: material.value, name: name.value, color: color.value, full_grams: Number(full.value) || 1000,
        left_grams: Number(full.value) || 1000, reel_grams: Number(reel.value) || 0, price: Number(price.value) || 0 };
      var from = place.value;
      return function () { open(Workshop.state, Object.assign(same, { spot: spot.free(Workshop.state, from) })); };
    }

    var brands = Array.from(new Set(state.spools.map(function (s) { return s.brand; }).filter(Boolean)));
    problem = h('p', { 'class': 'form-error', role: 'alert' });
    var form = h('form', { onsubmit: function (e) { e.preventDefault(); save(null); } },
      h('div', { 'class': 'dialog-body' }, h('div', { 'class': 'fields' },
        field('Colour', h('span', { 'class': 'color-pick' }, color, colorWord)),
        field('Material', material),
        field('Name', name),
        field('Brand', brand),
        field('Grams when full', full),
        h('div', { 'class': 'field' }, field('Grams left', left), h('label', { 'class': 'check' }, brandNew, 'Brand new')),
        h('div', { 'class': 'field field--wide' }, h('span', { 'class': 'field-name' }, 'Or weigh it'), h('div', { 'class': 'weigh' }, scale, h('span', null, 'minus'), reel)),
        field('Price', price),
        field('Shelf spot', place),
        field('It is now', printer, 'It goes back to its spot when you take it out.', true)),
      h('datalist', { id: 'materials' }, MATERIALS.map(function (m) { return h('option', { value: m }); })),
      h('datalist', { id: 'brands' }, brands.map(function (b) { return h('option', { value: b }); }))),
      problem,
      h('div', { 'class': 'dialog-foot' },
        isNew ? dom.button('Add and do another', null, function () { if (form.reportValidity()) save(another()); }, 'push')
          : dom.button('Delete', null, function () { askDelete(spool); }, 'btn--quiet push'),
        dom.button('Cancel', null, function () { dialog.close(); }),
        h('button', { type: 'submit', 'class': 'btn btn--primary' }, isNew ? 'Add spool' : 'Save')));
    dialog = h('dialog', { 'class': 'dialog', 'aria-labelledby': 'spool-title' },
      h('header', { 'class': 'dialog-head' }, h('h2', { id: 'spool-title' }, isNew ? 'Add a spool' : spool.name || format.colorName(spool.color) + ' ' + spool.material),
        dom.iconButton('Close', 'close', function () { dialog.close(); }, 'btn--quiet')), form);
    dialog.addEventListener('close', function () { dialog.remove(); dialog = null; });
    document.body.appendChild(dialog);
    dialog.showModal();
  }

  function askDelete(spool) {
    dom.confirmAction({ title: 'Delete this spool?', body: 'Do this when it is empty or gone.', keep: 'Keep it', confirm: 'Delete' }).then(function (yes) {
      if (!yes) return;
      Fleet.bridge.post({ type: 'spool.remove', id: spool.id });
      if (dialog) dialog.close();
    });
  }

  Workshop.editor = {
    open: open,
    // Only closes once the app has kept it, so a full disk doesn't eat what he typed.
    saved: function () {
      var next = afterSave;
      afterSave = null;
      if (!dialog) return;
      dialog.addEventListener('close', function () { if (next) setTimeout(next, 0); });
      dialog.close();
    },
    // True when the window is open and shows the error itself.
    onError: function (text) {
      if (dialog) problem.textContent = text;
      return !!dialog;
    }
  };
})(window.Workshop);
