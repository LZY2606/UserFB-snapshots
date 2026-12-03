# 在线换钥与并行请求共享（rotation）

本文件说明 `Session` 在不停止服务的情况下更换密钥时的 Cookie 兼容行为、
`TokenCodec` 扩展点，以及同一批并行页面请求之间“只读换钥工作共享组”的
生命周期。基础用法见 `README.md`；原始 secretbox 令牌格式保持不变。

## 1. 在线发布新密钥代

```go
s := sessions.New(primaryKey)          // 每个 key 恰好 32 字节
s.Lifetime = 30 * time.Minute
s.Codec = &myCountingCodec{}            // 可选；nil 使用 SecretboxCodec

// 运行期间发布新一代：newPrimary 成为之后所有新 Cookie 的主钥；
// oldKeys 仅用于继续读取旧代签发的 Cookie。
err := s.RotateKeys(newPrimary, oldPrimary /*, moreOldKeys... */)
```

- `RotateKeys(primary []byte, oldKeys ...[]byte) error` 要求**每个** key
  都恰好 32 字节；任一不合规则返回错误，且**不改变已发布状态**（先全部
  校验、复制，再原子替换当前代快照）。
- 发布时复制全部输入字节（主钥与所有旧钥）。调用方在 `RotateKeys` 返回后
  修改或复用自己的切片，不会影响服务。
- 每次成功调用都形成一个新的**代（generation）**，代 id 单调递增；失败的
  调用不产生新代。
- `RotateKeys` 只短暂持有代快照锁来替换不可变快照，**不等待**任何在途的
  认证或加密任务；被阻塞的 codec 包装器不会拖住换钥。

`New(key, oldKeys...)` 的静态旧钥能力保持不变，旧 Cookie 可直接读取；
在线轮换则统一走 `RotateKeys`。

## 2. Cookie 的兼容行为

默认编解码器是导出的 `SecretboxCodec`，继续使用原有
`nacl/secretbox` 格式：24 字节随机 nonce 前缀 + secretbox 密封盒，
`base64.RawURLEncoding` 编码。因此：

- 旧版本签发的 Cookie 无需迁移即可被读取；`RotateKeys` 时把旧主钥作为
  `oldKeys` 传入，旧 Cookie 仍能认证。
- **只读请求**若认证命中的钥不是“登记 `Set-Cookie` 那一刻”最新代的主钥，
  中间件会用最新主钥重新加密同一份 gob 明文并重新下发 Cookie：
  - 保留原 `Data`（重新密封的是同一份缓存明文字节）；
  - 保留**绝对 Expiry**，不做会话续期；
  - 保留 `Path / Domain / Secure / HttpOnly / SameSite` 等 Cookie 属性；
  - 每个响应按原 Expiry 自行计算剩余 `MaxAge`（沿用原来的向上取整公式），
    `Expires` 仍为 `Expiry.Unix()+1`。
- 若读取时命中的就是进入 `Enable` 时快照的主钥，但到提交登记时主钥已经
  因轮换而改变，同样按上述规则换钥。
- 若换钥时**撤掉了旧钥**（`RotateKeys(newPrimary)` 不传旧钥），旧 Cookie
  无法通过认证；未知、损坏、伪造或已过期的 Cookie 一律沿既有规则得到
  **空会话**：业务 handler 照常完整执行、返回自己的内容，中间件不把它们
  当成应用错误，也不会提前返回成功内容。
- 业务 `Put / Pop / Remove` 后的请求始终**独立编码本请求自己的 cache**，
  并在登记时按最新代检查；`Destroy` 仍发送原有的删除 Cookie
  （`session=; Max-Age=0; Expires=1970-01-01...`）。

## 3. TokenCodec 接口

```go
type TokenCodec interface {
    // Open 认证并解密 token，返回 gob 缓存明文和命中钥在 keys 中的下标。
    Open(token string, keys [][32]byte) ([]byte, int, error)
    // Seal 用单个 key 加密明文，返回可放入 Cookie 的令牌字符串。
    Seal(plain []byte, key [32]byte) (string, error)
}
```

- `sessions.SecretboxCodec{}` 是默认实现；`Session.Codec` 为 `nil` 时使用
  它。`Codec` 应在开始处理请求前配置好；运行期间只有 `RotateKeys` 改变
  密钥状态。
- 测试/演示中的计数与阻塞包装器应**委托真实的 `SecretboxCodec`**，而不是
  用永远成功的假解码器代替。`task_support/target_test.go` 的 `testCodec`
  和 `cmd/rotation-demo` 的 `countingCodec` 都是这种包装器。
- 传给 codec 的钥数组是内部代快照的**私有副本**；传给 `Seal` 的明文字节
  也是副本（共享明文只读）。codec 实现无法通过入参别名修改 Session 的
  内部共享状态。

## 4. 共享组（read group）生命周期

为了把“同一个浏览器打开页面时一批带相同 Cookie 的并行请求”的认证和只读
换钥工作合并，共享范围被严格限定在四个轴完全相同的请求之间：

1. 同一个 `*Session` 实例（注册表挂在 Session 上）；
2. 完全相同的 session Cookie **字符串**（令牌值）；
3. 进入最外层 `Enable` 时取得的同一个**读取代快照**（代 id）；
4. 上述三者由该 Session 内的组注册表管理。

