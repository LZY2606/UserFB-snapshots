import {browser} from './browser.mjs';
import {run,validate} from './groups.mjs';
const target=await import('./target.test.mjs');validate(target);
const b=await browser();try{await run(target,b)}finally{await b.close()}
