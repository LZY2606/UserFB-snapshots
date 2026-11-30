"use strict";

const OggOpusEncoder = function( config, Module ){

  if ( !Module ) {
    throw new Error('Module with exports required to initialize an encoder instance');
  }

  this.config = Object.assign({
    encoderApplication: 2049, // 2048 = Voice (Lower fidelity)
                              // 2049 = Full Band Audio (Highest fidelity)
                              // 2051 = Restricted Low Delay (Lowest latency)
    encoderFrameSize: 20, // Specified in ms.
    encoderSampleRate: 48000, // Desired encoding sample rate. Audio will be resampled
    maxFramesPerPage: 40, // Tradeoff latency with overhead
    numberOfChannels: 1,
    originalSampleRate: 44100,
    resampleQuality: 3, // Value between 0 and 10 inclusive. 10 being highest quality.
    serial: Math.floor(Math.random() * 4294967296)
  }, config );

  this._opus_encoder_create = Module._opus_encoder_create;
  this._opus_encoder_destroy = Module._opus_encoder_destroy;
  this._opus_encoder_ctl = Module._opus_encoder_ctl;
  this._speex_resampler_process_interleaved_float = Module._speex_resampler_process_interleaved_float;
  this._speex_resampler_init = Module._speex_resampler_init;
  this._speex_resampler_destroy = Module._speex_resampler_destroy;
  this._opus_encode_float = Module._opus_encode_float;
  this._free = Module._free;
  this._malloc = Module._malloc;
  this.HEAPU8 = Module.HEAPU8;
  this.HEAP32 = Module.HEAP32;
  this.HEAPF32 = Module.HEAPF32;

  // Libopus algorithmic lookahead at 48kHz (6.5ms). OPUS_GET_LOOKAHEAD is not
  // exported by this build, and the value is fixed for the CELT modes used here.
  // Ogg Opus granule positions and OpusHead pre-skip are always 48kHz units.
  this.preSkip = 312;

  // Resampling is only needed when the input rate differs from the codec rate.
  this.resampling = this.config.originalSampleRate !== this.config.encoderSampleRate;

  // Cumulative frame accounting. Counters advance by the real frame count of
  // each accepted message, never by an inferred block length.
  this.totalInputFrames = 0;     // per-channel frames accepted from the recorder
  this.resampledFrameCount = 0;  // per-channel frames produced by the resampler
  this.encodedPackets = 0;       // Opus packets handed to the Ogg layer

  this.pageIndex = 0;
  this.granulePosition = 0;
  this.segmentData = new Uint8Array( 65025 ); // Maximum length of oggOpus data
  this.segmentDataIndex = 0;
  this.segmentTable = new Uint8Array( 255 ); // Maximum data segments
  this.segmentTableIndex = 0;
  this.framesInPage = 0;

  this.initChecksumTable();
  this.initCodec();
  this.initResampler();
};

// Encode one message worth of channel buffers. Every message carries its own
// real frame count, so variable quantum sizes stream through the same fixed
// windows as fixed size blocks.
OggOpusEncoder.prototype.encode = function( buffers ) {

  if ( !Array.isArray( buffers ) || buffers.length !== this.config.numberOfChannels ) {
    throw new Error( 'Expected ' + this.config.numberOfChannels +
      ' channel buffer(s) but received ' + ( buffers ? buffers.length : 0 ) );
  }

  var frameCount = buffers[0].length;
  for ( var channel = 1; channel < buffers.length; channel++ ) {
    if ( !buffers[channel] || buffers[channel].length !== frameCount ) {
      throw new Error( 'Channel buffer length mismatch: every channel must carry the same number of frames' );
    }
  }

  // Empty blocks carry no audio and must not advance any counter or buffer.
  if ( frameCount === 0 ) {
    return [];
  }

  this.totalInputFrames += frameCount;

  var exportPages = [];
  var offset = 0;

  while ( offset < frameCount ) {

    if ( this.resampling ) {

      // Top up the fixed pre-resampler window from this message, then pump.
      var inputRoom = this.resampleSamplesPerChannel - this.inputFifoFrames;
      if ( inputRoom === 0 ) {
        // A full FIFO that the resampler cannot drain means no forward progress.
        throw new Error( 'Resampler stalled with a full input buffer' );
      }
      var inputChunk = Math.min( inputRoom, frameCount - offset );
      this.appendInterleaved( this.inputFifo, this.inputFifoFrames, buffers, offset, inputChunk );
      this.inputFifoFrames += inputChunk;
      offset += inputChunk;
      exportPages = exportPages.concat( this.pumpResampler() );
    }
    else {

      // Same rate: the message feeds the encoder frame FIFO directly.
      var outputChunk = Math.min( this.encoderSamplesPerChannel - this.outputFifoFrames, frameCount - offset );
      this.appendInterleaved( this.outputFifo, this.outputFifoFrames, buffers, offset, outputChunk );
      this.outputFifoFrames += outputChunk;
      offset += outputChunk;

      while ( this.outputFifoFrames >= this.encoderSamplesPerChannel ) {
        exportPages = exportPages.concat( this.encodePacket() );
      }
    }
  }

  return exportPages;
};

