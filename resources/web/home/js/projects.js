// The projects he opened last, each on a small bed. They open in a tab of their own.
(function (Home) {
  'use strict';

  var dom = window.Fleet.dom, h = dom.h;

  var area = document.getElementById('recent');
  var strip = document.getElementById('strip');

  function when(seconds) {
    var then = new Date(seconds * 1000), today = new Date(), yesterday = new Date();
    yesterday.setDate(today.getDate() - 1);
    if (then.toDateString() === today.toDateString()) return 'Today';
    if (then.toDateString() === yesterday.toDateString()) return 'Yesterday';
    return then.toLocaleDateString([], { month: 'short', day: 'numeric', year: then.getFullYear() === today.getFullYear() ? undefined : 'numeric' });
  }

  function picture(project) {
    if (project.picture) {
      var scene = new Home.Scene();
      scene.show(project.picture);
      return scene.node;
    }
    return project.thumbnail && h('img', { src: project.thumbnail, alt: '' });
  }

  function folderButton(onclick) {
    var label = T('show_in_folder', 'Show in folder');
    var icon = dom.svg('svg', { viewBox: '0 0 24 24', 'class': 'icon', 'aria-hidden': 'true' });
    icon.appendChild(dom.svg('path', { d: 'M3 18.5v-13h6l2 2.5h10v10.5z' }));
    return h('button', { type: 'button', 'class': 'btn btn--icon', 'aria-label': label, title: label, onclick: onclick }, icon);
  }

  function card(project) {
    function does(command) { return function () { Home.send(command, { data: { path: project.path } }); }; }
    return h('div', { 'class': 'project' + (project.missing ? ' project--missing' : '') },
      h('button', { type: 'button', 'class': 'project-open', title: project.path, disabled: project.missing, onclick: does('homepage_open_recentfile') },
        h('span', { 'class': 'project-picture' }, picture(project)),
        h('strong', null, project.name),
        h('span', { 'class': 'quiet' }, project.missing ? 'The file is gone' : when(project.time))),
      h('div', { 'class': 'project-tools' },
        !project.missing && folderButton(does('homepage_explore_recentfile')),
        dom.iconButton(T('remove', 'Remove'), 'close', does('homepage_delete_recentfile'))));
  }

  Home.showProjects = function (projects) {
    dom.setHidden(area, !projects.length);
    dom.replace(strip, projects.map(card));
  };

  document.getElementById('clear-recent').addEventListener('click', function () { Home.send('homepage_delete_all_recentfile'); });

  // A normal mouse has no sideways wheel.
  strip.addEventListener('wheel', function (event) {
    if (event.ctrlKey || event.deltaX || strip.scrollWidth <= strip.clientWidth) return;
    strip.scrollLeft += event.deltaY;
    event.preventDefault();
  }, { passive: false });
})(window.Home);
