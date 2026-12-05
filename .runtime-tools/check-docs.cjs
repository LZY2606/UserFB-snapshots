const fs = require('fs');
const path = require('path');
const esbuild = require(path.join(process.cwd(), '.runtime-tools/node_modules/esbuild'));

const njk = fs.readFileSync(path.join(process.cwd(), 'doc_src/pages/plugins/virtual_scroll.njk'), 'utf8');

function extractSet(name) {
	const start = njk.indexOf(`{% set ${name} %}`);
	if (start < 0) throw new Error(`set block ${name} not found`);
	const bodyStart = njk.indexOf('%}', start) + 2;
	const end = njk.indexOf('{% endset %}', bodyStart);
	if (end < 0) throw new Error(`endset for ${name} not found`);
	return njk.slice(bodyStart, end);
}

for (const name of ['script', 'local_script']) {
	const code = extractSet(name);
	try {
		esbuild.transformSync(code, { loader: 'js', target: 'es2018' });
		console.log(`OK: ${name} (${code.length} chars) parses`);
	} catch (e) {
		console.error(`SYNTAX ERROR in ${name}:`, e.message);
		process.exit(1);
	}
}

// Rough Nunjucks tag balance check
const opens = (njk.match(/{%/g) || []).length;
const closes = (njk.match(/%}/g) || []).length;
console.log('nunjucks tag delimiters:', opens, '{% vs', closes, '%}');
const setCount = (njk.match(/{% set /g) || []).length;
const endsetCount = (njk.match(/{% endset %}/g) || []).length;
console.log('set blocks:', setCount, 'endset:', endsetCount);
