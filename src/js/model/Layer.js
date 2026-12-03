(function () {
  var ns = $.namespace('pskl.model');

  ns.Layer = function (name) {
    if (!name) {
      throw 'Invalid arguments in Layer constructor : \'name\' is mandatory';
    } else {
      this.name = name;
      this.frames = [];
      this.opacity = 1;
    }
  };

  /**
   * Create a Layer instance from an already existing set a Frames
   * @static
   * @param  {String} name layer's name
   * @param  {Array<pskl.model.Frame>} frames should all have the same dimensions
   * @return {pskl.model.Layer}
   */
  ns.Layer.fromFrames = function (name, frames) {
    var layer = new ns.Layer(name);
    frames.forEach(layer.addFrame.bind(layer));
    return layer;
  };

  ns.Layer.prototype.getName = function () {
    return this.name;
  };

  ns.Layer.prototype.setName = function (name) {
    this.name = name;
  };

  ns.Layer.prototype.getOpacity = function () {
    return this.opacity;
  };

  ns.Layer.prototype.setOpacity = function (opacity) {
    if (typeof opacity == 'string') {
      opacity = parseFloat(opacity);
    }
    if (opacity === null || isNaN(opacity) || opacity < 0 || opacity > 1) {
      return;
    }
    this.opacity = +opacity.toFixed(3);
  };

  ns.Layer.prototype.isTransparent = function () {
    return this.opacity < 1;
  };

  ns.Layer.prototype.getFrames = function () {
    return this.frames;
  };

  ns.Layer.prototype.getFrameAt = function (index) {
    return this.frames[index];
  };

  ns.Layer.prototype.addFrame = function (frame) {
    this.frames.push(frame);
  };

  ns.Layer.prototype.addFrameAt = function (frame, index) {
    this.frames.splice(index, 0, frame);
  };

  ns.Layer.prototype.removeFrame = function (frame) {
    var index = this.frames.indexOf(frame);
    this.removeFrameAt(index);
  };

  ns.Layer.prototype.removeFrameAt = function (index) {
    if (this.frames[index]) {
      this.frames.splice(index, 1);
    } else {
      console.error('Invalid index in removeFrameAt : %s (size : %s)', index, this.size());
    }
  };

  ns.Layer.prototype.moveFrame = function (fromIndex, toIndex) {
    var frame = this.frames.splice(fromIndex, 1)[0];
    this.frames.splice(toIndex, 0, frame);
  };

  ns.Layer.prototype.swapFramesAt = function (fromIndex, toIndex) {
    var fromFrame = this.frames[fromIndex];
    var toFrame = this.frames[toIndex];
    if (fromFrame && toFrame) {
      this.frames[toIndex] = fromFrame;
      this.frames[fromIndex] = toFrame;
    } else {
      console.error('Frame not found in moveFrameAt (from %s, to %s)', fromIndex, toIndex);
    }
  };

  ns.Layer.prototype.duplicateFrame = function (frame) {
    var index = this.frames.indexOf(frame);
    this.duplicateFrameAt(index);
  };

  ns.Layer.prototype.duplicateFrameAt = function (index) {
    var frame = this.frames[index];
    if (frame) {
      var clone = frame.clone();
      this.addFrameAt(clone, index);
    } else {
      console.error('Frame not found in duplicateFrameAt (at %s)', index);
    }
  };

  /**
   * Return the ascending indices of the time slots in this layer that share the
   * same linked cel as the frame at frameIndex. An independent slot (or a group
   * reduced to a single member) returns an array containing only frameIndex.
   * Groups are strictly scoped to this layer: frames of other layers are never
   * returned, even when they hold identical pixels.
   */
  ns.Layer.prototype.getLinkedFrameIndices = function (frameIndex) {
    var frame = this.frames[frameIndex];
    if (!frame || !frame.linkGroup) {
      return [frameIndex];
    }
    var group = frame.linkGroup;
    var indices = [];
    for (var i = 0; i < this.frames.length; i++) {
      if (this.frames[i].linkGroup === group) {
        indices.push(i);
      }
    }
    return indices;
  };

  /**
   * Insert a new time slot right after index and link its cel to the cel of
   * the slot at index. Every member of the source group (including the source
   * slot itself) keeps sharing the same mutable pixel buffer; the new slot joins
   * that group (or a new group wrapping the source cel when it was independent).
   * Unlike duplicateFrameAt, the new frame shares pixels instead of cloning.
   * @return {pskl.model.Frame} the newly inserted linked frame
   */
  ns.Layer.prototype.duplicateLinkedFrameAt = function (index) {
    var source = this.frames[index];
    if (!source) {
      console.error('Frame not found in duplicateLinkedFrameAt (at %s)', index);
      return null;
    }

    var group = source.linkGroup;
    if (!group) {
      // Promote the source cel (its existing mutable buffer) into a group so
      // that the original slot and the new slot share one canvas.
      group = new pskl.model.LinkGroup(source.pixels);
      source.linkGroup = group;
    }

    var linkedFrame = new pskl.model.Frame(source.getWidth(), source.getHeight());
    linkedFrame.linkGroup = group;
    linkedFrame.pixels = group.pixels;
    this.addFrameAt(linkedFrame, index + 1);
    return linkedFrame;
  };

  /**
   * Split the slot at index out of its linked group: it gets a private copy of
   * the current cel pixels and becomes an independent frame. Other group
   * members (and their shared cel) are untouched.
   * @return {Boolean} true when the slot was linked and has been unlinked,
   *                    false when it was already independent.
   */
  ns.Layer.prototype.unlinkFrameAt = function (index) {
    var frame = this.frames[index];
    if (!frame || !frame.linkGroup) {
      return false;
    }

    // Copy the shared cel values into a private buffer before detaching.
    var privatePixels = new Uint32Array(frame.pixels);
    frame.linkGroup = null;
    frame.pixels = privatePixels;
    frame.version++;
    return true;
  };

  /**
   * Reconstruct link groups from serialized membership data after loading a
   * file/history snapshot. linkedGroups is an array of member index arrays
   * (ascending), each describing one group local to this layer. Frames listed
   * together are made to share one freshly created LinkGroup backing buffer
   * (the pixels decoded from the spritesheet are already identical for them).
   */
  ns.Layer.prototype.applyLinkedCels = function (linkedGroups) {
    if (!linkedGroups || !linkedGroups.length) {
      return;
    }
    linkedGroups.forEach(function (members) {
      if (!members || members.length < 2) {
        return;
      }
      var group = null;
      members.forEach(function (index) {
        var frame = this.frames[index];
        if (!frame) {
          return;
        }
        if (!group) {
          group = new pskl.model.LinkGroup(frame.pixels);
        }
        frame.linkGroup = group;
        frame.pixels = group.pixels;
      }, this);
    }, this);
  };

  /**
   * Copy the internal link-group structure of another layer onto this layer
   * (used when duplicating a whole layer). Cloned frames own independent pixel
   * copies; groups are rebuilt among the clones with fresh identities, so the
   * cloned layer keeps its internal linkage but shares nothing with the source
   * layer. The two layers must have the same frame count.
   */
  ns.Layer.prototype.copyLinkGroupsFrom = function (sourceLayer) {
    var groupMap = {};
    var sourceFrames = sourceLayer.getFrames();
    for (var i = 0; i < sourceFrames.length; i++) {
      var sourceFrame = sourceFrames[i];
      var targetFrame = this.frames[i];
      if (!targetFrame || !sourceFrame.linkGroup) {
        continue;
      }
      var groupKey = sourceFrame.linkGroup.id;
      var group = groupMap[groupKey];
      if (!group) {
        // The first cloned member of the source group donates its own copied
        // pixel buffer as the shared backing of the new group.
        group = new pskl.model.LinkGroup(targetFrame.pixels);
        groupMap[groupKey] = group;
      }
      targetFrame.linkGroup = group;
      targetFrame.pixels = group.pixels;
    }
    return this;
  };

  ns.Layer.prototype.size = function () {
    return this.frames.length;
  };

  ns.Layer.prototype.getHash = function () {
    return this.frames.map(function (frame) {
      return frame.getHash();
    }).join('-');
  };
})();
