const { createFocusTrap } = require('../../index');

module.exports = () => {
  const panelA = document.getElementById('global-tab-order-panel-a');
  const panelB = document.getElementById('global-tab-order-panel-b');

  const focusTrap = createFocusTrap([panelA, panelB], {
    globalTabOrder: true,
    onActivate: () => {
      panelA.classList.add('is-active');
      panelB.classList.add('is-active');
    },
    onDeactivate: () => {
      panelA.classList.remove('is-active');
      panelB.classList.remove('is-active');
    },
  });

  document
    .getElementById('activate-global-tab-order')
    .addEventListener('click', focusTrap.activate);
  document
    .getElementById('deactivate-global-tab-order')
    .addEventListener('click', focusTrap.deactivate);
};