// Interleave frameCount frames of the channel buffers starting at offset into
// the interleaved destination starting at destinationFrame.
OggOpusEncoder.prototype.appendInterleaved = function( destination, destinationFrame, buffers, offset, frameCount ) {
  var channels = this.config.numberOfChannels;
  for ( var i = 0; i < frameCount; i++ ) {
    for ( var channel = 0; channel < channels; channel++ ) {
      destination[ ( destinationFrame + i ) * channels + channel ] = buffers[channel][ offset + i ];
    }
  }
};

// Drive the resampler until the retained input FIFO is empty. The resampler
// reports how many input frames it actually consumed and how many output
// frames it produced; half-full input and output windows are both retained,
// so old samples are never replayed and output is never dropped.
OggOpusEncoder.prototype.pumpResampler = function() {
  var exportPages = [];
  var channels = this.config.numberOfChannels;
  var inputWindow = this.resampleSamplesPerChannel;
  var outputWindow = this.encoderSamplesPerChannel;

  while ( this.inputFifoFrames > 0 ) {

    // Free output room before asking the resampler for more frames.
    if ( this.outputFifoFrames === outputWindow ) {
      exportPages = exportPages.concat( this.encodePacket() );
    }

    var inputFrames = Math.min( this.inputFifoFrames, inputWindow );
    var outputCapacity = Math.min( outputWindow - this.outputFifoFrames, outputWindow );

    this.HEAPF32.set(
      this.inputFifo.subarray( 0, inputFrames * channels ),
      this.resampleBufferPointer >> 2
    );
    this.HEAP32[ this.resampleSamplesPerChannelPointer >> 2 ] = inputFrames;
    this.HEAP32[ this.encoderSamplesPerChannelPointer >> 2 ] = outputCapacity;

    this._speex_resampler_process_interleaved_float(
      this.resampler,
      this.resampleBufferPointer, this.resampleSamplesPerChannelPointer,
      this.encoderBufferPointer, this.encoderSamplesPerChannelPointer
    );

    var consumed = this.HEAP32[ this.resampleSamplesPerChannelPointer >> 2 ];
    var produced = this.HEAP32[ this.encoderSamplesPerChannelPointer >> 2 ];

    // With output room available a stalled resampler needs more input; retain
    // everything and let the next message make progress.
    if ( consumed === 0 && produced === 0 ) {
      break;
    }

    this.resampledFrameCount += produced;

    if ( produced > 0 ) {
      this.outputFifo.set(
        this.HEAPF32.subarray( this.encoderBufferPointer >> 2,
          ( this.encoderBufferPointer >> 2 ) + produced * channels ),
        this.outputFifoFrames * channels
      );
      this.outputFifoFrames += produced;
    }

    // Retain only the unconsumed input tail, compacted to the window head.
    if ( consumed < inputFrames ) {
      this.inputFifo.copyWithin( 0, consumed * channels, inputFrames * channels );
    }
    this.inputFifoFrames -= consumed;

    while ( this.outputFifoFrames >= outputWindow ) {
      exportPages = exportPages.concat( this.encodePacket() );
    }
  }

  return exportPages;
};

// Encode exactly one full encoder frame from the head of the output FIFO.
OggOpusEncoder.prototype.encodePacket = function() {
  var frameSize = this.encoderSamplesPerChannel;
  var channels = this.config.numberOfChannels;

  this.HEAPF32.set(
    this.outputFifo.subarray( 0, frameSize * channels ),
    this.encoderBufferPointer >> 2
  );
  this.outputFifo.copyWithin( 0, frameSize * channels, this.outputFifoFrames * channels );
  this.outputFifoFrames -= frameSize;

  var packetLength = this._opus_encode_float(
    this.encoder, this.encoderBufferPointer, frameSize,
    this.encoderOutputPointer, this.encoderOutputMaxLength
  );

  if ( packetLength < 0 ) {
    throw new Error( 'Opus encoding failed with error code ' + packetLength );
  }

  this.encodedPackets++;
  var exportPages = this.segmentPacket( packetLength );

  this.framesInPage++;
  if ( this.framesInPage >= this.config.maxFramesPerPage ) {
    exportPages.push( this.generatePage() );
  }

  return exportPages;
};

