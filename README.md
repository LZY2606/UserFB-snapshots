Piskel
======

[![Travis Status](https://api.travis-ci.org/piskelapp/piskel.png?branch=master)](https://travis-ci.org/piskelapp/piskel) [![Built with Grunt](https://cdn.gruntjs.com/builtwith.png)](http://gruntjs.com/)

Piskel is an easy-to-use sprite editor. It can be used to create game sprites, animations, pixel-art...
It is the editor used in **[piskelapp.com](http://piskelapp.com)**.

<img
  src="https://screenletstore.appspot.com/img/95aaa0f0-37a4-11e7-a652-7b8128ce3e3b.png"
  title="Piskel editor screenshot"
  width="500">

## About Piskel

### Built with

The Piskel editor is purely built in **JavaScript, HTML and CSS**.

We also use the following **libraries** :
* [spectrum](https://github.com/bgrins/spectrum) : awesome standalone colorpicker
* [gifjs](http://jnordberg.github.io/gif.js/) : generate animated GIFs in javascript, using webworkers
* [supergif](https://github.com/buzzfeed/libgif-js) : modified version of SuperGif to parse and import GIFs
* [jszip](https://github.com/Stuk/jszip) : create, read and edit .zip files with Javascript
* [canvas-toBlob](https://github.com/eligrey/canvas-toBlob.js/) : shim for canvas toBlob
* [jquery](http://jquery.com/) : used sporadically in the application
* [bootstrap-tooltip](http://getbootstrap.com/javascript/#tooltips) : nice tooltips

As well as some **icons** from the [Noun Project](http://thenounproject.com/) :
* Folder by Simple Icons from The Noun Project
* (and probably one or two others)

### Browser Support

Piskel supports the following browsers:
* **Chrome** (latest)
* **Firefox** (latest)
* **Edge** (latest)
* **Internet Explorer** 11

### Mobile/Tablets

There is no support for mobile.

### Offline builds

Offline builds are available. More details in the [dedicated wiki page](https://github.com/piskelapp/piskel/wiki/Desktop-applications).

## Contributing ?

Help is always welcome !

* **Issues** : Found a problem when using the application, want to request a feature, [open an issue](https://github.com/piskelapp/piskel/issues).
* **Development** : Have a look at the [wiki](https://github.com/piskelapp/piskel/wiki) to set up the development environment

## Linked cels

Piskel supports **linked cels**: several time slots in the same layer can share
one mutable pixel canvas, so drawing in one linked slot instantly updates all
of them (this is shared memory, not periodic image copying).

- In the frame list, each tile has a **linked duplicate** button (chain icon,
  bottom-center): it inserts a new slot after the tile's slot and links the new
  cel to that layer's cel. Every layer gets a corresponding linked slot.
- Tiles belonging to a linked group show an **unlink** button (broken-chain
  icon, top-center): it splits only that layer's current slot into an
  independent cel. Unlinking an already-independent slot does nothing and adds
  no history record.
- The regular duplicate button (bottom-right) and duplicating a whole layer
  always produce independent pixels; a duplicated layer keeps its internal
  links but is unrelated to the source layer.
- Link groups are per layer (identical pixels never auto-merge across slots or
  layers), survive frame moves/deletions, and are preserved by undo/redo,
  `.piskel` JSON files and the in-memory ArrayBuffer history snapshots.

The file representation and compatibility rules are documented in
[`docs/linked-cels-format.md`](docs/linked-cels-format.md). The Node harness
covers the feature with `node task_support/run.cjs target`
(`test/linked-cels.cjs` and `examples/linked-cels.cjs`).

## License

Copyright 2017 Julian Descottes

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.

