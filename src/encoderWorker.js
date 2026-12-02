"use strict";

/*
 * Frame-accurate Ogg Opus encoder worker.
 *
 * Both capture entries feed the exact same OggOpusEncoder flow:
 *   - AudioWorkletProcessor.process() passes inputs[0] (one Float32Array per
 *     channel) straight into encoder.encode().
 *   - The ScriptProcessor worker 'encode' message passes data.buffers the same
 *     way.
 *
 * A message is always described by its REAL per-channel frame count
 * (buffers[0].length). The channel length is never inferred from the first
 * block and then reused, so devices that switch callback quantum (short tails
 * after a long block or long blocks after short ones) cannot cross-wire
 * samples. Every channel of a message must have the same length; a mismatch is
 * an explicit error. Empty blocks do not advance any counter.
 *
 * Resampling is a streaming pipeline. Each call into speex reports the number
 * of input frames actually consumed and output frames actually produced; the
 * unconsumed input tail and the sub-frame output remainder are retained in
 * fixed-size buffers. Opus is only called once a full encoding frame (20 ms at
 * the encoder rate) has been accumulated. At finalize the last valid samples
 * are handed to Opus with internal zero padding to complete the tail packet.
 *
 * Buffer capacities are fixed windows derived from the configured frame size
 * and sample rates; nothing here grows with recording duration.
 *
 * Granule accounting follows the task contract:
 *   playable48(N) = floor(N * 48000 / originalSampleRate)  (44.1k -> 48k),
 *                   or N when input and encoder rate are the same.
 * The OpusHead pre-skip is recorded as OPUS_HEAD_PRE_SKIP and the final (EOS)
 * page granule is set to preSkip + playable48(N), so
 *   lastPageGranule - OpusHeadPreSkip === playable48(N).
 * Tail zero padding, encoder delay alignment and end trimming never count as
 * valid sound. The rule holds for exact-packet inputs and for recordings
 * shorter than the pre-skip.
 */

var OPUS_HEAD_PRE_SKIP = 3840; // 80 ms at 48 kHz, matches the OpusHead field below

var OggOpusEncoder = function( config, Module ){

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

  this.pageIndex = 0;
  this.granulePosition = 0; // Cumulative 48 kHz frames represented by encoded packets
  this.segmentData = new Uint8Array( 65025 ); // Maximum length of oggOpus data
  this.segmentDataIndex = 0;
  this.segmentTable = new Uint8Array( 255 ); // Maximum data segments
  this.segmentTableIndex = 0;
  this.framesInPage = 0;
  this.headerType = 0;

  // Fixed timing windows (per channel frames).
  this.frameMs = this.config.encoderFrameSize;
  this.preSkip = typeof this.config.opusPreSkip === 'number' ? this.config.opusPreSkip : OPUS_HEAD_PRE_SKIP;
  this.opusFrameSamples = Math.round( this.config.encoderSampleRate * this.frameMs / 1000 );
  this.granuleFrameIncrement = Math.round( 48000 * this.frameMs / 1000 ); // Ogg granules are always 48 kHz
  this.resampleInputWindow = Math.round( this.config.originalSampleRate * this.frameMs / 1000 );

  // Authoritative cumulative input counter (per-channel frames across all
  // non-empty messages).
  this.totalInputFrames = 0;
  // Actual 48/encoder-rate frames produced by the resampler (diagnostic +
  // ensures the output accumulator accounting is grounded in real values).
  this.resampledOutputFrames = 0;

  // Half-full input residual: interleaved frames the resampler did not consume
  // from the last offered window. Capacity is one fixed input window.
  this._inputCarry = new Float32Array( this.resampleInputWindow * this.config.numberOfChannels );
  this._inputCarryFrames = 0;

  // Half-full output residual: interleaved encoder-rate frames produced by the
  // resampler but not yet assembled into a full Opus frame. At most
  // (opusFrameSamples - 1) frames are retained between calls; the buffer holds
  // two windows so an appended resampler result never overruns.
  this._outputAccumulator = new Float32Array( this.opusFrameSamples * 2 * this.config.numberOfChannels );
  this._outputAccumulatorFrames = 0;

  this.initChecksumTable();
  this.initCodec();
  this.initResampler();

  // Compatibility alias: the mono fast path hands back the single channel
  // array; the stereo prototype interleaves by the message's real length.
  if ( this.config.numberOfChannels === 1 ) {
    this.interleave = function( buffers ) { return buffers[ 0 ]; };
  }
};

