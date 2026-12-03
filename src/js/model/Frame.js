(function () {
  var ns = $.namespace('pskl.model');
  var __idCounter = 0;
  var __linkGroupIdCounter = 0;

  /**
   * A LinkGroup is the mutable cel backing shared by every Frame slot that is
   * linked together (linked cels). All member frames reference the exact same
   * Uint32Array pixels buffer, so painting through any member is immediately
   * visible on every other member: linkage is a shared canvas, not a copy
   * scheduled later. The group version is bumped on every mutation so that
   * Frame#getHash (and therefore CachedFrameProcessor keys) changes for every
   * member whenever the shared cel changes.
   *
   * Groups are scoped to a single Layer: frames of different layers (even at
   * the same time slot) never share a group.
   */
  ns.LinkGroup = function (pixels) {
    this.id = 'link-group-' + (__linkGroupIdCounter++) + '-' + Math.random().toString(36).slice(2, 8);
    this.pixels = pixels;
    this.version = 0;
  };

  ns.LinkGroup.prototype.bumpVersion = function () {
    this.version++;
  };

  ns.Frame = function (width, height) {
    if (width && height) {
      this.width = width;
      this.height = height;
      this.id = __idCounter++;
      this.version = 0;
      this.pixels = ns.Frame.createEmptyPixelGrid_(width, height);
      this.stateIndex = 0;
      // Null for an independent cel. When part of a linked-cel group, this is
      // the shared pskl.model.LinkGroup and this.pixels is group.pixels.
      this.linkGroup = null;
    } else {
      throw 'Bad arguments in pskl.model.Frame constructor : ' + width + ', ' + height;
    }
  };

  ns.Frame.fromPixelGrid = function (pixels, width, height) {
    if (pixels.length) {
      var w;
      var h;
      var buffer;

      if (pixels[0].length) {
        w = pixels.length;
        h = pixels[0].length;
        buffer = [];
        for (var y = 0; y < h; y++) {
          for (var x = 0; x < w; x++) {
            if (typeof pixels[x][y] == 'string') {
              buffer[y * w + x] = pskl.utils.colorToInt(pixels[x][y]);
            } else {
              buffer[y * w + x] = pixels[x][y];
            }
          }
        }
      } else if (width && height) {
        w = width;
        h = height;
        buffer = pixels;
      } else {
        throw 'Bad arguments in pskl.model.frame.fromPixelGrid, missing width and height';
      }

      var frame = new pskl.model.Frame(w, h);
      frame.setPixels(buffer);
      return frame;
    } else {
      throw 'Bad arguments in pskl.model.Frame.fromPixelGrid';
    }
  };

  var _emptyPixelGridCache = {};
  ns.Frame.createEmptyPixelGrid_ = function (width, height) {
    var pixels;
    var key = width + '-' + height;
    if (_emptyPixelGridCache[key]) {
      pixels = _emptyPixelGridCache[key];
    } else {
      pixels = _emptyPixelGridCache[key] = new Uint32Array(width * height);
      var transparentColorInt = pskl.utils.colorToInt(Constants.TRANSPARENT_COLOR);
      pixels.fill(transparentColorInt);
    }

    return new Uint32Array(pixels);
  };

  ns.Frame.createEmptyFromFrame = function (frame) {
    return new ns.Frame(frame.getWidth(), frame.getHeight());
  };

  ns.Frame.prototype.clone = function () {
    var clone = new ns.Frame(this.width, this.height);
    // A plain clone always produces an independent cel: linkGroup is null on
    // the fresh frame, so setPixels copies the pixels instead of sharing them.
    clone.setPixels(this.pixels);
    return clone;
  };

  /**
   * Returns true when this slot is a member of a linked-cel group.
   */
  ns.Frame.prototype.isLinked = function () {
    return !!this.linkGroup;
  };

  /**
   * Bump the version used by cache keys. Linked frames share the group version
   * so a mutation through one member invalidates the cached hash of all members.
   * @private
   */
  ns.Frame.prototype.bumpVersion_ = function () {
    if (this.linkGroup) {
      this.linkGroup.bumpVersion();
    } else {
      this.version++;
    }
  };

  /**
   * Copies the passed pixels into the frame.
   * For linked frames the shared backing buffer is overwritten in place (the
   * Uint32Array reference stays shared with every group member).
   */
  ns.Frame.prototype.setPixels = function (pixels) {
    var nextPixels = this.clonePixels_(pixels);
    if (this.linkGroup) {
      this.pixels.set(nextPixels);
    } else {
      this.pixels = nextPixels;
    }
    this.bumpVersion_();
  };

  ns.Frame.prototype.clear = function () {
    var emptyPixels = ns.Frame.createEmptyPixelGrid_(this.getWidth(), this.getHeight());
    if (this.linkGroup) {
      // Overwrite the shared cel so every linked member becomes empty together.
      this.pixels.set(emptyPixels);
    } else {
      this.pixels = emptyPixels;
    }
    this.bumpVersion_();
  };

  /**
   * Returns a copy of the pixels used by the frame
   */
  ns.Frame.prototype.getPixels = function () {
    return this.clonePixels_(this.pixels);
  };

  /**
   * Clone a set of pixels. Should be static utility method
   * @private
   */
  ns.Frame.prototype.clonePixels_ = function (pixels) {
    return new Uint32Array(pixels);
  };

  /**
   * Cache key for the frame content. For linked frames the shared group version
   * is used: editing any member changes the hash of every member, so existing
   * CachedFrameProcessor entries are recomputed on the next read of each slot.
   */
  ns.Frame.prototype.getHash = function () {
    if (this.linkGroup) {
      return [this.id, 'linked', this.linkGroup.id, this.linkGroup.version].join('-');
    }
    return [this.id, this.version].join('-');
  };

  ns.Frame.prototype.setPixel = function (x, y, color) {
    if (this.containsPixel(x, y)) {
      var index = y * this.width + x;
      var p = this.pixels[index];
      color = pskl.utils.colorToInt(color);

      if (p !== color) {
        this.pixels[index] = color || pskl.utils.colorToInt(Constants.TRANSPARENT_COLOR);
        this.bumpVersion_();
      }
    }
  };

  ns.Frame.prototype.getPixel = function (x, y) {
    if (this.containsPixel(x, y)) {
      return this.pixels[y * this.width + x];
    } else {
      return null;
    }
  };

  ns.Frame.prototype.forEachPixel = function (callback) {
    var width = this.getWidth();
    var height = this.getHeight();
    var length = width * height;
    for (var i = 0; i < length ; i++) {
      callback(this.pixels[i], i % width, Math.floor(i / width), this);
    }
  };

  ns.Frame.prototype.getWidth = function () {
    return this.width;
  };

  ns.Frame.prototype.getHeight = function () {
    return this.height;
  };

  ns.Frame.prototype.containsPixel = function (col, row) {
    return col >= 0 && row >= 0 && col < this.width && row < this.height;
  };

  ns.Frame.prototype.isSameSize = function (otherFrame) {
    return this.getHeight() == otherFrame.getHeight() && this.getWidth() == otherFrame.getWidth();
  };
})();