OggOpusEncoder.prototype.destroy = function() {
  if ( this.encoder ) {
    this._free(this.encoderSamplesPerChannelPointer);
    delete this.encoderSamplesPerChannelPointer;
    this._free(this.encoderBufferPointer);
    delete this.encoderBufferPointer;
    this._free(this.encoderOutputPointer);
    delete this.encoderOutputPointer;
    if ( this.resampler ) {
      this._free(this.resampleSamplesPerChannelPointer);
      delete this.resampleSamplesPerChannelPointer;
      this._free(this.resampleBufferPointer);
      delete this.resampleBufferPointer;
      this._speex_resampler_destroy(this.resampler);
      delete this.resampler;
    }
    this._opus_encoder_destroy(this.encoder);
    delete this.encoder;
  }
};

// Emit a page boundary without discarding the retained samples; the partial
// input and output FIFOs hold valid audio that still belongs to the recording.
OggOpusEncoder.prototype.flush = function() {
  if ( this.framesInPage ) {
    return this.generatePage();
  }
};

OggOpusEncoder.prototype.encodeFinalFrame = function() {
  var exportPages = [];
  var frameSize = this.encoderSamplesPerChannel;
  var channels = this.config.numberOfChannels;

  // Playable length in encoder-rate frames. 44.1kHz input maps through the
  // exact 160/147 ratio; same rate input keeps its frame count.
  var inputFrames = this.totalInputFrames;
  var targetFrames = this.resampling
    ? Math.floor( inputFrames * this.config.encoderSampleRate / this.config.originalSampleRate )
    : inputFrames;

  // Ogg granules and OpusHead pre-skip are always 48kHz units. A packet spans
  // frameSize encoder-rate frames, i.e. 48 * encoderFrameSize ms of granules.
  var granulePerPacket = 48 * this.config.encoderFrameSize;
  var targetGranule = Math.round( targetFrames * 48000 / this.config.encoderSampleRate );

  if ( this.resampling ) {

    // Feed zero padding through the retained resampler state until every valid
    // output frame has appeared. The padding itself is not counted as sound.
    var drainIterations = 0;
    while ( this.resampledFrameCount < targetFrames ) {
      if ( ++drainIterations > 8 ) {
        throw new Error( 'Resampler failed to drain the final input frames' );
      }
      for ( var i = this.inputFifoFrames; i < this.resampleSamplesPerChannel; i++ ) {
        for ( var channel = 0; channel < channels; channel++ ) {
          this.inputFifo[ i * channels + channel ] = 0;
        }
      }
      this.inputFifoFrames = this.resampleSamplesPerChannel;
      exportPages = exportPages.concat( this.pumpResampler() );
    }

    // The resampler can overshoot the rational target by a single frame; any
    // output beyond targetFrames is end-trimmed rather than encoded as sound.
    if ( this.resampledFrameCount > targetFrames ) {
      this.outputFifoFrames = Math.max( 0,
        this.outputFifoFrames - ( this.resampledFrameCount - targetFrames ) );
      this.resampledFrameCount = targetFrames;
    }
  }

  // Packet timeline includes the encoder delay (pre-skip) ahead of the sound.
  // One packet is always emitted so decoders can realize the delay, even when
  // the recording is shorter than the pre-skip or contains no input at all.
  var targetPackets = Math.max( 1,
    Math.ceil( ( targetGranule + this.preSkip ) / granulePerPacket ) );

  while ( this.encodedPackets < targetPackets ) {

    // Only frames up to targetFrames are valid sound; the remainder of the
    // final packet is internal zero padding, not playable audio.
    var validFrames = Math.max( 0,
      Math.min( this.outputFifoFrames, targetFrames - this.encodedPackets * frameSize ) );

    for ( var frame = validFrames; frame < frameSize; frame++ ) {
      for ( var padChannel = 0; padChannel < channels; padChannel++ ) {
        this.outputFifo[ frame * channels + padChannel ] = 0;
      }
    }
    this.outputFifoFrames = frameSize;

    exportPages = exportPages.concat( this.encodePacket() );
  }

  // The end-of-stream granule is pinned to pre-skip + playable length, so the
  // Ogg page count reflects trimming instead of raw padded packet boundaries.
  this.headerType += 4;
  exportPages.push( this.generatePage( targetGranule + this.preSkip ) );
  return exportPages;
};