/*
 * Validate one incoming message. Returns its real per-channel frame count and
 * throws an explicit Error when channels are missing or have unequal lengths.
 */
OggOpusEncoder.prototype.validateBuffers = function( buffers ) {
  var channels = this.config.numberOfChannels;

  if ( !buffers || typeof buffers.length !== 'number' ) {
    throw new Error( 'encode: buffers must be an array of channel sample arrays' );
  }
  if ( buffers.length < channels ) {
    throw new Error( 'encode: expected ' + channels + ' channel array(s), received ' + buffers.length );
  }

  var first = buffers[ 0 ];
  if ( !first || typeof first.length !== 'number' ) {
    throw new Error( 'encode: channel 0 is not a sample array' );
  }
  var frameCount = first.length;
  if ( !Number.isInteger( frameCount ) || frameCount < 0 ) {
    throw new Error( 'encode: invalid channel frame count ' + frameCount );
  }

  for ( var channel = 1; channel < channels; channel++ ) {
    var current = buffers[ channel ];
    if ( !current || typeof current.length !== 'number' ) {
      throw new Error( 'encode: channel ' + channel + ' is not a sample array' );
    }
    if ( current.length !== frameCount ) {
      throw new Error(
        'encode: channel length mismatch in message: channel 0 has ' + frameCount +
        ' frames but channel ' + channel + ' has ' + current.length +
        ' frames. All channels of one message must have the same real frame count.'
      );
    }
  }

  return frameCount;
};

/*
 * Feed one capture message into the shared streaming pipeline.
 * Returns the Ogg pages generated by this call (may be empty).
 */
OggOpusEncoder.prototype.encode = function( buffers ) {

  var frameCount = this.validateBuffers( buffers );

  // Empty blocks do not advance any counter or pipeline state.
  if ( frameCount === 0 ) {
    return [];
  }

  this.totalInputFrames += frameCount;

  var channels = this.config.numberOfChannels;
  var messageOffset = 0;
  var exportPages = [];

  // Walk the message in fixed input windows, always prepending the carried
  // unconsumed tail so every source frame reaches the resampler exactly once
  // and in order.
  while ( messageOffset < frameCount || this._inputCarryFrames > 0 ) {

    var windowFrames = 0;

    if ( this._inputCarryFrames > 0 ) {
      this.resampleBuffer.set(
        this._inputCarry.subarray( 0, this._inputCarryFrames * channels ), 0 );
      windowFrames = this._inputCarryFrames;
      this._inputCarryFrames = 0;
    }

    var takeFromMessage = Math.min( frameCount - messageOffset, this.resampleInputWindow - windowFrames );
    for ( var frame = 0; frame < takeFromMessage; frame++ ) {
      var destination = ( windowFrames + frame ) * channels;
      for ( var channel = 0; channel < channels; channel++ ) {
        this.resampleBuffer[ destination + channel ] = buffers[ channel ][ messageOffset + frame ];
      }
    }
    messageOffset += takeFromMessage;
    windowFrames += takeFromMessage;

    if ( windowFrames === 0 ) {
      break;
    }

    this.processResamplerWindow( windowFrames, exportPages );
  }

  return exportPages;
};

/*
 * Run one resampler window, advance by the ACTUAL consumed/produced counts,
 * retain both half-full residuals and encode every complete Opus frame.
 */
