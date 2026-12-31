// The first thing he sees: typing the code from the PC.
(function (Fleet) {
  'use strict';

  var dom = Fleet.dom, h = dom.h;

  function show(root, done) {
    var error = h('p', { 'class': 'form-error', role: 'alert' });
    var code = h('input', { id: 'code', type: 'text', inputmode: 'numeric', autocomplete: 'one-time-code', maxlength: 6, placeholder: '000000',
      oninput: function () { code.value = code.value.replace(/\D/g, ''); go.disabled = code.value.length !== 6; } });
    var go = dom.button('Connect', null, null, 'btn--primary btn--wide');
    go.type = 'submit';
    go.disabled = true;
    dom.replace(root, h('form', { 'class': 'pair-phone', onsubmit: function (e) {
      e.preventDefault();
      go.disabled = true;
      error.textContent = '';
      Fleet.api.pair(code.value).then(done, function (problem) {
        error.textContent = problem.message;
        go.disabled = false;
      });
    } },
      h('h1', null, 'Connect this phone'),
      h('p', { 'class': 'quiet' }, 'In Maelstrom on the PC, open Fleet and press Phone. It shows a code.'),
      h('label', { 'for': 'code' }, 'Code'), code, error, go));
    code.focus();
  }

  Fleet.pair = { show: show };
})(window.Fleet);
