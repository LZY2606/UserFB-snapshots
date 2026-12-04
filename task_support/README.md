基础检查只运行原有生产源码的正常行为。

在源码根目录安装：

```sh
npm ci --omit=dev --ignore-scripts --cache .task-npm-cache --no-audit --no-fund && npm ci --prefix task_support --ignore-scripts --cache .task-npm-cache --no-audit --no-fund
node task_support/baseline.cjs
```

工具：esbuild 0.27.0、jsdom 26.1.0；playwright-core 1.57.0 可供浏览器检查使用，但不包含浏览器二进制。JSDOM 不提供真实排版或原生滚动证明。浏览器检查需已有 Chrome/Chromium，可用 CHROME_BIN 指定。
