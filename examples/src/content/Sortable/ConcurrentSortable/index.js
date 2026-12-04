// eslint-disable-next-line import/no-unresolved
import {Sortable} from '@shopify/draggable';

const LOG_LIMIT = 12;

function logMessage(logElement, message) {
  const item = document.createElement('li');
  item.className = 'ConcurrentSortableLogItem';
  item.textContent = message;
  logElement.appendChild(item);

  while (logElement.children.length > LOG_LIMIT) {
    logElement.removeChild(logElement.firstChild);
  }
}

export default function ConcurrentSortable() {
  const root = document.getElementById('ConcurrentSortable');
  const containers = document.querySelectorAll(
    '#ConcurrentSortable .ConcurrentSortableList',
  );

  if (!root || containers.length === 0) {
    return false;
  }

  const logElement = root.querySelector('[data-role="log"]');

  const sortable = new Sortable(containers, {
    draggable: '.draggable-source',
    delay: 0,
    distance: 0,
    concurrentTouch: true,
    mirror: {
      constrainDimensions: true,
    },
  });

  sortable.on('sortable:sorted', (event) => {
    const {dragEvent, oldIndex, newIndex} = event;
    const player = dragEvent.sourceContainer.dataset.player;

    logMessage(
      logElement,
      `${dragEvent.sessionId} player=${player} ${oldIndex} -> ${newIndex}`,
    );
  });

  sortable.on('drag:stop', (event) => {
    logMessage(
      logElement,
      `commit ${event.sessionId} source=${event.source.textContent.trim()}`,
    );
  });

  return sortable;
}