OggOpusEncoder.prototype.processResamplerWindow = function( windowFrames, exportPages ) {

  var channels = this.config.numberOfChannels;

  this.HEAP32[ this.resampleSamplesPerChannelPointer >> 2 ] = windowFrames;
  this.HEAP32[ this.resampleOutputLengthPointer >> 2 ] = this.opusFrameSamples;

  var resampleResult = this._speex_resampler_process_interleaved_float(
    this.resampler,
    this.resampleBufferPointer,
    this.resampleSamplesPerChannelPointer,
    this.resampleOutputPointer,
    this.resampleOutputLengthPointer
  );

  if ( resampleResult !== 0 ) {
    throw new Error( 'speex_resampler_process_interleaved_float failed with code ' + resampleResult );
  }

  var consumed = this.HEAP32[ this.resampleSamplesPerChannelPointer >> 2 ] >>> 0;
  var produced = this.HEAP32[ this.resampleOutputLengthPointer >> 2 ] >>> 0;

  if ( consumed > windowFrames ) {
    throw new Error( 'resampler reported consuming ' + consumed + ' of ' + windowFrames + ' input frames' );
  }
  if ( produced > this.opusFrameSamples ) {
    throw new Error( 'resampler reported producing ' + produced + ' frames, capacity is ' + this.opusFrameSamples );
  }
  if ( consumed === 0 ) {
    throw new Error( 'resampler made no progress consuming the input window' );
  }

  // Retain the unconsumed input tail (half-full input).
  var unconsumed = windowFrames - consumed;
  if ( unconsumed > 0 ) {
    this._inputCarry.set(
      this.resampleBuffer.subarray( consumed * channels, windowFrames * channels ), 0 );
    this._inputCarryFrames = unconsumed;
  } else {
    this._inputCarryFrames = 0;
  }

  // Append the actually produced output to the half-full output accumulator.
  if ( produced > 0 ) {
    this._outputAccumulator.set(
      this.resampleOutputBuffer.subarray( 0, produced * channels ),
      this._outputAccumulatorFrames * channels );
    this._outputAccumulatorFrames += produced;
    this.resampledOutputFrames += produced;
  }

  // Only call Opus once a complete encoding frame is available.
  while ( this._outputAccumulatorFrames >= this.opusFrameSamples ) {

    this.encoderBuffer.set(
      this._outputAccumulator.subarray( 0, this.opusFrameSamples * channels ), 0 );

    var packetLength = this._opus_encode_float(
      this.encoder,
      this.encoderBufferPointer,
      this.opusFrameSamples,
      this.encoderOutputPointer,
      this.encoderOutputMaxLength
    );

    if ( packetLength < 0 ) {
      throw new Error( 'opus_encode_float failed with code ' + packetLength );
    }

    this.emitPacket( packetLength, exportPages );

    var remainingFrames = this._outputAccumulatorFrames - this.opusFrameSamples;
    if ( remainingFrames > 0 ) {
      this._outputAccumulator.copyWithin(
        0, this.opusFrameSamples * channels, this._outputAccumulatorFrames * channels );
    }
    this._outputAccumulatorFrames = remainingFrames;
  }
};

/*
 * Lace one encoded Opus packet into Ogg segments and flush a page when the
 * configured frame count is reached.
 */
OggOpusEncoder.prototype.emitPacket = function( packetLength, exportPages ) {
  exportPages = exportPages || [];
  exportPages.push.apply( exportPages, this.segmentPacket( packetLength ) );

  this.framesInPage++;
  if ( this.framesInPage >= this.config.maxFramesPerPage ) {
    exportPages.push( this.generatePage() );
  }

  return exportPages;
};

OggOpusEncoder.prototype.destroy = function() {
  if ( this.encoder ) {
    this._free( this.encoderSamplesPerChannelPointer );
    delete this.encoderSamplesPerChannelPointer;
    this._free( this.encoderBufferPointer );
    delete this.encoderBufferPointer;
    this._free( this.encoderOutputPointer );
    delete this.encoderOutputPointer;
    this._free( this.resampleSamplesPerChannelPointer );
    delete this.resampleSamplesPerChannelPointer;
    this._free( this.resampleBufferPointer );
    delete this.resampleBufferPointer;
    this._free( this.resampleOutputLengthPointer );
    delete this.resampleOutputLengthPointer;
    this._free( this.resampleOutputPointer );
    delete this.resampleOutputPointer;
    this._speex_resampler_destroy( this.resampler );
    delete this.resampler;
    this._opus_encoder_destroy( this.encoder );
    delete this.encoder;
  }
};