OggOpusEncoder.prototype.getChecksum = function( data ){
  var checksum = 0;
  for ( var i = 0; i < data.length; i++ ) {
    checksum = (checksum << 8) ^ this.checksumTable[ ((checksum>>>24) & 0xff) ^ data[i] ];
  }
  return checksum >>> 0;
};

OggOpusEncoder.prototype.generateCommentPage = function(){
  var segmentDataView = new DataView( this.segmentData.buffer );
  segmentDataView.setUint32( 0, 1937076303, true ) // Magic Signature 'Opus'
  segmentDataView.setUint32( 4, 1936154964, true ) // Magic Signature 'Tags'
  segmentDataView.setUint32( 8, 10, true ); // Vendor Length
  segmentDataView.setUint32( 12, 1868784978, true ); // Vendor name 'Reco'
  segmentDataView.setUint32( 16, 1919247474, true ); // Vendor name 'rder'
  segmentDataView.setUint16( 20, 21322, true ); // Vendor name 'JS'
  segmentDataView.setUint32( 22, 0, true ); // User Comment List Length
  this.segmentTableIndex = 1;
  this.segmentDataIndex = this.segmentTable[0] = 26;
  this.headerType = 0;
  return this.generatePage();
};

OggOpusEncoder.prototype.generateIdPage = function(){
  var segmentDataView = new DataView( this.segmentData.buffer );
  segmentDataView.setUint32( 0, 1937076303, true ) // Magic Signature 'Opus'
  segmentDataView.setUint32( 4, 1684104520, true ) // Magic Signature 'Head'
  segmentDataView.setUint8( 8, 1, true ); // Version
  segmentDataView.setUint8( 9, this.config.numberOfChannels, true ); // Channel count
  segmentDataView.setUint16( 10, this.preSkip, true ); // pre-skip aligned with the encoder delay
  segmentDataView.setUint32( 12, this.config.originalSampleRateOverride || this.config.originalSampleRate, true ); // original sample rate
  segmentDataView.setUint16( 16, 0, true ); // output gain
  segmentDataView.setUint8( 18, 0, true ); // channel map 0 = mono or stereo
  this.segmentTableIndex = 1;
  this.segmentDataIndex = this.segmentTable[0] = 19;
  this.headerType = 2;
  return this.generatePage();
};

OggOpusEncoder.prototype.generatePage = function( granuleOverride ){
  var granulePosition;
  if ( granuleOverride !== undefined ) {
    granulePosition = granuleOverride;
  }
  else {
    granulePosition = ( this.lastPositiveGranulePosition === this.granulePosition) ? -1 : this.granulePosition;
  }
  var pageBuffer = new ArrayBuffer(  27 + this.segmentTableIndex + this.segmentDataIndex );
  var pageBufferView = new DataView( pageBuffer );
  var page = new Uint8Array( pageBuffer );

  pageBufferView.setUint32( 0, 1399285583, true); // Capture Pattern starts all page headers 'OggS'
  pageBufferView.setUint8( 4, 0, true ); // Version
  pageBufferView.setUint8( 5, this.headerType, true ); // 1 = continuation, 2 = beginning of stream, 4 = end of stream

  // Number of samples upto and including this page at 48000Hz, into signed 64 bit Little Endian integer
  // Javascript Number maximum value is 53 bits or 2^53 - 1
  pageBufferView.setUint32( 6, granulePosition, true );
  if (granulePosition < 0) {
    pageBufferView.setInt32( 10, Math.ceil(granulePosition/4294967297) - 1, true );
  }
  else {
    pageBufferView.setInt32( 10, Math.floor(granulePosition/4294967296), true );
  }

  pageBufferView.setUint32( 14, this.config.serial, true ); // Bitstream serial number
  pageBufferView.setUint32( 18, this.pageIndex++, true ); // Page sequence number
  pageBufferView.setUint8( 26, this.segmentTableIndex, true ); // Number of segments in page.
  page.set( this.segmentTable.subarray(0, this.segmentTableIndex), 27 ); // Segment Table
  page.set( this.segmentData.subarray(0, this.segmentDataIndex), 27 + this.segmentTableIndex ); // Segment Data
  pageBufferView.setUint32( 22, this.getChecksum( page ), true ); // Checksum

  var exportPage = { message: 'page', page: page, samplePosition: granulePosition };
  this.segmentTableIndex = 0;
  this.segmentDataIndex = 0;
  this.framesInPage = 0;
  if ( granulePosition > 0 ) {
    this.lastPositiveGranulePosition = granulePosition;
  }

  return exportPage;
};

