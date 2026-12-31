// Letting his phone in: on or off, the address and code to type into the app, and which phones are paired.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h;
  var ASK_EVERY_MS = 1500; // he types the code on the phone, and this window should notice

  var dialog = null, body, foot, timer = null, drawn = null, hadCode = false;

  function open() {
    if (dialog) return;
    drawn = null;
    hadCode = false;
    body = h('div', { 'class': 'dialog-body phone' }, h('p', { 'class': 'plain' }, 'Asking'));
    foot = h('div', { 'class': 'dialog-foot' });
    dialog = h('dialog', { 'class': 'dialog', 'aria-labelledby': 'phone-title' },
      h('header', { 'class': 'dialog-head' }, h('h2', { id: 'phone-title' }, 'Phone'),
        dom.iconButton('Close', 'close', function () { dialog.close(); }, 'btn--quiet')), body, foot);
    dialog.addEventListener('close', function () {
      clearInterval(timer);
      Fleet.bridge.post({ type: 'phone.code', value: false }); // nobody sees it any more, so it stops counting
      dialog.remove();
      dialog = null;
    });
    document.body.appendChild(dialog);
    dialog.showModal();
    ask();
    timer = setInterval(ask, ASK_EVERY_MS);
  }

  function ask() { Fleet.bridge.post({ type: 'phone.get' }); }

  function onState(state) {
    if (!dialog) return;
    var key = JSON.stringify(state);
    if (key === drawn) return;
    drawn = key;
    var paired = hadCode && !state.code;
    hadCode = !!state.code;
    dom.replace(foot, [
      state.on && dom.button('Turn off', null, function () { Fleet.bridge.post({ type: 'phone.set', value: false }); }, 'btn--quiet push'),
      state.on ? !state.code && dom.button('Pair a phone', 'plus', function () { Fleet.bridge.post({ type: 'phone.code', value: true }); }, 'btn--primary')
        : dom.button('Turn on', 'phone', function () { Fleet.bridge.post({ type: 'phone.set', value: true }); }, 'btn--primary')]);
    dom.replace(body, [
      h('p', { 'class': 'plain' }, 'See and run your printers from the Maelstrom app on your phone. This PC has to be on with Maelstrom open. Only devices signed in to your own Tailscale can reach it.'),
      state.error && h('p', { 'class': 'warn' }, dom.icon('alert'), state.error),
      state.busy && h('p', { role: 'status' }, 'Setting up Tailscale'),
      state.on && state.address && h('dl', { 'class': 'phone-codes' }, h('dt', null, 'Address'), h('dd', null, state.address),
        state.code && [h('dt', null, 'Code'), h('dd', { 'class': 'phone-code' }, state.code)]),
      state.code && h('p', { 'class': 'quiet' }, 'Type both into the app. The code lasts ten minutes and only while this window is open.'),
      paired && h('p', { role: 'status' }, 'Done. The phone can be used now.'),
      state.phones.length > 0 && [h('h3', null, 'Paired phones'), h('ul', { 'class': 'queue' }, state.phones.map(function (phone) {
        return h('li', null, h('span', { 'class': 'queue-job' }, phone.name, h('span', { 'class': 'quiet' }, 'Since ' + new Date(phone.paired * 1000).toLocaleDateString())),
          dom.button('Remove', null, function () { Fleet.bridge.post({ type: 'phone.forget', phone: phone.id }); }));
      }))]]);
  }

  Fleet.phone = { open: open, onState: onState };
})(window.Fleet);