/*
 * Flush the currently buffered Ogg page (used by pause(flush)). The sample
 * pipeline residuals are intentionally kept so a later resume continues the
 * same stream without re-consuming or dropping samples.
 */
OggOpusEncoder.prototype.flush = function() {
  var exportPage;
  if ( this.framesInPage > 0 ) {
    exportPage = this.generatePage();
  }
  return exportPage;
};

/*
 * End of recording: hand over the last valid samples, zero-pad the final
 * partial frame into a complete Opus packet, then emit the EOS page whose
 * granule is aligned with the OpusHead pre-skip.
 */
OggOpusEncoder.prototype.encodeFinalFrame = function() {
  var exportPages = [];
  var channels = this.config.numberOfChannels;

  // Guard: push any carried input through the resampler. With the encode()
  // loop this is already drained, but keep finalize robust for direct use.
  while ( this._inputCarryFrames > 0 ) {
    var carryFrames = this._inputCarryFrames;
    this.resampleBuffer.set( this._inputCarry.subarray( 0, carryFrames * channels ), 0 );
    this._inputCarryFrames = 0;
    this.processResamplerWindow( carryFrames, exportPages );
  }

  // Emit the tail packet containing the last valid samples plus internal zero
  // padding to a full encoding frame. Padding/delay are not valid sound.
  if ( this._outputAccumulatorFrames > 0 ) {
    this.encoderBuffer.fill( 0 );
    this.encoderBuffer.set(
      this._outputAccumulator.subarray( 0, this._outputAccumulatorFrames * channels ), 0 );

    var packetLength = this._opus_encode_float(
      this.encoder,
      this.encoderBufferPointer,
      this.opusFrameSamples,
      this.encoderOutputPointer,
      this.encoderOutputMaxLength
    );

    if ( packetLength < 0 ) {
      throw new Error( 'opus_encode_float (final frame) failed with code ' + packetLength );
    }

    this.emitPacket( packetLength, exportPages );
    this._outputAccumulatorFrames = 0;
  }

  // The final EOS page carries the authoritative end granule: the playable
  // 48 kHz frame count derived from cumulative input N plus the head pre-skip
  // (encoder delay alignment / end trimming baseline).
  this.headerType += 4; // 4 = end of stream (preserves a possible continuation bit)
  exportPages.push( this.generatePage( this.endGranulePosition() ) );

  return exportPages;
};

/*
 * Playable 48 kHz frames for cumulative input N.
 * 44.1 kHz -> 48 kHz ratio is 48000/44100 = 160/147.
 */
OggOpusEncoder.prototype.playableFrameCount = function() {
  var inputRate = this.config.originalSampleRate;
  if ( inputRate === 48000 || inputRate === this.config.encoderSampleRate ) {
    return this.totalInputFrames;
  }
  return Math.floor( this.totalInputFrames * 48000 / inputRate );
};

OggOpusEncoder.prototype.endGranulePosition = function() {
  return this.preSkip + this.playableFrameCount();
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
  segmentDataView.setUint16( 10, this.preSkip, true ); // pre-skip (80ms at 48kHz)
  segmentDataView.setUint32( 12, this.config.originalSampleRateOverride || this.config.originalSampleRate, true ); // original sample rate
  segmentDataView.setUint16( 16, 0, true ); // output gain
  segmentDataView.setUint8( 18, 0, true ); // channel map 0 = mono or stereo
  this.segmentTableIndex = 1;
  this.segmentDataIndex = this.segmentTable[0] = 19;
  this.headerType = 2;
  return this.generatePage();
};

