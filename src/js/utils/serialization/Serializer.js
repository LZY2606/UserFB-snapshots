(function () {
  var ns = $.namespace('pskl.utils.serialization');

  var areChunksValid = function (chunks) {
    return chunks.length && chunks.every(function (chunk) {
      return chunk.base64PNG && chunk.base64PNG !== 'data:,';
    });
  };

  var createLineLayout = function (size, offset) {
    var layout = [];
    for (var i = 0 ; i < size ; i++) {
      layout.push([i + offset]);
    }

    return layout;
  };

  ns.Serializer = {
    serialize : function (piskel) {
      var serializedLayers = piskel.getLayers().map(function (l) {
        return pskl.utils.serialization.Serializer.serializeLayer(l);
      });
      return JSON.stringify({
        modelVersion : Constants.MODEL_VERSION,
        piskel : {
          name : piskel.getDescriptor().name,
          description : piskel.getDescriptor().description,
          fps : pskl.app.piskelController.getFPS(),
          height : piskel.getHeight(),
          width : piskel.getWidth(),
          layers : serializedLayers
        }
      });
    },

    serializeLayer : function (layer) {
      var frames = layer.getFrames();
      var layerToSerialize = {
        name : layer.getName(),
        opacity : layer.getOpacity(),
        frameCount : frames.length
      };

      // A layer spritesheet data can be chunked in case the spritesheet PNG is to big to be
      // converted to a dataURL.
      // Frames are divided equally amongst chunks and each chunk is converted to a spritesheet
      // PNG. If any chunk contains an invalid base64 PNG, we increase the number of chunks and
      // retry.
      var chunks = [];
      while (!areChunksValid(chunks)) {
        if (chunks.length >= frames.length) {
          // Something went horribly wrong.
          chunks = [];
          break;
        }

        // Chunks are invalid, increase the number of chunks by one, and chunk the frames array.
        var frameChunks = pskl.utils.Array.chunk(frames, chunks.length + 1);

        // Reset chunks array.
        chunks = [];

        // After each chunk update the offset by te number of frames that have been processed.
        var offset = 0;
        for (var i = 0 ; i < frameChunks.length ; i++) {
          var chunkFrames = frameChunks[i];
          chunks.push({
            // create a layout array, containing the indices of the frames extracted in this chunk
            layout : createLineLayout(chunkFrames.length, offset),
            base64PNG : ns.Serializer.serializeFramesToBase64(chunkFrames),
          });

          offset += chunkFrames.length;
        }
      }

      layerToSerialize.chunks = chunks;

      // Linked-cel groups, scoped to this layer. Each entry is the ascending
      // list of frame indices sharing one mutable cel. Groups with a single
      // member carry no relationship and are omitted (the slot is independent
      // on load). See docs/linked-cels-format.md for the file format.
      layerToSerialize.linkedCels = ns.Serializer.serializeLinkedCels(layer);

      return JSON.stringify(layerToSerialize);
    },

    /**
     * Collect the linked-cel groups of a layer as arrays of ascending frame
     * indices. Frames sharing the same LinkGroup object are grouped together.
     * Pixel equality is never used: identical but independent cels are not
     * merged.
     */
    serializeLinkedCels : function (layer) {
      var groupMembers = {};
      var groupOrder = [];
      layer.getFrames().forEach(function (frame, index) {
        if (frame.linkGroup) {
          var groupId = frame.linkGroup.id;
          if (!groupMembers[groupId]) {
            groupMembers[groupId] = [];
            groupOrder.push(groupId);
          }
          groupMembers[groupId].push(index);
        }
      });
      return groupOrder.map(function (groupId) {
        return groupMembers[groupId];
      }).filter(function (indices) {
        return indices.length > 1;
      });
    },

    serializeFramesToBase64 : function (frames) {
      try {
        var renderer = new pskl.rendering.FramesheetRenderer(frames);
        return renderer.renderAsCanvas().toDataURL();
      } catch (e) {
        return '';
      }
    }
  };
})();
