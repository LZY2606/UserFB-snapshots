// Serves the repo root so the demo page can import the Sortable sources.
// Usage: node demo/serve.mjs   (then open the printed URL)
import { serve } from '../task_support/server.mjs';

const { origin } = await serve(process.cwd());
console.log('Serving ' + process.cwd());
console.log('Open ' + origin + '/demo/touch-intent.html');