/*
 * Build one Ogg page.
 * granuleOverride is used by the final EOS page to publish the aligned end
 * position (pre-skip + playable frames). Ordinary pages use the cumulative
 * packet duration granule.
 */
OggOpusEncoder.prototype.generatePage = function( granuleOverride ){
  var granulePosition;
  if ( granuleOverride !== undefined && granuleOverride !== null ) {
    granulePosition = granuleOverride;
  } else {
    granulePosition = ( this.lastPositiveGranulePosition === this.granulePosition ) ? -1 : this.granulePosition;
  }

  var pageBuffer = new ArrayBuffer(  27 + this.segmentTableIndex + this.segmentDataIndex );
  var pageBufferView = new DataView( pageBuffer );
  var page = new Uint8Array( pageBuffer );

  pageBufferView.setUint32( 0, 1399285583, true); // Capture Pattern starts all page headers 'OggS'
  pageBufferView.setUint8( 4, 0, true ); // Version
  pageBufferView.setUint8( 5, this.headerType, true ); // 1 = continuation, 2 = beginning of stream, 4 = end of stream

  // Number of samples upto and including this page at 48000Hz, into signed 64 bit Little Endian integer
  // Javascript Number maximum value is 53 bits or 2^53 - 1
  pageBufferView.setUint32( 6, granulePosition >>> 0, true );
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
  var encoderError = this.HEAP32[ errLocation >> 2 ];
  this._free( errLocation );

  if ( !this.encoder || encoderError !== 0 ) {
    throw new Error( 'opus_encoder_create failed with code ' + encoderError );
  }

  if ( this.config.encoderBitRate ) {
    this.setOpusControl( 4002, this.config.encoderBitRate );
  }

  if ( this.config.encoderComplexity ) {
    this.setOpusControl( 4010, this.config.encoderComplexity );
  }

  this.encoderSamplesPerChannel = this.opusFrameSamples;
  this.encoderSamplesPerChannelPointer = this._malloc( 4 );
  this.HEAP32[ this.encoderSamplesPerChannelPointer >> 2 ] = this.encoderSamplesPerChannel;

  this.encoderBufferLength = this.encoderSamplesPerChannel * this.config.numberOfChannels;
  this.encoderBufferPointer = this._malloc( this.encoderBufferLength * 4 ); // 4 bytes per sample
  this.encoderBuffer = this.HEAPF32.subarray( this.encoderBufferPointer >> 2, (this.encoderBufferPointer >> 2) + this.encoderBufferLength );

  this.encoderOutputMaxLength = 4000;
  this.encoderOutputPointer = this._malloc( this.encoderOutputMaxLength );
  this.encoderOutputBuffer = this.HEAPU8.subarray( this.encoderOutputPointer, this.encoderOutputPointer + this.encoderOutputMaxLength );
};

OggOpusEncoder.prototype.initResampler = function() {
  var errLocation = this._malloc( 4 );
  this.resampler = this._speex_resampler_init( this.config.numberOfChannels, this.config.originalSampleRate, this.config.encoderSampleRate, this.config.resampleQuality, errLocation );
  var resamplerError = this.HEAP32[ errLocation >> 2 ];
  this._free( errLocation );

  if ( !this.resampler || resamplerError !== 0 ) {
    throw new Error( 'speex_resampler_init failed with code ' + resamplerError );
  }

  // Input window passed to the resampler (per-channel frames). The pointer is
  // rewritten on every call with the real window size.
  this.resampleSamplesPerChannel = this.resampleInputWindow;
  this.resampleSamplesPerChannelPointer = this._malloc( 4 );
  this.HEAP32[ this.resampleSamplesPerChannelPointer >> 2 ] = this.resampleSamplesPerChannel;

  this.resampleBufferLength = this.resampleSamplesPerChannel * this.config.numberOfChannels;
  this.resampleBufferPointer = this._malloc( this.resampleBufferLength * 4 ); // 4 bytes per sample
  this.resampleBuffer = this.HEAPF32.subarray( this.resampleBufferPointer >> 2, (this.resampleBufferPointer >> 2) + this.resampleBufferLength );

  // Dedicated resampler output scratch, sized for one full Opus frame. The
  // actual produced count is read back from resampleOutputLengthPointer.
  this.resampleOutputLengthPointer = this._malloc( 4 );
  this.HEAP32[ this.resampleOutputLengthPointer >> 2 ] = this.opusFrameSamples;
  this.resampleOutputPointer = this._malloc( this.opusFrameSamples * this.config.numberOfChannels * 4 );
  this.resampleOutputBuffer = this.HEAPF32.subarray(
    this.resampleOutputPointer >> 2,
    (this.resampleOutputPointer >> 2) + this.opusFrameSamples * this.config.numberOfChannels );
};

