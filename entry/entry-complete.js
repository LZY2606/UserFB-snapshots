import Sortable from './entry-defaults.js';
import Swap from '../plugins/Swap';
import MultiDrag from '../plugins/MultiDrag';
import TouchIntent from '../plugins/TouchIntent';

Sortable.mount(new Swap());
Sortable.mount(new MultiDrag());
Sortable.mount(new TouchIntent());

export default Sortable;