生命周期：

1. 组内第一个请求在最外层 `Enable` 入口取代快照，然后创建组记录并作为
   leader 执行**唯一一次** `Codec.Open`，得到共享的明文字节和实际命中的
   钥位置（命中下标）。注册表锁不会在 codec 调用期间持有。
2. 此后进入的同组请求（即使 leader 已经解密完成、正在业务 handler 中）
   在注册表中找到该组，引用计数加一，等待认证完成后直接复用这份只读
   明文与命中位置——**不再调用 Open**，也不能借用其他代已经认证成功的
   结果。
3. 每个请求都用共享明文**各自 gob 解码出独立的 `cache`**，因此 `Data` map
   以及 map 内的 `[]byte` 等值都是互不共享的新分配；一个请求修改自己解码
   出的字节切片或 map 不会影响同组其他请求。
4. 组内未修改的只读请求在同一写入代只进行**一次** `Codec.Seal`（由组内
   的 seal job 合并），所以这批响应得到**完全相同的 Cookie 值**；每个响应
   再用自己的 recorder/ResponseWriter 构造 Cookie 并计算自己的剩余
   MaxAge。
5. 每个请求在整个 `Enable` 结束（提交与缓冲正文刷写完成）后离开组；
   引用计数归零的最后一个成员把组记录从注册表删除。之后相同 Cookie 的
   请求会创建新组并**重新认证**。
6. 不同 Cookie、不同 Session、不同代的组永不合并。

错误与竞争：

- Open/解码/编码错误只通过该请求自己的 `ErrorHandler` 影响对应请求；业务
  handler 在加载失败时不会执行。失败的组随最后一个成员离开而释放，失败
  结果不会永久缓存，重试会重新认证。
- 组内协调用的锁只保护引用计数与 seal job 表，**不会在 Open/Seal 阻塞
  期间持有**，因此一个组的慢速/阻塞 codec 不会锁住其他组，也不会阻塞
  `RotateKeys`。
- 若共享加密进行到一半时发布了新代：旧代产生的令牌在登记前会发现写入代
  已前进，**旧加密结果绝不写入响应头**，而是按最新代重新合并加密（同组
  在新代上仍只加密一次）。判定点是**调用 `Set-Cookie` 登记的时刻**；已经
  登记到响应头的 Cookie 不撤回。读取时命中主钥但提交时主钥已变的请求走
  同一条重新换钥路径。

## 5. 中间件结构与嵌套 Enable

- 最外层 `Enable` 负责：取代快照 → 加载/加入共享组 → 把请求自己的 cache
  放入请求上下文 → 安装原有 `bufferedResponseWriter` → 执行业务 handler
  → 提交（写 Cookie）→ 回写缓冲正文与状态码。
- 提交失败时仍走原来的 `ErrorHandler` 路径并直接返回，**不会把已缓冲的
  业务正文发送出去**。
- 同一实例的嵌套 `Enable` 检测到请求上下文中的 scope 后直接透传，沿用同一
  请求 cache；只有最外层持有共享组、安装缓冲并完成一次提交（因此嵌套链
  不会产生重复 `Set-Cookie` 或重复加密）。

## 6. 运行回归与演示

```bash
# 运行四组通道交错回归（race）+ 编译 + 运行轮换演示 + 校验 JSON
bash task_support/target.sh

# 仅运行根包原有测试（注意：source_baseline_test.go 记录的是任务前的
# 能力缺口，其中断言 RotateKeys 不存在、只读旧钥不换发，属于被本特性
# 取代的基线；target 命令按设计只运行 task_support 回归）
bash task_support/run.sh baseline
```

`task_support/target_test.go`（package `tasksupport`）使用
`taskcheck.Run` + `c.Check` 编写四组真实 `httptest` 请求：

- `TestKeyPublication`：32 字节校验、失败不变更、输入复制、新代发布、
  旧钥回退与撤钥、损坏 Cookie 空会话；
- `TestRequestGroups`：认证完成后仍加入、一次共享 Open、末成员离开后
  重读、不同 Cookie/Session/代不合并；
- `TestResponseRekey`：并发换钥的一次 Open/一次 Seal、相同 Cookie 值、
  Expiry/属性/MaxAge 保留、Open 中换钥、Seal 中换钥重新合并、失败后重试；
- `TestRequestIsolation`：独立 cache 与 `[]byte`/map、Put/Pop/Remove
  独立编码、并发写、Destroy、嵌套 Enable 单次提交、封装失败不泄漏缓冲
  正文、阻塞组不影响其他组。

演示 `cmd/rotation-demo/main.go` 通过真实 `Enable` 路由完成“旧 Cookie
并发读取 → 在线轮换 → 继续编辑”，生成 `.task-output/rotation.json`：

```json
{
  "readResponses": 2,
  "sharedOpenCalls": 1,
  "sharedSealCalls": 1,
  "isolatedWrites": true
}
```

四个数值均来自包装真实 `SecretboxCodec` 的计数与实际响应校验
（`task_support/reportcheck` 会核对它们），不是写死的常量。全程只使用
Go 标准库与 vendor 中的 `golang.org/x/crypto`，不需要服务账号或外部存储。
