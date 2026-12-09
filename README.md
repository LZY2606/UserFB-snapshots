# htmlparser2 (source tree)

Streaming HTML/XML tokenizer and parser from
[fb55/htmlparser2](https://github.com/fb55/htmlparser2), version 12.0.0.
The sources under `src/` run directly on Node.js (≥ 23.6) with built-in
type stripping; no compile step is needed.

The only runtime dependency, `entities` 9.0.0 (BSD-2-Clause), is vendored
under `vendor/entities`. Link it once before running anything:

```sh
npm run setup
```

`scripts/split-replay.ts` replays the pages in `fixtures/` as one document
and as random chunks and prints whether the callback sequences match, along
with throughput:

```sh
node scripts/split-replay.ts                 # defaults: 30 seeds, chunks of 1..32 chars
node scripts/split-replay.ts --seeds 50 --max-chunk 8 fixtures/admin-page.html
node scripts/split-replay.ts --pause         # pause on closing tags, write two more chunks, then resume
```

## Usage

```js
import { Parser } from "./src/Parser.ts";

const parser = new Parser({
    onopentag(name, attributes) {},
    ontext(text) {},
    oncomment(data) {},
});
parser.write("<p>Hello <!-- note");
parser.write(" -->world</p>");
parser.end();
```
