'use strict';
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const sourceFiles = [
  'src/createjs/utils/extend.js','src/createjs/utils/promote.js',
  'src/createjs/utils/indexOf.js','src/createjs/utils/deprecate.js',
  'src/easeljs/utils/UID.js','src/createjs/events/Event.js',
  'src/createjs/events/EventDispatcher.js','src/easeljs/events/MouseEvent.js',
  'src/easeljs/geom/Matrix2D.js','src/easeljs/geom/DisplayProps.js',
  'src/easeljs/geom/Point.js','src/easeljs/geom/Rectangle.js',
  'src/easeljs/display/Shadow.js','src/easeljs/display/Graphics.js',
  'src/easeljs/display/DisplayObject.js','src/easeljs/display/Container.js',
  'src/easeljs/display/Stage.js','src/easeljs/display/Shape.js'
];
function loadSource({root = path.resolve(__dirname,'..'), extra = []} = {}) {
  // Use the library's documented no-canvas loading path. No raster hit tests run here.
  const sandbox = {console, createjs:{createCanvas:()=>({})}, setTimeout, clearTimeout, performance};
  sandbox.window = sandbox;
  const context = vm.createContext(sandbox);
  for (const file of [...sourceFiles, ...extra]) {
    vm.runInContext(fs.readFileSync(path.join(root,file),'utf8'),context,{filename:file});
  }
  return context.createjs;
}
module.exports = {loadSource,sourceFiles};