OggOpusEncoder.prototype.initChecksumTable = function(){
  this.checksumTable = [];
  for ( var i = 0; i < 256; i++ ) {
    var r = i << 24;
    for ( var j = 0; j < 8; j++ ) {
      r = ((r & 0x80000000) != 0) ? ((r << 1) ^ 0x04c11db7) : (r << 1);
    }
    this.checksumTable[i] = (r & 0xffffffff);
  }
};

OggOpusEncoder.prototype.setOpusControl = function( control, value ){
  var location = this._malloc( 4 );
  this.HEAP32[ location >> 2 ] = value;
  this._opus_encoder_ctl( this.encoder, control, location );
  this._free( location );
};

OggOpusEncoder.prototype.initCodec = function() {
  var errLocation = this._malloc( 4 );
  this.encoder = this._opus_encoder_create( this.config.encoderSampleRate, this.config.numberOfChannels, this.config.encoderApplication, errLocation );
  this._free( errLocation );

  if ( this.config.encoderBitRate ) {
    this.setOpusControl( 4002, this.config.encoderBitRate );
  }

  if ( this.config.encoderComplexity ) {
    this.setOpusControl( 4010, this.config.encoderComplexity );
  }

  this.encoderSamplesPerChannel = this.config.encoderSampleRate * this.config.encoderFrameSize / 1000;
  this.encoderSamplesPerChannelPointer = this._malloc( 4 );
  this.HEAP32[ this.encoderSamplesPerChannelPointer >> 2 ] = this.encoderSamplesPerChannel;

  this.encoderBufferLength = this.encoderSamplesPerChannel * this.config.numberOfChannels;
  this.encoderBufferPointer = this._malloc( this.encoderBufferLength * 4 ); // 4 bytes per sample
  this.encoderBuffer = this.HEAPF32.subarray( this.encoderBufferPointer >> 2, (this.encoderBufferPointer >> 2) + this.encoderBufferLength );

  this.encoderOutputMaxLength = 4000;
  this.encoderOutputPointer = this._malloc( this.encoderOutputMaxLength );
  this.encoderOutputBuffer = this.HEAPU8.subarray( this.encoderOutputPointer, this.encoderOutputPointer + this.encoderOutputMaxLength );

  // Fixed-capacity FIFO holding at most one partial encoder frame. It never
  // grows with recording length.
  this.outputFifo = new Float32Array( this.encoderBufferLength );
  this.outputFifoFrames = 0;
};

OggOpusEncoder.prototype.initResampler = function() {
  if ( !this.resampling ) {
    return;
  }

  var errLocation = this._malloc( 4 );
  this.resampler = this._speex_resampler_init( this.config.numberOfChannels, this.config.originalSampleRate, this.config.encoderSampleRate, this.config.resampleQuality, errLocation );
  this._free( errLocation );

  this.resampleSamplesPerChannel = this.config.originalSampleRate * this.config.encoderFrameSize / 1000;
  this.resampleSamplesPerChannelPointer = this._malloc( 4 );
  this.HEAP32[ this.resampleSamplesPerChannelPointer >> 2 ] = this.resampleSamplesPerChannel;

  this.resampleBufferLength = this.resampleSamplesPerChannel * this.config.numberOfChannels;
  this.resampleBufferPointer = this._malloc( this.resampleBufferLength * 4 ); // 4 bytes per sample
  this.resampleBuffer = this.HEAPF32.subarray( this.resampleBufferPointer >> 2, (this.resampleBufferPointer >> 2) + this.resampleBufferLength );

  // Fixed-capacity FIFO holding at most one partial resampler input window.
  this.inputFifo = new Float32Array( this.resampleBufferLength );
  this.inputFifoFrames = 0;
};

// Compatibility helper: interleave a complete set of channel buffers.
OggOpusEncoder.prototype.interleave = function( buffers ) {
  var frameCount = buffers[0].length;
  var interleaved = new Float32Array( frameCount * this.config.numberOfChannels );
  this.appendInterleaved( interleaved, 0, buffers, 0, frameCount );
  return interleaved;
};

