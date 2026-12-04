(function () {
  var ns = $.namespace('pskl.utils.serialization.arraybuffer');

  /**
   * Read the optional linked-cel trailer written by ArrayBufferSerializer.
   * Returns the per-layer group table (see LinkedCels.serializeGroups) or []
   * when the buffer has no trailer (legacy history snapshots / old data).
   * Trailer layout: [ASCII JSON payload][magic 'PLK1'][uint32 LE payload length].
   * @param  {Uint8Array} arr8
   * @return {Array<Array<Array<Number>>>}
   */
  var readLinkedCelTrailer_ = function (arr8) {
    try {
      var total = arr8.length;
      if (total < 8) {
        return [];
      }
      var payloadLength = arr8[total - 4] +
        arr8[total - 3] * 256 +
        arr8[total - 2] * 65536 +
        arr8[total - 1] * 16777216;
      var magicOffset = total - 8;
      var hasMagic = arr8[magicOffset] === 0x50 &&
        arr8[magicOffset + 1] === 0x4c &&
        arr8[magicOffset + 2] === 0x4b &&
        arr8[magicOffset + 3] === 0x31;
      if (!hasMagic || payloadLength <= 0 || magicOffset - payloadLength < 0) {
        return [];
      }
      var payload = '';
      var payloadStart = magicOffset - payloadLength;
      for (var i = 0; i < payloadLength; i++) {
        payload += String.fromCharCode(arr8[payloadStart + i]);
      }
      var groups = JSON.parse(payload);
      return Array.isArray(groups) ? groups : [];
    } catch (error) {
      console.error('Failed to read linked-cel trailer, treating all frames as independent', error);
      return [];
    }
  };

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

      // Linked-cel groups appended as a trailer (absent in legacy buffers).
      var linkedGroups = readLinkedCelTrailer_(arr8);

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

          loadedLayers++;
          if (loadedLayers == layerCount) {
            // Re-establish linked cels after every layer's frames are decoded.
            pskl.model.LinkedCels.applyGroups(piskel, linkedGroups);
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
        piskel.addLayer(nlayer);

        loadLayerImage.bind(this, layer, callback)();
      }
    }
  };
})();
