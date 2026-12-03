(function () {
  var ns = $.namespace('pskl.utils.serialization.arraybuffer');

  var LINK_TRAILER_MAGIC_LOW = 0x4e4c; // "LN"
  var LINK_TRAILER_MAGIC_HIGH = 0x434b; // "KC"
  var LINK_TRAILER_VERSION = 1;

  /**
   * Parse the optional linked-cel trailer located at word index wordStart in
   * the Uint16 view. Returns an object mapping layer index -> array of group
   * member index arrays, or null when the buffer is a legacy file (no valid
   * trailer) or the trailer is truncated/corrupt. Never throws on old buffers.
   * @private
   */
  function readLinkTrailer(arr16, wordStart) {
    try {
      if (arr16[wordStart] !== LINK_TRAILER_MAGIC_LOW ||
          arr16[wordStart + 1] !== LINK_TRAILER_MAGIC_HIGH ||
          arr16[wordStart + 2] !== LINK_TRAILER_VERSION) {
        return null;
      }
      var cursor = wordStart + 3;
      var linkedLayerCount = arr16[cursor++];
      if (typeof linkedLayerCount !== 'number' || linkedLayerCount < 0) {
        return null;
      }
      var linksByLayer = {};
      for (var l = 0; l < linkedLayerCount; l++) {
        var layerIndex = arr16[cursor++];
        var groupCount = arr16[cursor++];
        if (typeof layerIndex !== 'number' || typeof groupCount !== 'number' || groupCount < 0) {
          return null;
        }
        var groups = [];
        for (var g = 0; g < groupCount; g++) {
          var memberCount = arr16[cursor++];
          if (typeof memberCount !== 'number' || memberCount < 2) {
            return null;
          }
          var members = [];
          for (var m = 0; m < memberCount; m++) {
            members.push(arr16[cursor++]);
          }
          groups.push(members);
        }
        linksByLayer[layerIndex] = groups;
      }
      return linksByLayer;
    } catch (e) {
      return null;
    }
  }

  /**
   * The array buffer serialization-deserialization should only be used when when backing
   * up the animation in memory. If you actually need to dump the animation to a string
   * use the regular serialization helpers.
   *
   * This is due to the lacking support on TypedArray::toString on some browsers.
   * Will revisit the option of using this across the whole project when the APIs are less
   * green.
   *
   */
  ns.ArrayBufferDeserializer = {
    deserialize : function (data, callback) {
      var i;
      var j;
      var buffer = data;
      var arr8 = new Uint8Array(buffer);
      var arr16 = new Uint16Array(arr8.buffer);
      var sub;

      /********/
      /* META */
      /********/
      // Piskel meta
      var modelVersion = arr16[0];
      var width = arr16[1];
      var height = arr16[2];
      var fps = arr16[3];

      // Descriptor meta
      var descriptorNameLength = arr16[4];
      var descriptorDescriptionLength = arr16[5];

      // Layers meta
      var layerCount = arr16[6];

      /********/
      /* DATA */
      /********/
      // Descriptor name
      var descriptorName = '';
      for (i = 0; i < descriptorNameLength; i++) {
        descriptorName += String.fromCharCode(arr16[7 + i]);
      }

      // Descriptor description
      var descriptorDescription = '';
      for (i = 0; i < descriptorDescriptionLength; i++) {
        descriptorDescription = String.fromCharCode(arr16[7 + descriptorNameLength + i]);
      }

      // Layers
      var layerStartIndex = 7 + descriptorNameLength + descriptorDescriptionLength;
      var layers = [];
      var layer;
      for (i = 0; i < layerCount; i++) {
        layer = {};
        var frames = [];

        // Meta
        var layerNameLength = arr16[layerStartIndex];
        var opacity =  arr16[layerStartIndex + 1] / 65535;
        var frameCount = arr16[layerStartIndex + 2];
        var dataUriLengthFirstHalf = arr16[layerStartIndex + 3];
        var dataUriLengthSecondHalf = arr16[layerStartIndex + 4];
        var dataUriLength = (dataUriLengthSecondHalf >>> 0) | (dataUriLengthFirstHalf << 16 >>> 0);

        // Name
        var layerName = '';
        for (j = 0; j < layerNameLength; j++) {
          layerName += String.fromCharCode(arr16[layerStartIndex + 5 + j]);
        }

        // Data URI
        var dataUri = '';
        for (j = 0; j < dataUriLength; j++) {
          dataUri += String.fromCharCode(arr8[(layerStartIndex + 5 + layerNameLength) * 2 + j]);
        }
        dataUri = 'data:image/png;base64,' + dataUri;

        layerStartIndex += Math.ceil(5 + layerNameLength + (dataUriLength / 2));

        layer.name = layerName;
        layer.opacity = opacity;
        layer.frameCount = frameCount;
        layer.dataUri = dataUri;
        layers.push(layer);
      }

      // Optional linked-cel trailer at the end of the legacy layer regions.
      // null for legacy buffers without linkage information -> all slots independent.
      var linkTrailer = readLinkTrailer(arr16, layerStartIndex);

      var descriptor = new pskl.model.piskel.Descriptor(descriptorName, descriptorDescription);
      var piskel = new pskl.model.Piskel(width, height, fps, descriptor);
      var loadedLayers = 0;

      var loadLayerImage = function(layer, cb) {
        var image = new Image();
        image.onload = function() {
          var frames = pskl.utils.FrameUtils.createFramesFromSpritesheet(this, layer.frameCount);
          frames.forEach(function (frame) {
            layer.model.addFrame(frame);
          });

          // Rebuild this layer's linked-cel groups from the trailer. Each load
          // creates fresh frames and fresh LinkGroup objects, so the restored
          // cels never share buffers with the source document or another load.
          if (layer.linkedGroups) {
            layer.model.applyLinkedCels(layer.linkedGroups);
          }

          loadedLayers++;
          if (loadedLayers == layerCount) {
            cb(piskel);
          }
        };
        image.src = layer.dataUri;
      };

      for (i = 0; i < layerCount; i++) {
        layer = layers[i];
        var nlayer = new pskl.model.Layer(layer.name);
        layer.model = nlayer;
        nlayer.setOpacity(layer.opacity);
        layer.linkedGroups = linkTrailer ? linkTrailer[i] : null;
        piskel.addLayer(nlayer);

        loadLayerImage.bind(this, layer, callback)();
      }
    }
  };
})();
