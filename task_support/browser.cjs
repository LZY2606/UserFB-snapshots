'use strict';
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const assert = require('node:assert/strict');
const { pathToFileURL } = require('node:url');
exports.browser = async function browser(html, marker) {
  assert(typeof marker==='string' && /^[A-Z_]+$/.test(marker), 'invalid marker');
  const file = path.resolve(html);
  assert(fs.statSync(file).isFile(), 'browser page missing');
  const choices = [process.env.CHROME_BIN,
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/usr/bin/chromium', '/usr/bin/chromium-browser', '/usr/bin/google-chrome'].filter(Boolean);
  const executable = choices.find(p => fs.existsSync(p));
  assert(executable, 'set CHROME_BIN to Chrome/Chromium');
  const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'form-browser-'));
  try {
    const result = spawnSync(executable, ['--headless=new', '--single-process', '--no-zygote',
      '--no-sandbox', '--disable-gpu', '--no-first-run', '--no-default-browser-check',
      '--disable-background-networking', '--allow-file-access-from-files',
      '--user-data-dir='+profile, '--virtual-time-budget=6000', '--dump-dom', pathToFileURL(file).href],
      { encoding:'utf8', timeout:30000, maxBuffer:4*1024*1024 });
    assert.equal(result.status, 0, 'browser failed: '+JSON.stringify({error:result.error?.message,signal:result.signal,stderr:result.stderr}));
    const match = result.stdout.match(/<pre id="result">([^<]*)<\/pre>/);
    assert(match, 'browser page has no result element');
    assert(match[1].startsWith(marker+' '), 'browser assertions did not finish: '+match[1]);
    return match[1];
  } finally { fs.rmSync(profile, {recursive:true, force:true}); }
};
