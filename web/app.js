// app.js — 浏览器入口：拉取 Go 提供的手册清单，装配 ReaderApp。
// 所有搜索/高亮逻辑在 ./search-core.mjs 与 ./dom-search.mjs、./reader.mjs 中，
// 均为浏览器原生 API，不依赖任何搜索库。
import { ReaderApp } from './reader.mjs';

const $ = (id) => document.getElementById(id);

async function fetchManuals() {
  try {
    const response = await fetch('/api/manuals', { headers: { Accept: 'application/json' } });
    if (!response.ok) throw new Error(`/api/manuals HTTP ${response.status}`);
    const data = await response.json();
    return Array.isArray(data) ? data : [];
  } catch (error) {
    console.error('[manual-reader] 读取手册清单失败：', error);
    return [];
  }
}

async function boot() {
  const manuals = await fetchManuals();
  const app = new ReaderApp({
    root: $('article'),
    input: $('search-input'),
    clearBtn: $('search-clear'),
    list: $('result-list'),
    count: $('result-count'),
    status: $('status-bar'),
    stats: $('scan-stats'),
    nav: $('doc-nav'),
    docTitle: $('doc-title'),
    toggleHiddenBtn: $('toggle-hidden'),
    editBtn: $('toggle-edit'),
    reloadBtn: $('reload-doc'),
    prevBtn: $('prev-result'),
    nextBtn: $('next-result'),
    manuals,
    fetchImpl: (url, init) => fetch(url, init),
  });
  // 便于在浏览器控制台或自动化检查中观察真实状态。
  window.readerApp = app;
  app.init();
}

boot();
