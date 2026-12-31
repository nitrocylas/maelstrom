// Talks to the app (WebViewPanel and HomeFeed) and hands what comes in to the parts of the page.
(function (Home) {
  'use strict';

  var WX_CHECK_MS = 50;       // the app registers window.wx a moment after the page starts
  var READY_REPEAT_MS = 2000; // in case it got lost on the way
  var MAX_READY = 5;
  var WIKI = 'https://orcaslicer.com/wiki';

  var answered = false;

  Home.send = function (command, more) {
    var message = Object.assign({ sequence_id: Math.round(Date.now() / 1000), command: command }, more);
    if (window.wx) window.wx.postMessage(JSON.stringify(message));
  };
  // With a printer it is Device that opens, on that one.
  Home.openTab = function (tab, printer) { Home.send('homepage_open_tab', { tab: tab, printer: printer || '' }); };

  var handlers = {
    home_printers: function (m) { answered = true; Home.showPrinters(m.printers); },
    home_projects: function (m) { Home.showProjects(m.projects); },
    home_favourites: function (m) { Home.showFavourites(m.favourites); },
    orca_userlogin: function (m) { Home.accounts.orca.show(m.data); },
    orca_useroffline: function () { Home.accounts.orca.show(null); },
    studio_bambu_userlogin: function (m) { Home.accounts.bbl.show(m.data); },
    studio_bambu_useroffline: function () { Home.accounts.bbl.show(null); },
    cloud_providers_info: function (m) { Home.showProviders((m.data && m.data.providers) || []); },
    network_plugin_installtip: function (m) { Home.showPluginTip(Number(m.show) === 1); }
  };

  // The app calls these three by name.
  window.postMessage = function (message) {
    var handler = message && handlers[message.command];
    if (handler) handler(message);
  };
  window.SetCloudMode = function (on) { document.body.classList.toggle('cloud-mode', on); };
  window.SetLoginPanelVisibility = function () {}; // the accounts come and go with cloud_providers_info

  function click(id, fn) { document.getElementById(id).addEventListener('click', fn); }
  click('new-project', function () { Home.send('homepage_newproject'); });
  click('open-project', function () { Home.send('homepage_openproject'); });
  click('open-wiki', function () { Home.send('common_openurl', { url: WIKI }); });
  click('open-cloud', function () { window.SetCloudMode(true); Home.send('homepage_open_cloud'); });
  click('leave-cloud', function () { window.SetCloudMode(false); Home.send('homepage_close_cloud'); });

  // The app's shortcuts should work here too, and none of the browser's own.
  document.addEventListener('keydown', function (event) {
    if (event.key === 'F5') event.preventDefault();
    if (!(event.ctrlKey || event.metaKey) || event.key === 'Control' || event.key === 'Meta') return;
    event.preventDefault();
    Home.send('get_web_shortcut', { key_event: { key: event.keyCode, ctrl: event.ctrlKey, shift: event.shiftKey, cmd: event.metaKey } });
  });
  window.addEventListener('wheel', function (event) { if (event.ctrlKey) event.preventDefault(); }, { passive: false });
  document.addEventListener('contextmenu', function (event) { event.preventDefault(); });

  TranslatePage();
  (function sayReady(times, lastAsked) {
    if (answered || times >= MAX_READY) return;
    if (window.wx && Date.now() - lastAsked > READY_REPEAT_MS) {
      if (!times) { Home.send('get_login_info'); Home.send('get_bambu_login_info'); }
      Home.send('home_ready');
      times++;
      lastAsked = Date.now();
    }
    setTimeout(sayReady, WX_CHECK_MS, times, lastAsked);
  })(0, 0);
})(window.Home);
