.PHONY: run build test checks sim e2e jscheck all clean

# 本地双面菜单同步模拟器
GO ?= go
NODE ?= node
ADDR ?= 127.0.0.1:8787

run: ## 启动 Go 中继 + 静态页面（浏览器打开 http://$(ADDR)/）
	$(GO) run . -addr $(ADDR)

build: ## 编译二进制到 bin/menusim
	mkdir -p bin
	$(GO) build -o bin/menusim .

test: ## Go 单元/接线/场景测试（不依赖端口绑定）
	GOTELEMETRY=off $(GO) test ./...

checks: ## 任务规定的检查入口（test/checks.mjs 三组真实实现断言）
	$(NODE) task_support/run-checks.mjs

inputs: ## 校验 materials 输入完整性
	$(NODE) task_support/check-inputs.mjs

sim: ## 无端口进程内五剧本模拟（真实 JS 核心 + 剧本）
	$(NODE) test/scenario-sim.mjs

e2e: ## 构建并启动真实 Go 服务，HTTP+SSE 跑五剧本
	$(NODE) test/e2e.mjs

jscheck: ## 所有 JS/MJS 语法检查
	$(NODE) --check web/assets/menu-sync.js
	$(NODE) --check web/assets/document-model.js
	$(NODE) --check web/assets/commands.js
	$(NODE) --check web/assets/scenarios.js
	$(NODE) --check web/assets/actors.js
	$(NODE) --check web/assets/api.js
	$(NODE) --check web/assets/document.js
	$(NODE) --check web/assets/menu.js
	$(NODE) --check web/assets/control.js
	$(NODE) --check test/checks.mjs
	$(NODE) --check test/e2e.mjs
	$(NODE) --check test/scenario-sim.mjs

all: inputs jscheck checks test sim ## 全部本地验证
	@echo "ALL_CHECKS_DONE"

clean:
	rm -rf bin
