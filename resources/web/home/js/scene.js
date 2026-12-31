// A print bed with something on it. The app sends the parts as a picture and the bed as lines, so the
// bed can have the theme's colours and the two still fit together.
window.Home = window.Home || {};

(function (Home) {
  'use strict';

  var svg = window.Fleet.dom.svg;

  // PLATE_PICTURE_WIDTH and _HEIGHT in PlatePicture.hpp
  var WIDTH = 640, HEIGHT = 480;
  var FADE_MS = 600; // grow-in in home.css

  function point(x, y) { return (x * WIDTH).toFixed(1) + ' ' + (y * HEIGHT).toFixed(1); }

  function path(lines) {
    return lines.map(function (l) { return 'M' + point(l[0], l[1]) + 'L' + point(l[2], l[3]); }).join('');
  }

  function Scene() {
    this.node = svg('svg', { 'class': 'scene', viewBox: '0 0 ' + WIDTH + ' ' + HEIGHT, 'aria-hidden': 'true' });
    this.plate = svg('polygon', { 'class': 'scene-plate' });
    this.fine = svg('path', { 'class': 'scene-fine' });
    this.strong = svg('path', { 'class': 'scene-strong' });
    this.ghost = svg('image', { 'class': 'scene-ghost', width: WIDTH, height: HEIGHT });
    this.parts = svg('g');
    [this.plate, this.fine, this.strong, this.ghost, this.parts].forEach(function (part) { this.node.appendChild(part); }, this);
    this.bedKey = '';
    this.now = '';
  }

  // `picture` may be null, the bed is empty then.
  Scene.prototype.show = function (picture, bed) {
    this.drawBed(picture ? picture.bed : bed);
    var full = picture ? picture.full : '', now = picture ? picture.now : '';
    // With everything printed there is nothing left to hint at.
    var ghost = full !== now ? full : '';
    if (ghost) this.ghost.setAttribute('href', ghost); else this.ghost.removeAttribute('href');
    if (now !== this.now) this.swap(now);
  };

  Scene.prototype.drawBed = function (bed) {
    var key = JSON.stringify(bed);
    if (key === this.bedKey) return;
    this.bedKey = key;
    this.plate.setAttribute('points', bed.edge.map(function (l) { return point(l[0], l[1]); }).join(' '));
    this.fine.setAttribute('d', path(bed.fine));
    this.strong.setAttribute('d', path(bed.strong));
  };

  // The next height fades in over the last one, which looks like it grows.
  Scene.prototype.swap = function (url) {
    var parts = this.parts, old = Array.from(parts.children), first = !this.now;
    this.now = url;
    if (!url) { parts.textContent = ''; return; }
    var image = svg('image', { width: WIDTH, height: HEIGHT, href: url });
    if (!first) image.setAttribute('class', 'scene-grows');
    image.addEventListener('load', function () {
      setTimeout(function () { old.forEach(function (node) { node.remove(); }); }, first ? 0 : FADE_MS);
    });
    parts.appendChild(image);
  };

  Home.Scene = Scene;
})(window.Home);
