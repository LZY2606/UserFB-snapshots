/* Demo controller for the linkify-element two-mode showcase.
 * The library is loaded as a classic IIFE bundle (demo/vendor/linkify-element.bundle.js)
 * so the page works from file:// without a dev server. */
(function () {
	'use strict';

	const lib = window.LinkifyElement || {};
	const linkifyElement = lib.default || lib;
	const cross = lib.linkifyElementCross || (lib.default && lib.default.cross) || lib.cross;

	const host = document.getElementById('sample-host');
	const template = document.getElementById('sample-template');
	const statusEl = document.getElementById('status');
	const listEl = document.getElementById('link-list');
	const domView = document.getElementById('dom-view');

	const btnNode = document.getElementById('btn-node');
	const btnCross = document.getElementById('btn-cross');
	const btnUndo = document.getElementById('btn-undo');
	const btnReset = document.getElementById('btn-reset');
	const btnDom = document.getElementById('btn-dom-snapshot');

	const OPTIONS = {
		className: 'demo-link',
		target: '_blank',
		rel: 'noopener noreferrer',
	};

	let handle = null;
	let strongHits = 0;

	function setStatus(message, kind) {
		statusEl.textContent = message;
		statusEl.className = 'status' + (kind ? ' status-' + kind : '');
	}

	function refreshDomSnapshot() {
		if (domView) {
			domView.textContent = host.innerHTML;
		}
	}

	function setActiveMode(mode) {
		btnNode.setAttribute('aria-pressed', String(mode === 'node'));
		btnCross.setAttribute('aria-pressed', String(mode === 'cross'));
		btnNode.classList.toggle('btn-active', mode === 'node');
		btnCross.classList.toggle('btn-active', mode === 'cross');
		host.dataset.mode = mode || 'pristine';
	}

	function renderLinkList(links) {
		listEl.innerHTML = '';
		if (!links || links.length === 0) {
			const empty = document.createElement('li');
			empty.className = 'link-empty';
			empty.textContent = '没有链接';
			listEl.appendChild(empty);
			return;
		}

		links.forEach((item) => {
			const li = document.createElement('li');
			li.className = 'link-item';

			const type = document.createElement('span');
			type.className = 'link-type link-type-' + (item.type || 'url');
			type.textContent = item.type || 'link';

			const href = document.createElement('code');
			href.className = 'link-href';
			href.textContent = item.href;

			li.appendChild(type);
			li.appendChild(href);
			listEl.appendChild(li);
		});
	}

	/** Clone the pristine template and re-attach the demo listeners. */
	function resetSample() {
		handle = null;
		strongHits = 0;
		host.textContent = '';
		host.appendChild(template.content.cloneNode(true));

		const counter = host.querySelector('#strong-hits');
		if (counter) {
			counter.textContent = '0';
		}

		// The strong elements carry the demo's own listeners; the cross mode
		// must move the same objects and keep these handlers working.
		host.querySelectorAll('.format-strong').forEach((el) => {
			el.addEventListener('click', () => {
				strongHits += 1;
				const count = host.querySelector('#strong-hits');
				if (count) {
					count.textContent = String(strongHits);
				}
				setStatus(
					`捕获到 <strong> 元素点击（第 ${strongHits} 次）：` +
						'该元素对象与 addEventListener 注册的监听器在跨节点链接化和 undo 后都保留。',
					'listener',
				);
			});
		});

		renderLinkList(null);
		btnUndo.disabled = true;
		setActiveMode(null);
		refreshDomSnapshot();
	}

	function runNodeMode() {
		resetSample();
		setActiveMode('node');
		linkifyElement(host, OPTIONS, document);

		const anchors = Array.prototype.slice.call(host.querySelectorAll('a'));
		renderLinkList(
			anchors.map((anchor) => ({
				type: 'node',
				href: anchor.getAttribute('href') || anchor.textContent || '',
			})),
		);

		setStatus(
			`模式一（逐文本节点）已运行：得到 ${anchors.length} 个锚点。` +
				'每个文本节点独立识别，被 strong/em 拆开的网址不会拼接——' +
				'例如开头的 https://exa 会被当成一个片段链接，而不是完整的 https://example.org/path。',
			'node',
		);
		btnUndo.disabled = true;
		refreshDomSnapshot();
	}

	function runCrossMode() {
		resetSample();
		setActiveMode('cross');

		handle = cross(host, OPTIONS, document);
		renderLinkList(handle.links);

		setStatus(
			`模式二（跨内联节点）已运行：拼接普通内联节点文本后识别出 ${handle.links.length} 个链接，` +
				'被 strong/em 拆开的网址已还原为完整链接，原内联元素对象与事件监听保留。' +
				'点击“撤销 Cross”可恢复原始结构。',
			'cross',
		);
		btnUndo.disabled = handle.links.length === 0;
		refreshDomSnapshot();
	}

	function undoCross() {
		if (!handle) {
			return;
		}
		const count = handle.links.length;
		handle.undo();
		handle = null;
		btnUndo.disabled = true;
		renderLinkList(null);
		setStatus(`已撤销 Cross 运行：移除了本次创建的 ${count} 个锚点，原始文本节点次序与 strong/em 对象已恢复。`, 'undo');
		refreshDomSnapshot();
	}

	btnNode.addEventListener('click', runNodeMode);
	btnCross.addEventListener('click', runCrossMode);
	btnUndo.addEventListener('click', undoCross);
	btnReset.addEventListener('click', () => {
		resetSample();
		setStatus('示例已重置为原始富文本；选择任一模式重新运行。', 'pristine');
	});
	if (btnDom) {
		btnDom.addEventListener('click', refreshDomSnapshot);
	}

	if (typeof cross !== 'function' || typeof linkifyElement !== 'function') {
		setStatus('未能加载 linkify-element 打包文件，请先构建 demo/vendor/linkify-element.bundle.js。', 'error');
	} else {
		// Show the new mode immediately so the feature is visible on open.
		runCrossMode();
	}
})();
