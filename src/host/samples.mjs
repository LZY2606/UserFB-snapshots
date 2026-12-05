// 内置教学对象。全部是普通对象，不含 Proxy，不接收任何外部代码。
//
// 每个暂停代次都会重新构建一次对象图：这样"恢复运行 → 再次暂停"会得到
// 全新的对象身份，而句柄号仍从 1 开始分配，恰好制造"旧回复碰到同号句柄"
// 的场景。getter 通过 CallMetrics 包装，计数器可以证明展开不会调用它。

export function makeSamples(metrics) {
  const samples = [];

  /* 1. 带计数的 getter：最基础的 normal 场景 */
  samples.push({
    id: 'getter-with-counter',
    label: '计数器对象',
    hint: '展开只读描述符；点“求值”后才调用一次 getter。',
    build() {
      const state = {calls: 0};
      const obj = {
        label: '计数器样本',
        plain: 41,
        note: 'getter 尚未求值',
        nested: {kind: 'nested', depth: 1},
      };
      Object.defineProperty(obj, 'counted', {
        enumerable: true,
        configurable: true,
        get: metrics.wrap('counted', function counted() {
          state.calls += 1;
          return `第 ${state.calls} 次求值`;
        }),
      });
      return obj;
    },
  });

  /* 2. 循环引用：自身引用 + 互指 + 共享子对象 */
  samples.push({
    id: 'self-cycle',
    label: '循环引用对象',
    hint: '回链直接指向同一暂停代次的原对象句柄，不继续展开。',
    build() {
      const leaf = {name: '共享叶子', weight: 7};
      const left = {name: 'left', peer: null, self: null};
      const right = {name: 'right', peer: null};
      const root = {
        name: 'cycle-root',
        left,
        right,
        leaf,
        shared: leaf,
        self: null,
        again: null,
      };
      left.peer = right;
      right.peer = left;
      left.self = left;
      root.self = root;
      root.again = root;
      return root;
    },
  });

  /* 3. 继承属性与自身同名属性：两个分组，绝不合并 */
  samples.push({
    id: 'inheritance-shadow',
    label: '继承与同名遮蔽',
    hint: '默认只看自身；显式读取继承后，原型属性单独成组，同名项标记为被遮蔽。',
    build() {
      const proto = {
        inheritedValue: '来自原型的数据属性',
        shadowedValue: '原型上的同名值',
        inheritedMethod() {
          return 'prototype method';
        },
      };
      Object.defineProperty(proto, 'shadowedGetter', {
        enumerable: true,
        configurable: true,
        get: metrics.wrap('shadowedGetter', function shadowedGetter() {
          return '原型上的同名 getter';
        }),
      });
      Object.defineProperty(proto, 'inheritedGetter', {
        enumerable: true,
        configurable: true,
        get: metrics.wrap('inheritedGetter', function inheritedGetter() {
          return '原型上的 getter';
        }),
      });
      const obj = Object.create(proto);
      obj.shadowedValue = '自身数据属性';
      Object.defineProperty(obj, 'shadowedGetter', {
        enumerable: true,
        configurable: true,
        get: metrics.wrap('ownShadowedGetter', function ownShadowedGetter() {
          return '自身同名 getter';
        }),
      });
      obj.ownOnly = '仅自身';
      return obj;
    },
  });

  /* 4. 抛错与副作用：错误不能伪装成空字符串，副作用列出待刷新节点 */
  samples.push({
    id: 'throwing-and-side-effects',
    label: '抛错与副作用 getter',
    hint: '求值结果显示本次返回值；抛错显示错误对象；两者都列出被改动的待刷新节点。',
    build() {
      const obj = {
        stable: '不会被修改',
        other: 1,
        label: '副作用样本',
      };
      Object.defineProperty(obj, 'thrower', {
        enumerable: true,
        configurable: true,
        get: metrics.wrap('thrower', function thrower() {
          throw new TypeError('故意抛出的错误');
        }),
      });
      Object.defineProperty(obj, 'emptyThrower', {
        enumerable: true,
        configurable: true,
        get: metrics.wrap('emptyThrower', function emptyThrower() {
          throw '';
        }),
      });
      Object.defineProperty(obj, 'mutator', {
        enumerable: true,
        configurable: true,
        get: metrics.wrap('mutator', function mutator() {
          obj.other += 1;
          obj.addedByGetter = (obj.addedByGetter || 0) + 1;
          return `副作用：other 变为 ${obj.other}`;
        }),
      });
      Object.defineProperty(obj, 'quiet', {
        enumerable: true,
        configurable: true,
        get: metrics.wrap('quiet', function quiet() {
          return '没有副作用';
        }),
      });
      return obj;
    },
  });

  /* 5. 深层链：达到深度上限后截断，不会无限展开 */
  samples.push({
    id: 'deep-chain',
    label: '深层链（深度上限）',
    hint: '超过深度上限的节点标注为截断，必须逐层手动展开。',
    build() {
      let node = {level: 0, tip: true};
      for (let level = 1; level <= 16; level++) node = {level, next: node};
      return node;
    },
  });

  return samples;
}