OggOpusEncoder.prototype.segmentPacket = function( packetLength ) {
  var packetIndex = 0;
  var exportPages = [];

  while ( packetLength >= 0 ) {

    if ( this.segmentTableIndex === 255 ) {
      exportPages.push( this.generatePage() );
      this.headerType = 1;
    }

    var segmentLength = Math.min( packetLength, 255 );
    this.segmentTable[ this.segmentTableIndex++ ] = segmentLength;
    this.segmentData.set( this.encoderOutputBuffer.subarray( packetIndex, packetIndex + segmentLength ), this.segmentDataIndex );
    this.segmentDataIndex += segmentLength;
    packetIndex += segmentLength;
    packetLength -= 255;
  }

  this.granulePosition += ( 48 * this.config.encoderFrameSize );
  if ( this.segmentTableIndex === 255 ) {
    exportPages.push( this.generatePage() );
    this.headerType = 0;
  }

  return exportPages;
};

// Run in AudioWorkletGlobal scope
if (typeof registerProcessor === 'function') {

  class EncoderWorklet extends AudioWorkletProcessor {

    constructor(){
      super();
      this.continueProcess = true;
      this.port.onmessage = ({ data }) => {
        if (this.encoder) {
          switch( data['command'] ){

            case 'getHeaderPages':
              this.postPage(this.encoder.generateIdPage());
              this.postPage(this.encoder.generateCommentPage());
              break;

            case 'done':
              this.encoder.encodeFinalFrame().forEach(pageData => this.postPage(pageData));
              this.encoder.destroy();
              delete this.encoder;
              this.port.postMessage( {message: 'done'} );
              break;

            case 'flush':
              this.postPage(this.encoder.flush());
              this.port.postMessage( {message: 'flushed'} );
              break;

            default:
              // Ignore any unknown commands and continue recieving commands
          }
        }

        switch( data['command'] ){

          case 'close':
            this.continueProcess = false;
            break;

          case 'init':
            this.encoder = new OggOpusEncoder( data, Module );
            this.port.postMessage( {message: 'ready'} );
            break;

          default:
            // Ignore any unknown commands and continue recieving commands
        }
      }
    }

    process(inputs) {
      if (this.encoder && inputs[0] && inputs[0].length && inputs[0][0] && inputs[0][0].length) {
        try {
          // Each render quantum is ingested by its own real frame count.
          this.encoder.encode( inputs[0] ).forEach(pageData => this.postPage(pageData));
        }
        catch (error) {
          this.port.postMessage( { message: 'error', error: error.message } );
        }
      }
      return this.continueProcess;
    }

    postPage(pageData) {
      if (pageData) {
        this.port.postMessage( pageData, [pageData.page.buffer] );
      }
    }
  }

  registerProcessor('encoder-worklet', EncoderWorklet);
}

// run in scriptProcessor worker scope
else {
  var encoder;
  var postPageGlobal = (pageData) => {
    if (pageData) {
      postMessage( pageData, [pageData.page.buffer] );
    }
  }

  onmessage = ({ data }) => {
    if (encoder) {
      switch( data['command'] ){

        case 'encode':
          try {
            encoder.encode( data['buffers'] ).forEach(pageData => postPageGlobal(pageData));
          }
          catch (error) {
            postMessage( { message: 'error', error: error.message } );
          }
          break;

        case 'getHeaderPages':
          postPageGlobal(encoder.generateIdPage());
          postPageGlobal(encoder.generateCommentPage());
          break;

        case 'done':
          encoder.encodeFinalFrame().forEach(pageData => postPageGlobal(pageData));
          encoder.destroy();
          encoder = null;
          postMessage( {message: 'done'} );
          break;

        case 'flush':
          postPageGlobal(encoder.flush());
          postMessage( {message: 'flushed'} );
          break;

        default:
          // Ignore any unknown commands and continue recieving commands
      }
    }

    switch( data['command'] ){

      case 'close':
        close();
        break;

      case 'init':
        encoder = new OggOpusEncoder( data, Module );
        postMessage( {message: 'ready'} );
        break;

      default:
        // Ignore any unknown commands and continue recieving commands
    }
  };
}


// Exports for unit testing.
var module = module || {};
module.exports = {
  Module: Module,
  OggOpusEncoder: OggOpusEncoder
};
