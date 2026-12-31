// Add, find, edit and remove printers.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h, format = Fleet.format, store = Fleet.store;

  var SAVE_TIMEOUT_MS = 10000;
  var MAX_FOUND = 64; // anything on the network can answer a discovery

  // What each brand needs and where that is on the printer.
  var KIND_HELP = {
    creality: {
      host: 'On the printer’s screen: Settings, then Network.',
      serial: { label: 'MAC address', optional: true, hint: 'Lets Maelstrom find it again if the IP changes.' }
    },
    flashforge: {
      host: 'On the printer’s screen, in the network settings. LAN-only mode has to be on.',
      serial: { label: 'Serial number', hint: 'In the printer’s device information.' },
      code: { label: 'Check code', hint: 'On the same screen as LAN-only mode. Capital letters matter.' }
    },
    bambu: {
      host: 'On the printer’s screen: Settings, then WLAN. Turn on LAN Only and Developer Mode there too. That switches off Bambu Handy and the cloud for this printer.',
      serial: { label: 'Serial number', hint: 'On the printer’s screen: Settings, then Device.' },
      code: { label: 'Access code', hint: 'On the WLAN page, below the IP address.' }
    },
    moonraker: {
      host: 'The address you open Mainsail or Fluidd with. Add the port if it isn’t 7125.',
      code: { label: 'API key', optional: true }
    },
    send_only: {
      host: 'The address of its web page. Maelstrom can send to it, but not watch or pause it.',
      code: { label: 'API key or password', optional: true },
      hostType: true
    }
  };

  var dialog = null;
  var view = null; // the open view's hooks: {found, searchDone, state, error}

  function open(title, content) {
    if (!dialog) {
      dialog = h('dialog', { 'class': 'dialog', 'aria-labelledby': 'editor-title' });
      dialog.addEventListener('close', function () {
        if (view && view.close) view.close();
        view = null;
        dialog.remove(); // takes a typed access code with it
        dialog = null;
      });
      document.body.appendChild(dialog);
    }
    if (view && view.close) view.close();
    view = null;
    dom.replace(dialog, [
      h('header', { 'class': 'dialog-head' }, h('h2', { id: 'editor-title' }, title),
        dom.iconButton('Close', 'close', function () { dialog.close(); }, 'btn--quiet'))
    ].concat(content));
    if (!dialog.open) dialog.showModal();
  }

  function known(found) {
    return Array.from(store.printers.values()).some(function (p) {
      return (found.serial && p.record.serial === found.serial) || p.record.host === found.host;
    });
  }

  function add() {
    var found = [];
    var list = h('ul', { 'class': 'found' });
    var status = h('p', { 'class': 'found-status', role: 'status' });
    var again = dom.button('Search again', 'search', search);

    function search() {
      found = [];
      list.textContent = '';
      again.disabled = true;
      status.textContent = 'Looking for printers on your network';
      status.classList.add('is-working');
      Fleet.bridge.post({ type: 'discover' });
    }

    open('Add a printer', [
      h('div', { 'class': 'dialog-body' }, Fleet.setup.progress(0),
        h('div', { 'class': 'found-head' }, status, again), list,
        h('h3', null, 'Enter it by hand'),
        h('div', { 'class': 'kinds' }, Object.keys(format.KINDS).map(function (kind) {
          return dom.button(format.kind(kind), null, function () { start({ kind: kind }); });
        })))
    ]);
    view = {
      found: function (printer) {
        var key = printer.serial || printer.host;
        if (!key || found.indexOf(key) >= 0 || found.length >= MAX_FOUND) return;
        found.push(key);
        var old = known(printer);
        list.appendChild(h('li', null,
          h('div', null, h('strong', null, printer.name || printer.model || format.kind(printer.kind)),
            h('span', null, [printer.model || format.kind(printer.kind), printer.host].filter(Boolean).join(', '))),
          old ? h('span', { 'class': 'found-old' }, dom.icon('check'), 'Already added')
              : dom.button('Add', 'plus', function () { start(printer); })));
      },
      searchDone: function (error) {
        again.disabled = false;
        status.classList.remove('is-working');
        status.textContent = error || (found.length ? found.length + (found.length === 1 ? ' printer found' : ' printers found')
          : 'Nothing answered. Firewalls and guest Wi-Fi can block this; adding it by hand still works.');
      }
    };
    search();
  }

  // Some brands answer nobody until a switch on the printer is on, so that comes before any typing.
  function start(record) {
    if (!Fleet.setup.needsPreparing(record.kind)) { form(record); return; }
    open('Add ' + (record.model || format.kind(record.kind)), [Fleet.setup.prepare(record.kind),
      h('div', { 'class': 'dialog-foot' }, dom.button('Back', 'back', add, 'btn--quiet push'),
        dom.button('That’s done', 'send', function () { form(record); }, 'btn--primary'))]);
  }

  // Saved doesn't mean it works. This waits for the printer's first answer.
  function connect(id) {
    var checking = Fleet.setup.check(id, {
      fix: function () { edit(id, true); },
      another: add,
      close: function () { dialog.close(); }
    });
    open('Add a printer', checking.nodes);
    view = { close: checking.stop };
  }

  function edit(id, settingUp) {
    var printer = store.printers.get(id);
    if (printer) form(Object.assign({}, printer.record), settingUp);
  }

  function field(label, input, options) {
    options = options || {};
    var id = 'field-' + input.name;
    input.id = id;
    var error = h('p', { 'class': 'field-error', id: id + '-error' });
    var hint = options.hint && h('p', { 'class': 'field-hint', id: id + '-hint' }, options.hint);
    input.setAttribute('aria-describedby', (hint ? id + '-hint ' : '') + id + '-error');
    var node = h('div', { 'class': 'field' },
      h('label', { 'for': id }, label, options.optional && h('span', { 'class': 'optional' }, ' (optional)')),
      options.wrap || input, hint, error);
    node.setError = function (text) {
      error.textContent = text || '';
      if (text) input.setAttribute('aria-invalid', 'true'); else input.removeAttribute('aria-invalid');
    };
    input.addEventListener('input', function () { node.setError(''); });
    node.input = input;
    return node;
  }

  function textInput(name, value, extra) {
    return h('input', Object.assign({ type: 'text', name: name, value: value || '', autocomplete: 'off', spellcheck: 'false', maxlength: 200 }, extra));
  }

  function presetSelect(record) {
    var byVendor = {};
    store.presets.forEach(function (p) { (byVendor[p.vendor || 'My presets'] = byVendor[p.vendor || 'My presets'] || []).push(p.name); });
    var chosen = record.printer_preset || guessPreset(record.model);
    var select = h('select', { name: 'printer_preset' }, h('option', { value: '' }, 'Choose a preset'),
      Object.keys(byVendor).sort().map(function (vendor) {
        return h('optgroup', { label: vendor }, byVendor[vendor].map(function (name) { return h('option', { value: name }, name); }));
      }));
    // A preset can be hidden or uninstalled later. Keep showing it instead of quietly dropping it on save.
    if (chosen && !store.presets.some(function (p) { return p.name === chosen; })) {
      select.appendChild(h('option', { value: chosen }, chosen + ' (not installed)'));
    }
    select.value = chosen;
    return select;
  }

  // Discovery tells the model, so the usual 0.4 nozzle preset is a fair first guess.
  function guessPreset(model) {
    if (!model) return '';
    var wanted = model.toLowerCase();
    var names = store.presets.map(function (p) { return p.name; }).filter(function (name) { return name.toLowerCase().indexOf(wanted) >= 0; });
    return names.filter(function (name) { return name.indexOf('0.4') >= 0; })[0] || names[0] || '';
  }

  function hostTypeSelect(current) {
    var select = h('select', { name: 'host_type' }, store.hostTypes.map(function (type) { return h('option', { value: type }, type); }));
    select.value = current || 'octoprint';
    if (select.selectedIndex < 0) select.selectedIndex = 0;
    return select;
  }

  function cleanHost(text) {
    return text.trim().replace(/^[a-z]+:\/\//i, '').replace(/\/+$/, '');
  }

  function hostProblem(host, kind) {
    if (!host) return 'Enter the printer’s IP address.';
    if (kind === 'send_only') return /\s/.test(host) ? 'An address can’t have spaces in it.' : '';
    var pattern = kind === 'moonraker' ? /^[\w.-]+(:\d{1,5})?$/ : /^[\w.-]+$/;
    return pattern.test(host) ? '' : 'That isn’t an address. It looks like 192.168.1.50.';
  }

  function form(record, settingUp) {
    var isNew = !record.id, before = null;
    var help = KIND_HELP[record.kind] || KIND_HELP.send_only;
    var fields = {
      name: field('Name', textInput('name', record.name || (isNew ? record.model : ''))),
      host: field('IP address', textInput('host', record.host), { hint: help.host })
    };
    if (help.hostType) fields.host_type = field('Connection', hostTypeSelect(record.host_type));
    if (help.serial) fields.serial = field(help.serial.label, textInput('serial', record.serial), help.serial);
    if (help.code) fields.access_code = codeField(help.code, record.has_code);
    fields.printer_preset = field('Printer preset', presetSelect(record), { hint: 'Jobs for this printer are sliced with it. Not in the list? In Prepare, open the printer list and choose “Select/Remove printers”.' });

    var problem = h('p', { 'class': 'form-error', role: 'alert' });
    var save = h('button', { type: 'submit', 'class': 'btn btn--primary' }, h('span', null, isNew ? 'Add printer' : 'Save'));
    var timer = null;

    function waiting(on) {
      save.disabled = on;
      clearTimeout(timer);
      if (on) timer = setTimeout(function () { fail('The app didn’t confirm the change. Try again.'); }, SAVE_TIMEOUT_MS);
    }

    function fail(text) {
      waiting(false);
      view.saving = false;
      problem.textContent = text;
    }

    function submit(e) {
      e.preventDefault();
      if (save.disabled) return;
      var printer = { name: '', kind: record.kind, host: '', serial: record.serial || '', access_code: '', host_type: record.host_type || '', printer_preset: '', process_preset: record.process_preset || '' };
      if (!isNew) printer.id = record.id;
      Object.keys(fields).forEach(function (key) { printer[key] = fields[key].input.value.trim(); });
      printer.host = cleanHost(printer.host);
      printer.clear_code = !!fields.access_code && fields.access_code.forgets();

      var errors = {
        name: printer.name ? '' : 'Give it a name.',
        host: hostProblem(printer.host, record.kind),
        serial: help.serial && !help.serial.optional && !printer.serial ? 'This printer can’t be reached without it.' : '',
        access_code: help.code && !help.code.optional && !printer.access_code && !record.has_code ? 'This printer can’t be reached without it.' : ''
      };
      var first = null;
      Object.keys(errors).forEach(function (key) {
        if (!fields[key]) return;
        fields[key].setError(errors[key]);
        if (errors[key] && !first) first = fields[key].input;
      });
      if (first) { first.focus(); return; }

      problem.textContent = '';
      view.saving = true;
      waiting(true);
      before = new Set(store.printers.keys());
      Fleet.bridge.post({ type: isNew ? 'printer.add' : 'printer.update', printer: printer });
    }

    var node = h('form', { onsubmit: submit, novalidate: true },
      h('div', { 'class': 'dialog-body fields' }, isNew && Fleet.setup.progress(2), Object.keys(fields).map(function (key) { return fields[key]; })),
      problem,
      h('div', { 'class': 'dialog-foot' },
        isNew ? dom.button('Back', 'back', function () { Fleet.setup.needsPreparing(record.kind) ? start(record) : add(); }, 'btn--quiet push') : dom.button('Remove printer', null, remove, 'btn--quiet push'),
        dom.button('Cancel', null, function () { dialog.close(); }), save));

    function remove() {
      dom.confirmAction({
        title: 'Remove ' + record.name + '?',
        body: 'Its saved code is deleted too. Nothing changes on the printer.',
        keep: 'Keep it', confirm: 'Remove'
      }).then(function (yes) {
        if (!yes || !view) return;
        view.saving = true;
        waiting(true);
        Fleet.bridge.post({ type: 'printer.remove', id: record.id });
      });
    }

    open(isNew ? 'Add ' + (record.model || format.kind(record.kind)) : 'Edit ' + record.name, [node]);
    // A fresh `state` is how the app says a change was saved.
    view = {
      saving: false,
      state: function () {
        if (!view.saving) return;
        if (!isNew) { settingUp && store.printers.has(record.id) ? connect(record.id) : dialog.close(); return; }
        var added = Array.from(store.printers.keys()).filter(function (id) { return !before.has(id); })[0];
        if (added) connect(added);
      },
      error: function (text) { if (!view.saving) return false; fail(text); return true; },
      close: function () { clearTimeout(timer); }
    };
    var needsCode = fields.access_code && record.host && !record.has_code;
    (needsCode ? fields.access_code : fields.name).input.focus();
  }

  function codeField(help, saved) {
    var input = textInput('access_code', '', { type: 'password', autocomplete: 'new-password', placeholder: saved ? 'Saved, type to replace it' : '' });
    var show = h('button', { type: 'button', 'class': 'btn btn--quiet', 'aria-pressed': 'false', onclick: function () {
      var hidden = input.type === 'password';
      input.type = hidden ? 'text' : 'password';
      show.setAttribute('aria-pressed', String(hidden));
    } }, 'Show');

    // An empty field means "keep the saved one", so dropping an optional code needs its own button.
    var forgetting = false;
    var forget = saved && help.optional && h('button', { type: 'button', 'class': 'btn btn--quiet', onclick: function () { setForget(!forgetting); } }, 'Forget');
    function setForget(on) {
      forgetting = on;
      if (on) input.value = '';
      input.placeholder = on ? 'Removed when you save' : 'Saved, type to replace it';
      forget.textContent = on ? 'Keep' : 'Forget';
    }
    if (forget) input.addEventListener('input', function () { if (forgetting) setForget(false); });

    var node = field(help.label, input, Object.assign({ wrap: h('div', { 'class': 'field-row' }, input, show, forget) }, help));
    node.forgets = function () { return forgetting; };
    return node;
  }

  Fleet.bridge.on('discover.found', function (m) { if (view && view.found) view.found(m.printer || {}); });
  Fleet.bridge.on('discover.done', function (m) { if (view && view.searchDone) view.searchDone(m.error); });

  Fleet.editor = {
    add: add,
    edit: edit,
    onState: function () { if (view && view.state) view.state(); },
    onError: function (text) { return !!(view && view.error) && view.error(text); } // true = shown in the form
  };
})(window.Fleet);
