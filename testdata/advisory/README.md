# 固定本地清单与通告夹具

`advisory_test.go` 的 `TestAdvisory` 读取本目录两份固定本地数据，不访问网络、不下载通告、不解析锁文件：

- `manifest.json`：离线安装清单（17 条安装记录，顺序即输出顺序）。
- `advisories.json`：团队审过的依赖漏洞通告（顶层顺序刻意打乱，用于验证按稳定通告编号排序）。

场景覆盖与记录对照：

| 清单记录 | 覆盖要求 |
| --- | --- |
| `REC-01` / `REC-02`（`acme/libnet`，`channel=apt&arch=amd64` 与 `channel=yum&arch=x86_64`，qualifier 顺序/大小写不同） | 同名双渠道；身份只用规范化 type/namespace/name；qualifier 顺序无关 |
| `REC-03`–`REC-07`（`acme/librange` 的 `0.9.0/1.0.0/1.9.9/2.0.0/2.0.1`） | 两个端点各自包含/排除、空端开放、边界值（`[1.0.0,2.0.0)` 与 `(1.0.0,2.0.0]`） |
| `REC-08`–`REC-10`（`acme/libfix` 的 `1.4.9/1.5.0/1.6.0`） | 可选「从该版本起已修复」；修复点含等号；修复只作用于同一规则（`R-FIX-AT-15` 修复时 `R-FIX-AT-16` 仍命中） |
| `REC-11` / `REC-12`（`acme/libmixed`） | 确认命中与信息不足同现；AND 三值逻辑（已知不符合压过缺项）；策略未注册、qualifier 缺失 |
| `REC-13`（无版本，带 `channel=apt`）/ `REC-14`（无版本无 qualifier） | 无版本安装项照样进入结果；纯 qualifier 规则可命中，版本规则留 `version_missing` |
| `REC-15`（`ghost/nothing`） | 独立的 `no_advisory_data` 状态及「不能断言安全」理由 |
| `REC-16`（`acme/libcmp@1.10`） | 两个不同比较器 `numeric`（按数值段）与 `seg-lex`（按文本段）对同一端点给出不同判断；引擎不回退字符串排序 |
| `REC-17`（`acme/libdup`） | 同一通告内同号同内容规则（qualifier 顺序变体）只保留一次；测试另做整体/规则顺序打乱与同号冲突的顺序无关性检查 |

同号冲突（同规则编号、不同内容）在 `advisory_test.go` 内以内存数据构造，断言 `Assess` 在处理任何安装项之前返回 `*AdvisoryDataError`，且交换两条冲突规则的顺序后报告完全一致。
