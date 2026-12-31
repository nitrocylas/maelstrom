// Small DOM helpers. Everything a printer sends goes through textContent or setAttribute here,
// never innerHTML, so a job called "<img onerror=...>" is just an odd name.
window.Fleet = window.Fleet || {};

(function (Fleet) {
  'use strict';

  var SVG_NS = 'http://www.w3.org/2000/svg';

  // One 24px outline set, all drawn at the same stroke.
  var ICONS = {
    pause: 'M9 5v14M15 5v14',
    play: 'M8 5.5v13l10.5-6.5z',
    close: 'M6 6l12 12M18 6L6 18',
    camera: 'M3 8.5A1.5 1.5 0 0 1 4.5 7H7l1.6-2.5h6.8L17 7h2.5A1.5 1.5 0 0 1 21 8.5v9a1.5 1.5 0 0 1-1.5 1.5h-15A1.5 1.5 0 0 1 3 17.5zM15.5 12.8a3.5 3.5 0 1 1-7 0 3.5 3.5 0 0 1 7 0z',
    expand: 'M14 4h6v6M20 4l-7 7M10 20H4v-6M4 20l7-7',
    shrink: 'M20 10h-6V4M14 10l6-6M4 14h6v6M10 14l-6 6',
    edit: 'M4 20h4L19.5 8.5l-4-4L4 16zM13 7l4 4',
    plus: 'M12 5v14M5 12h14',
    check: 'M5 12.5l4.5 4.5L19 7.5',
    alert: 'M12 4l9 16H3zM12 10v4.5M12 17.3v.2',
    offline: 'M4 4l16 16M5 12.5a10 10 0 0 1 4.5-2.6M14.6 10a10 10 0 0 1 4.4 2.5M8.5 16a5 5 0 0 1 7 0M12 19.5v.1',
    lock: 'M6 11h12v9H6zM8.5 11V8a3.5 3.5 0 0 1 7 0v3',
    heat: 'M8 4c-2 3 2 4.5 0 8M13 4c-2 3 2 4.5 0 8M18 4c-2 3 2 4.5 0 8M4 16h16M4 20h16',
    nozzle: 'M7 4h10v7l-3.5 4h-3L7 11zM12 18v2.5',
    idle: 'M19 12a7 7 0 1 1-14 0 7 7 0 0 1 14 0z',
    clock: 'M20 12a8 8 0 1 1-16 0 8 8 0 0 1 16 0zM12 7.5V12l3 2',
    search: 'M17 10.5a6.5 6.5 0 1 1-13 0 6.5 6.5 0 0 1 13 0zM15.5 15.5L20 20',
    send: 'M5 12h13M12.5 6l6 6-6 6',
    back: 'M19 12H6M11.5 6l-6 6 6 6',
    up: 'M12 19V6M6 11.5l6-6 6 6',
    down: 'M12 5v13M6 12.5l6 6 6-6',
    upload: 'M12 16V5M7 9.5L12 4.5l5 5M5 19.5h14',
    rotate: 'M4.5 12a7.5 7.5 0 1 0 2.2-5.3M4.5 4v4.5H9M9.5 12h5v5h-5z',
    retry: 'M19.5 12a7.5 7.5 0 1 1-2.2-5.3M19.5 4v4.5H15',
    sliders: 'M4 7h9M17 7h3M4 17h3M11 17h9M17 7a2 2 0 1 1-4 0 2 2 0 0 1 4 0zM11 17a2 2 0 1 1-4 0 2 2 0 0 1 4 0z',
    printer: 'M4 3.5h16v17H4zM4 15.5h16M8.5 3.5v4h7v-4M12 7.5v2.5M8.5 13h7',
    spool: 'M20 12a8 8 0 1 1-16 0 8 8 0 0 1 16 0zM14.5 12a2.5 2.5 0 1 1-5 0 2.5 2.5 0 0 1 5 0zM12 4v5.5',
    phone: 'M7.5 3h9A1.5 1.5 0 0 1 18 4.5v15a1.5 1.5 0 0 1-1.5 1.5h-9A1.5 1.5 0 0 1 6 19.5v-15A1.5 1.5 0 0 1 7.5 3zM11 18h2',
    lamp: 'M9 18h6M10 21h4M12 3a6 6 0 0 0-3.5 10.9c.6.5 1 1.1 1 1.9V16h5v-.2c0-.8.4-1.4 1-1.9A6 6 0 0 0 12 3z',
    bell: 'M6 16.5V11a6 6 0 0 1 12 0v5.5l1.5 1.5h-15zM10 20.5h4',
    bellOff: 'M6 16.5V11a6 6 0 0 1 12 0v5.5l1.5 1.5h-15zM10 20.5h4M4 4l16 16'
  };

  // h('button', {class: 'btn', onclick: fn}, 'Pause') -- null and false children are skipped.
  function h(tag, props) {
    var node = document.createElement(tag);
    Object.keys(props || {}).forEach(function (key) {
      var value = props[key];
      if (value === null || value === undefined || value === false) return;
      if (key === 'class') node.className = value;
      else if (key.slice(0, 2) === 'on') node.addEventListener(key.slice(2), value);
      else if (key === 'value' || key === 'checked' || key === 'disabled') node[key] = value;
      else node.setAttribute(key, value === true ? '' : String(value));
    });
    append(node, Array.prototype.slice.call(arguments, 2));
    return node;
  }

  function append(node, children) {
    children.forEach(function (child) {
      if (Array.isArray(child)) append(node, child);
      else if (child === null || child === undefined || child === false || child === '') return;
      else node.appendChild(child.nodeType ? child : document.createTextNode(String(child)));
    });
  }

  function svg(tag, attrs) {
    var node = document.createElementNS(SVG_NS, tag);
    Object.keys(attrs || {}).forEach(function (key) { node.setAttribute(key, attrs[key]); });
    return node;
  }

  function icon(name) {
    var root = svg('svg', { viewBox: '0 0 24 24', 'class': 'icon', 'aria-hidden': 'true' });
    root.appendChild(svg('path', { d: ICONS[name] || ICONS.idle }));
    return root;
  }

  function button(label, iconName, onclick, extraClass) {
    return h('button', { type: 'button', 'class': 'btn ' + (extraClass || ''), onclick: onclick },
      iconName && icon(iconName), h('span', null, label));
  }

  function iconButton(label, iconName, onclick, extraClass) {
    return h('button', {
      type: 'button', 'class': 'btn btn--icon ' + (extraClass || ''), 'aria-label': label, title: label, onclick: onclick
    }, icon(iconName));
  }

  // Status comes in every couple of seconds per printer. Touching the DOM only on a real change
  // keeps layout quiet and doesn't disturb the focused button.
  function setText(node, text) {
    if (node.textContent !== text) node.textContent = text;
  }

  function setHidden(node, hidden) {
    if (node.hidden !== !!hidden) node.hidden = !!hidden;
  }

  function replace(node, children) {
    node.textContent = '';
    append(node, [].concat(children));
  }

  // Resolves true only for the action button. Esc and the other button both mean "no".
  function confirmAction(options) {
    return new Promise(function (resolve) {
      var dialog = h('dialog', { 'class': 'dialog dialog--small', 'aria-labelledby': 'confirm-title' },
        h('h2', { id: 'confirm-title' }, options.title),
        options.body && h('p', null, options.body),
        h('div', { 'class': 'dialog-foot' },
          button(options.keep, null, function () { dialog.close(); }),
          button(options.confirm, null, function () { dialog.close('yes'); }, 'btn--danger')));
      dialog.addEventListener('close', function () {
        dialog.remove();
        resolve(dialog.returnValue === 'yes');
      });
      document.body.appendChild(dialog);
      dialog.showModal();
    });
  }

  Fleet.dom = {
    h: h, svg: svg, icon: icon, button: button, iconButton: iconButton,
    setText: setText, setHidden: setHidden, replace: replace, confirmAction: confirmAction
  };
})(window.Fleet);
