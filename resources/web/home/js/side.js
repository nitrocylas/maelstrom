// The panel on the left: favourites and the cloud accounts.
(function (Home) {
  'use strict';

  var dom = window.Fleet.dom, h = dom.h;

  var favourites = document.getElementById('favourites');
  var tip = document.getElementById('plugin-tip');

  function favourite(item) {
    var image = item.thumb && h('img', { src: item.thumb, alt: '', referrerpolicy: 'no-referrer', onerror: function () { image.remove(); } });
    return h('li', null, h('button', { type: 'button', 'class': 'line', title: item.title, onclick: function () { Home.send('home_open_model', { link: item.link }); } },
      h('span', { 'class': 'line-picture' }, image), h('span', { 'class': 'line-main' }, item.title), h('span', { 'class': 'line-side' }, item.site)));
  }

  function noFavourites() {
    return h('li', null, h('button', { type: 'button', 'class': 'line', onclick: function () { Home.openTab('models'); } },
      h('span', { 'class': 'line-main quiet' }, 'None yet. Find some in Models')));
  }

  Home.showFavourites = function (items) {
    dom.replace(favourites, items.length ? items.map(favourite) : noFavourites());
  };

  function Account(id, provider, commands) {
    var self = this;
    this.node = document.getElementById(id);
    this.avatar = h('img', { alt: '', onerror: function () { self.avatar.hidden = true; } });
    this.name = h('span', { 'class': 'line-main' });
    this.button = h('button', { type: 'button', 'class': 'btn btn--quiet', onclick: function () { Home.send(self.user ? commands.logout : commands.login); } });
    dom.replace(this.node, [h('span', { 'class': 'avatar' }, this.avatar),
      h('span', { 'class': 'account-text' }, this.name, h('span', { 'class': 'quiet' }, provider)), this.button]);
    this.show(null);
  }

  // `user` is null when nobody is signed in.
  Account.prototype.show = function (user) {
    this.user = user;
    dom.setText(this.name, user ? user.name : T('not_signed_in', 'Not signed in'));
    dom.setText(this.button, user ? T('log_out', 'Log Out') : T('login', 'Login'));
    this.avatar.hidden = !(user && user.avatar);
    if (user && user.avatar) this.avatar.src = user.avatar;
  };

  var accounts = {
    orca: new Account('account-orca', 'Orca Cloud', { login: 'homepage_orca_login_or_register', logout: 'homepage_orca_logout' }),
    bbl: new Account('account-bambu', 'Bambu Cloud', { login: 'homepage_bambu_login_or_register', logout: 'homepage_bambu_logout' })
  };
  Home.accounts = accounts;

  Home.showProviders = function (providers) {
    Object.keys(accounts).forEach(function (key) { dom.setHidden(accounts[key].node, providers.indexOf(key) < 0); });
    if (providers.indexOf('bbl') < 0) accounts.bbl.show(null);
  };

  Home.showPluginTip = function (missing) {
    dom.setHidden(tip, !missing);
    accounts.bbl.button.disabled = missing; // Bambu's cloud can't be reached without it
    if (!missing || tip.firstChild) return;
    var link = h('a', { href: '#', onclick: function (event) { event.preventDefault(); Home.send('begin_network_plugin_download'); } });
    AppendTemplate(tip, T('plugin_not_detected', 'Bambu Network plug-in not detected. Click <a>here</a> to install it.'), link);
  };
})(window.Home);