/*
 * Stereo (and general channel count) interleaving by the message's REAL frame
 * count. Retained for the documented encoder.interleave interface and for
 * callers that prefer a plain interleaved buffer.
 */
OggOpusEncoder.prototype.interleave = function( buffers, frameCount ) {
  var channels = this.config.numberOfChannels;
  var n = frameCount || ( buffers[ 0 ] && buffers[ 0 ].length ) || 0;

  if ( !this.interleavedBuffers || this.interleavedBuffers.length < n * channels ) {
    this.interleavedBuffers = new Float32Array( n * channels );
  }

  for ( var i = 0; i < n; i++ ) {
    for ( var channel = 0; channel < channels; channel++ ) {
      this.interleavedBuffers[ i * channels + channel ] = buffers[ channel ][ i ];
    }
  }

  return this.interleavedBuffers.subarray( 0, n * channels );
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

  this.granulePosition += this.granuleFrameIncrement;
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
              try {
                this.encoder.encodeFinalFrame().forEach(pageData => this.postPage(pageData));
                this.encoder.destroy();
                delete this.encoder;
                this.port.postMessage( {message: 'done'} );
              } catch ( error ) {
                this.postError( error );
              }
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
            try {
              this.encoder = new OggOpusEncoder( data, Module );
              this.port.postMessage( {message: 'ready'} );
            } catch ( error ) {
              this.postError( error );
            }
            break;

          default:
            // Ignore any unknown commands and continue recieving commands
        }
      }
    }

    process(inputs) {
      if (this.encoder && inputs && inputs[0] && inputs[0].length && inputs[0][0] && inputs[0][0].length) {
        try {
          // inputs[0] is the per-message channel arrays; encode() uses each
          // array's real length and validates equal channel lengths.
          this.encoder.encode( inputs[0] ).forEach(pageData => this.postPage(pageData));
        } catch ( error ) {
          this.postError( error );
        }
      }
      return this.continueProcess;
    }

    postPage(pageData) {
      if (pageData) {
        this.port.postMessage( pageData, [pageData.page.buffer] );
      }
    }

    postError(error) {
      var message = error && error.message ? error.message : String( error );
      this.port.postMessage( { message: 'error', error: message } );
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
  };
  var postWorkerError = ( error ) => {
    var message = error && error.message ? error.message : String( error );
    postMessage( { message: 'error', command: 'encode', error: message } );
  };

  onmessage = ({ data }) => {
    if (encoder) {
      switch( data['command'] ){

        case 'encode':
          try {
            encoder.encode( data['buffers'] ).forEach(pageData => postPageGlobal(pageData));
          } catch ( error ) {
            postWorkerError( error );
          }
          break;

        case 'getHeaderPages':
          postPageGlobal(encoder.generateIdPage());
          postPageGlobal(encoder.generateCommentPage());
          break;

        case 'done':
          try {
            encoder.encodeFinalFrame().forEach(pageData => postPageGlobal(pageData));
            encoder.destroy();
            encoder = null;
            postMessage( {message: 'done'} );
          } catch ( error ) {
            postWorkerError( error );
          }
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
        try {
          encoder = new OggOpusEncoder( data, Module );
          postMessage( {message: 'ready'} );
        } catch ( error ) {
          postWorkerError( error );
        }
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
