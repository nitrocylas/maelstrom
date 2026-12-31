// Finding a project on the PC: the ones he opened lately, a search, or looking through the folders.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h;
  var SEARCH_AFTER_MS = 500; // once he stops typing

  function row(file, icon, onclick) {
    return h('li', null, h('button', { type: 'button', 'class': 'line', onclick: onclick }, dom.icon(icon),
      h('span', null, h('span', { 'class': 'job-name' }, file.name.replace(/\.3mf$/i, '')), file.folder && h('span', { 'class': 'quiet' }, file.folder))));
  }

  // `choose` gets the path. The node keeps itself up to date except for the list of recent ones.
  function create(choose) {
    var list = h('div', { 'class': 'files' });
    var recent = [], folder = null, timer = null, asked = 0;
    var search = h('input', { type: 'search', placeholder: 'Search project files', 'aria-label': 'Search project files', enterkeyhint: 'search', oninput: function () {
      clearTimeout(timer);
      timer = setTimeout(look, SEARCH_AFTER_MS);
    } });

    function files(all) { return h('ul', null, all.map(function (file) { return row(file, 'printer', function () { choose(file); }); })); }

    // Only the last question counts, a slow search can end after a quick one.
    function fetchInto(fields, draw) {
      var mine = ++asked;
      dom.replace(list, h('p', { 'class': 'quiet', role: 'status' }, 'Looking on the PC'));
      Fleet.api.files(fields).then(function (found) { if (mine === asked) dom.replace(list, draw(found)); }, function (problem) {
        if (mine === asked) dom.replace(list, h('p', { 'class': 'warn' }, dom.icon('alert'), problem.message));
      });
    }

    function look() {
      var words = search.value.trim();
      if (words) {
        fetchInto({ find: words }, function (found) {
          return [found.files.length ? files(found.files) : h('p', { 'class': 'quiet' }, 'No project file with that name on the Desktop, in Downloads or in Documents.'),
            found.more && h('p', { 'class': 'quiet' }, 'There are more. Type another word to narrow it down.')];
        });
      } else if (folder !== null) browse(folder);
      else home();
    }

    function browse(path) {
      folder = path;
      fetchInto({ folder: path }, function (inside) {
        return [h('ul', null,
          row({ name: 'Back' }, 'back', function () { if (path === '') { folder = null; home(); } else browse(inside.up || ''); }),
          inside.folders.map(function (sub) { return row(sub, 'expand', function () { browse(sub.path); }); })),
          files(inside.files),
          path !== '' && !inside.folders.length && !inside.files.length && h('p', { 'class': 'quiet' }, 'No project files in here.')];
      });
    }

    function home() {
      asked++;
      dom.replace(list, [recent.length > 0 && h('h3', null, 'Opened lately'), files(recent),
        dom.button('Look through the folders', null, function () { browse(''); }, 'btn--wide')]);
    }

    var shown = '';
    return {
      node: h('section', { 'class': 'part' }, h('h2', null, 'Files on the PC'), search, list),
      update: function (now) {
        var key = JSON.stringify(now);
        if (key === shown) return;
        shown = key;
        recent = now;
        if (folder === null && !search.value.trim()) home();
      }
    };
  }

  Fleet.files = { create: create };
})(window.Fleet);
