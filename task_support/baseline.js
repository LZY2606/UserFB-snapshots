async function runBaseline(P, check) {
  await check.group('registry', async () => {
    const app = new P.Application({shell: new P.Widget()});
    check.equal(app.contextMenu.menu.commands, app.commands);
    let calls = 0, changes = [];
    app.commands.commandChanged.connect((_, args) => changes.push(args.type));
    const handle = app.commands.addCommand('format', {label: 'Builtin', execute: args => { calls++; return args.value + 1; }});
    check.equal(app.commands.label('format'), 'Builtin');
    check.equal(await app.commands.execute('format', {value: 41}), 42);
    check.equal(calls, 1);
    let duplicate;
    try { app.commands.addCommand('format', {execute: () => 99}); } catch (error) { duplicate = error; }
    check.ok(duplicate && duplicate.message.includes('already registered'));
    handle.dispose(); handle.dispose();
    check.equal(app.commands.hasCommand('format'), false);
    check.deepEqual(changes, ['added', 'removed']);
  });
  await check.group('application', async () => {
    const app = new P.Application({shell: new P.Widget()});
    const service = new P.Token('formatter');
    const absent = new P.Token('optional');
    let providers = 0, consumers = 0;
    app.registerPlugin({id: 'provider', provides: service, activate: () => {providers++; return {format: n => n + 10};}});
    app.registerPlugin({id: 'consumer', requires: [service], optional: [absent], activate: (app, value, missing) => {
      consumers++; check.equal(missing, null);
      app.commands.addCommand('consumer-format', {execute: args => value.format(args.value)});
    }});
    await Promise.all([app.activatePlugin('consumer'), app.activatePlugin('consumer')]);
    check.equal(providers, 1); check.equal(consumers, 1);
    check.equal(await app.commands.execute('consumer-format', {value: 32}), 42);
    let attempts = 0;
    const original = Error('activation stopped');
    app.registerPlugin({id: 'flaky', activate: app => {
      attempts++;
      if (attempts === 1) {app.commands.addCommand('orphan', {execute: () => 'kept'}); throw original;}
    }});
    await check.rejects(() => app.activatePlugin('flaky'), error => error === original);
    check.equal(await app.commands.execute('orphan'), 'kept');
    await app.activatePlugin('flaky'); check.equal(attempts, 2);
    check.equal(typeof app.commandScope, 'undefined');
    check.equal(typeof app.unloadPlugin, 'undefined');
    check.ok(app.listPlugins().includes('provider'));
  });
}
