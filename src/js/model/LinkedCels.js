(function () {
  var ns = $.namespace('pskl.model');

  /**
   * Linked cel support.
   *
   * A "linked cel" group is scoped to a single Layer: several time slots of the
   * same layer reference the exact same pskl.model.Frame instance. Because the
   * Frame owns the mutable pixel buffer, drawing, Frame#setPixel/setPixels/clear
   * and tool replay mutate the shared canvas and every member reads the same
   * pixels immediately. There is no pixel copying or synchronization timer.
   *
   * Groups are never inferred from pixel equality: two slots (even in the same
   * time slot index, across two layers) that happen to contain identical pixels
   * stay independent unless they were explicitly linked and their Frame
   * references were aliased.
   *
   * Moving a frame moves the slot (and its Frame reference); deleting a member
   * only removes its array entry. Surviving members keep referencing the same
   * Frame, so index shifts can never make a group point at another cel.
   */
  ns.LinkedCels = {

    /**
     * Ascending indices of every slot in `layer` sharing the Frame instance at
     * `frameIndex`. An independent slot returns an array containing only
     * `frameIndex`. Returns [] for an invalid index.
     * @param  {pskl.model.Layer} layer
     * @param  {Number} frameIndex
     * @return {Array<Number>}
     */
    getLinkedFrameIndices : function (layer, frameIndex) {
      var frame = layer && layer.getFrameAt(frameIndex);
      if (!frame) {
        return [];
      }
      var indices = [];
      var frames = layer.getFrames();
      for (var i = 0; i < frames.length; i++) {
        if (frames[i] === frame) {
          indices.push(i);
        }
      }
      return indices;
    },

    /**
     * All link groups of a layer as arrays of ascending slot indices, each group
     * containing at least 2 members. Groups are returned in order of their first
     * member.
     * @param  {pskl.model.Layer} layer
     * @return {Array<Array<Number>>}
     */
    getLinkGroups : function (layer) {
      var frames = layer.getFrames();
      var claimed = new Array(frames.length);
      var groups = [];
      for (var i = 0; i < frames.length; i++) {
        if (claimed[i]) {
          continue;
        }
        var group = [i];
        claimed[i] = true;
        for (var j = i + 1; j < frames.length; j++) {
          if (!claimed[j] && frames[j] === frames[i]) {
            group.push(j);
            claimed[j] = true;
          }
        }
        if (group.length > 1) {
          groups.push(group);
        }
      }
      return groups;
    },

    /**
     * Insert a new slot right after `index` in `layer` and make it share the
     * cel of the slot at `index` (same mutable Frame instance).
     * @param  {pskl.model.Layer} layer
     * @param  {Number} index
     * @return {pskl.model.Frame|null} the shared source frame, or null on error
     */
    duplicateLinkedAt : function (layer, index) {
      var source = layer.getFrameAt(index);
      if (!source) {
        console.error('Frame not found in LinkedCels.duplicateLinkedAt (at %s)', index);
        return null;
      }
      layer.addFrameAt(source, index + 1);
      return source;
    },

    /**
     * Detach the slot at `index` from its link group: it is replaced by an
     * independent clone carrying the current pixels. Other group members keep
     * sharing their Frame untouched.
     * @param  {pskl.model.Layer} layer
     * @param  {Number} index
     * @return {Boolean} true if the slot belonged to a group and was unlinked
     */
    unlinkAt : function (layer, index) {
      var frame = layer.getFrameAt(index);
      if (!frame) {
        return false;
      }
      if (ns.LinkedCels.getLinkedFrameIndices(layer, index).length <= 1) {
        return false;
      }
      layer.setFrameAt(frame.clone(), index);
      return true;
    },

    /**
     * Serializable link table for a whole piskel document: one entry per layer
     * (in layer order), each entry being the array of link groups of that layer.
     * Shape: [[[0, 1], [3, 4]], [], [[0, 2]]].
     * @param  {pskl.model.Piskel} piskel
     * @return {Array<Array<Array<Number>>>}
     */
    serializeGroups : function (piskel) {
      return piskel.getLayers().map(function (layer) {
        return ns.LinkedCels.getLinkGroups(layer);
      });
    },

    /**
     * Restore link groups on a freshly deserialized piskel. Every slot already
     * owns its own decoded Frame; for each declared group the Frame of the first
     * slot is aliased into the other slots, re-establishing the shared mutable
     * canvas. Groups are strictly matched by layer index and never merge across
     * layers.
     * @param  {pskl.model.Piskel} piskel
     * @param  {Array<Array<Array<Number>>>} groupsByLayer
     */
    applyGroups : function (piskel, groupsByLayer) {
      if (!piskel || !Array.isArray(groupsByLayer)) {
        return;
      }
      groupsByLayer.forEach(function (groups, layerIndex) {
        var layer = piskel.getLayerAt(layerIndex);
        if (!layer || !Array.isArray(groups)) {
          return;
        }
        groups.forEach(function (group) {
          if (!Array.isArray(group) || group.length < 2) {
            return;
          }
          var cel = layer.getFrameAt(group[0]);
          if (!cel) {
            return;
          }
          for (var i = 1; i < group.length; i++) {
            var frameIndex = group[i];
            if (typeof frameIndex === 'number' && layer.getFrameAt(frameIndex)) {
              layer.setFrameAt(cel, frameIndex);
            }
          }
        });
      });
    }
  };
})();
