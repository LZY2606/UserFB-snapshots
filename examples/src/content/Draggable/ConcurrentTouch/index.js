// eslint-disable-next-line import/no-unresolved
import {Draggable} from '@shopify/draggable';

const LOG_LIMIT = 12;

function logMessage(logElement, message) {
  const item = document.createElement('li');
  item.className = 'ConcurrentTouchLogItem';
  item.textContent = message;
  logElement.appendChild(item);

  while (logElement.children.length > LOG_LIMIT) {
    logElement.removeChild(logElement.firstChild);
  }
}

export default function ConcurrentTouch() {
  const root = document.getElementById('ConcurrentTouch');
  const containers = document.querySelectorAll(
    '#ConcurrentTouch .ConcurrentTouchList',
  );

  if (!root || containers.length === 0) {
    return false;
  }

  const logElement = root.querySelector('[data-role="log"]');

  const draggable = new Draggable(containers, {
    draggable: '.draggable-source',
    delay: 0,
    distance: 0,
    concurrentTouch: true,
    mirror: {
      constrainDimensions: true,
    },
  });

  draggable.on('drag:start', (event) => {
    logMessage(
      logElement,
      `start  ${event.sessionId}  source=${event.originalSource.dataset.label}`,
    );
  });

  draggable.on('drag:over:container', (event) => {
    logMessage(
      logElement,
      `over   ${event.sessionId}  container=${event.overContainer.dataset.container}`,
    );
  });

  draggable.on('drag:stop', (event) => {
    logMessage(
      logElement,
      `stop   ${event.sessionId}  source=${event.originalSource.dataset.label}`,
    );
  });

  return draggable;
}
