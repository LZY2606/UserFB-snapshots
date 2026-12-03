// Open examples/plugin-workbench.html after running the build command.
const app = new P.Application({shell: new P.Widget()});
const output = document.querySelector('pre');
app.commands.addCommand('format', {label: 'Builtin format', execute: () => 'builtin'});
const button = document.querySelector('button');
button.onclick = async () => {output.textContent = await app.commands.execute('format');};
