export default async function ({Sortable, check, assert}) {
  const list = document.createElement('ul');
  list.innerHTML = Array.from({length: 18}, (_, i) => '<li data-id="' + i + '">Card ' + i + '</li>').join('');
  document.body.append(list);
  let selected = 0, deselected = 0;
  const instance = new Sortable(list, {multiDrag: true, forceFallback: true, animation: 0, onSelect: () => selected++, onDeselect: () => deselected++});
  const event = (type, element, x, y) => element.dispatchEvent(new PointerEvent(type, {bubbles: true, cancelable: true, pointerId: 1, pointerType: 'touch', isPrimary: true, button: 0, clientX: x, clientY: y}));
  const item = list.children[1];
  const rect = item.getBoundingClientRect();
  const x = rect.x + 10, y = rect.y + 10;
  event('pointerdown', item, x, y); event('pointerup', item, x, y);
  check('baseline', item.classList.contains('sortable-selected') && selected === 1);
  event('pointerdown', item, x, y); event('pointerup', item, x, y);
  check('baseline', !item.classList.contains('sortable-selected') && deselected === 1);
  Sortable.utils.select(list.children[0]); Sortable.utils.select(list.children[2]);
  check('baseline', list.querySelectorAll('.sortable-selected').length === 2);
  instance.sort(['2', '0', '1', ...Array.from({length: 15}, (_, i) => String(i + 3))]);
  check('baseline', instance.toArray().slice(0, 3).join(',') === '2,0,1');
  list.scrollTop = 80;
  check('baseline', list.scrollTop === 80 && list.scrollHeight > list.clientHeight);
  instance.destroy(); list.remove();
}
