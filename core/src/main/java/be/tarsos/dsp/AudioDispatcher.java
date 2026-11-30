/*
*      _______                       _____   _____ _____  
*     |__   __|                     |  __ \ / ____|  __ \ 
*        | | __ _ _ __ ___  ___  ___| |  | | (___ | |__) |
*        | |/ _` | '__/ __|/ _ \/ __| |  | |\___ \|  ___/ 
*        | | (_| | |  \__ \ (_) \__ \ |__| |____) | |     
*        |_|\__,_|_|  |___/\___/|___/_____/|_____/|_|     
*                                                         
* -------------------------------------------------------------
*
* TarsosDSP is developed by Joren Six at IPEM, University Ghent
*  
* -------------------------------------------------------------
*
*  Info: http://0110.be/tag/TarsosDSP
*  Github: https://github.com/JorenSix/TarsosDSP
*  Releases: http://0110.be/releases/TarsosDSP/
*  
*  TarsosDSP includes modified source code by various authors,
*  for credits and info, see README.
* 
*/


package be.tarsos.dsp;

import java.io.IOException;
import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.logging.Level;
import java.util.logging.Logger;

import be.tarsos.dsp.io.TarsosDSPAudioFloatConverter;
import be.tarsos.dsp.io.TarsosDSPAudioFormat;
import be.tarsos.dsp.io.TarsosDSPAudioInputStream;
import be.tarsos.dsp.io.TarsosDSPAudioFormat.Encoding;


/**
 * This class plays a file and sends float arrays to registered AudioProcessor
 * implementors. This class can be used to feed FFT's, pitch detectors, audio players, ...
 * Using a (blocking) audio player it is even possible to synchronize execution of
 * AudioProcessors and sound. This behavior can be used for visualization.
 * @author Joren Six
 */
public class AudioDispatcher implements Runnable {


	/**
	 * Log messages.
	 */
	private static final Logger LOG = Logger.getLogger(AudioDispatcher.class.getName());

	/**
	 * The audio stream (in bytes), conversion to float happens at the last
	 * moment.
	 */
	private final TarsosDSPAudioInputStream audioInputStream;

	/**
	 * This buffer is reused again and again to store audio data using the float
	 * data type.
	 */
	private float[] audioFloatBuffer;

	/**
	 * This buffer is reused again and again to store audio data using the byte
	 * data type.
	 */
	private byte[] audioByteBuffer;

	/**
	 * A list of registered audio processors. The audio processors are
	 * responsible for actually doing the digital signal processing
	 */
	private final List<AudioProcessor> audioProcessors;

	/**
	 * Converter converts an array of floats to an array of bytes (and vice
	 * versa).
	 */
	private final TarsosDSPAudioFloatConverter converter;
	
	private final TarsosDSPAudioFormat format;

	/**
	 * The floatOverlap: the number of elements that are copied in the buffer
	 * from the previous buffer. Overlap should be smaller (strict) than the
	 * buffer size and can be zero. Defined in number of samples.
	 */
	private int floatOverlap, floatStepSize;

	/**
	 * The overlap and stepsize defined not in samples but in bytes. So it
	 * depends on the bit depth. Since the int datatype is used only 8,16,24,...
	 * bits or 1,2,3,... bytes are supported.
	 */
	private int byteOverlap, byteStepSize;
	
	
	/**
	 * The number of bytes to skip before processing starts.
	 */
	private long bytesToSkip;
	
	/**
	 * Position in the stream in bytes. e.g. if 44100 bytes are processed and 16
	 * bits per frame are used then you are 0.5 seconds into the stream.
	 */
	private long bytesProcessed;
	
	
	/**
	 * The audio event that is send through the processing chain.
	 */
	private AudioEvent audioEvent;
	
	/**
	 * If true the dispatcher stops dispatching audio.
	 */
	private boolean stopped;
	
	/**
	 * If true then the first buffer is only filled up to buffer size - hop size
	 * E.g. if the buffer is 2048 and the hop size is 48 then you get 2000 times
	 * zero 0 and 48 actual audio samples. During the next iteration you get
	 * mostly zeros and 96 samples.
	 */
	private boolean zeroPadFirstBuffer;
	
	/**
	 * If true then the last buffer is zero padded. Otherwise the buffer is
	 * shortened to the remaining number of samples. If false then the audio
	 * processors must be prepared to handle shorter audio buffers.
	 */
	private boolean zeroPadLastBuffer;

	/**
	 * The explicitly selected absolute frame range [rangeStart, rangeEnd).
	 */
	private long rangeStart, rangeEnd;
	private boolean hasFrameRange;

	/**
	 * Absolute frame of the next window start while running in explicit range
	 * mode.
	 */
	private long rangeNextWindowStart;

	/**
	 * Absolute frame of the next byte to be read from the input. In explicit
	 * range mode the source is only ever read up to {@link #rangeEnd}.
	 */
	private long rangeNextReadFrame;

	/**
	 * True once the input has been positioned at {@link #rangeStart}.
	 */
	private boolean rangePrepared;

	/**
	 * True when no more real input is available in the selected range.
	 */
	private boolean rangeReachedEnd;

	/**
	 * True once a window has been produced in explicit range mode.
	 */
	private boolean rangeEmittedAnyWindow;

	/**
	 * True once {@link #skip(double)} was called.
	 */
	private boolean skipCalled;

	/**
	 * True as soon as {@link #run()} has been entered.
	 */
	private boolean runStarted;

	/**
	 * Create a new dispatcher from a stream.
	 * 
	 * @param stream
	 *            The stream to read data from.
	 * @param audioBufferSize
	 *            The size of the buffer defines how much samples are processed
	 *            in one step. Common values are 1024,2048.
	 * @param bufferOverlap
	 *            How much consecutive buffers overlap (in samples). Half of the
	 *            AudioBufferSize is common (512, 1024) for an FFT.
	 */
	public AudioDispatcher(final TarsosDSPAudioInputStream stream, final int audioBufferSize, final int bufferOverlap){
		// The copy on write list allows concurrent modification of the list while
		// it is iterated. A nice feature to have when adding AudioProcessors while
		// the AudioDispatcher is running.
		audioProcessors = new CopyOnWriteArrayList<AudioProcessor>();
		audioInputStream = stream;

		format = audioInputStream.getFormat();
		
			
		setStepSizeAndOverlap(audioBufferSize, bufferOverlap);
		
		audioEvent = new AudioEvent(format);
		audioEvent.setFloatBuffer(audioFloatBuffer);
		audioEvent.setOverlap(bufferOverlap);
		
		converter = TarsosDSPAudioFloatConverter.getConverter(format);
		
		stopped = false;
		
		bytesToSkip = 0;
		
		zeroPadLastBuffer = true;
	}	
	
	/**
	 * Skip a number of seconds before processing the stream.
	 * @param seconds The number of seconds to skip
	 */
	public void skip(double seconds){
		if(hasFrameRange){
			throw new IllegalStateException("skip(seconds) can not be combined with setFrameRange");
		}
		skipCalled = true;
		bytesToSkip = Math.round(seconds * format.getSampleRate()) * format.getFrameSize();
	}

	/**
	 * Restrict processing to an explicit absolute range of sample frames.
	 * The range is half-open: <code>[start, end)</code>. It may only be called
	 * before {@link #run()} and is mutually exclusive with {@link #skip(double)}.
	 * <p>
	 * Windows are laid out so that the first window starts at the requested
	 * start frame (or earlier when the first buffer is zero padded), regardless
	 * of any step-size alignment. Processing stops after the last frame before
	 * <code>end</code>. Reading never goes beyond the selected range, so the
	 * input stream is left positioned at <code>end</code> and stays open; the
	 * caller keeps ownership of it.
	 * <p>
	 * This mode currently supports mono, fixed size PCM only. Each dispatched
	 * event carries a {@link FrameSpan} describing the absolute frames in the
	 * buffer.
	 *
	 * @param start The first absolute sample frame to process (inclusive).
	 * @param end   The absolute sample frame to stop at (exclusive).
	 * @throws IllegalArgumentException if the range is invalid or the format is
	 *         not supported.
	 * @throws IllegalStateException if called after {@link #run()} started.
	 */
	public void setFrameRange(long start, long end){
		if(runStarted){
			throw new IllegalStateException("setFrameRange must be called before run()");
		}
		if(bytesToSkip != 0 || skipCalled){
			throw new IllegalStateException("setFrameRange can not be combined with skip(seconds)");
		}
		if(start < 0 || end < start){
			throw new IllegalArgumentException(String.format("Invalid frame range [%d,%d)", start, end));
		}
		if(format.getChannels() != 1){
			throw new IllegalArgumentException("setFrameRange only supports mono input");
		}
		Encoding encoding = format.getEncoding();
		if(!Encoding.PCM_SIGNED.equals(encoding) && !Encoding.PCM_UNSIGNED.equals(encoding)
				&& !TarsosDSPAudioFloatConverter.PCM_FLOAT.equals(encoding)){
			throw new IllegalArgumentException("setFrameRange only supports fixed size PCM input");
		}
		int expectedFrameSize = ((format.getSampleSizeInBits() + 7) / 8) * format.getChannels();
		if(format.getSampleSizeInBits() <= 0 || format.getFrameSize() != expectedFrameSize){
			throw new IllegalArgumentException("setFrameRange only supports fixed size PCM input");
		}
		rangeStart = start;
		rangeEnd = end;
		rangeNextWindowStart = start;
		rangeNextReadFrame = start;
		hasFrameRange = true;
	}
	
	/**
	 * Set a new step size and overlap size. Both in number of samples. Watch
	 * out with this method: it should be called after a batch of samples is
	 * processed, not during.
	 * 
	 * @param audioBufferSize
	 *            The size of the buffer defines how much samples are processed
	 *            in one step. Common values are 1024,2048.
	 * @param bufferOverlap
	 *            How much consecutive buffers overlap (in samples). Half of the
	 *            AudioBufferSize is common (512, 1024) for an FFT.
	 */
	public void setStepSizeAndOverlap(final int audioBufferSize, final int bufferOverlap){
		audioFloatBuffer = new float[audioBufferSize];
		floatOverlap = bufferOverlap;
		floatStepSize = audioFloatBuffer.length - floatOverlap;

		audioByteBuffer = new byte[audioFloatBuffer.length * format.getFrameSize()];
		byteOverlap = floatOverlap * format.getFrameSize();
		byteStepSize = floatStepSize * format.getFrameSize();
	}
	
	/**
	 * if zero pad is true then the first buffer is only filled up to  buffer size - hop size
	 * E.g. if the buffer is 2048 and the hop size is 48 then you get 2000x0 and 48 filled audio samples
	 * @param zeroPadFirstBuffer true if the buffer should be zeroPadFirstBuffer, false otherwise.
	 */
	public void setZeroPadFirstBuffer(boolean zeroPadFirstBuffer){
		this.zeroPadFirstBuffer = zeroPadFirstBuffer;		
	}
	
	/**
	 * If zero pad last buffer is true then the last buffer is filled with zeros until the normal amount
	 * of elements are present in the buffer. Otherwise the buffer only contains the last elements and no zeros.
	 * By default it is set to true.
	 * 
	 * @param zeroPadLastBuffer A boolean to control whether the last buffer is zero-padded.
	 */
	public void setZeroPadLastBuffer(boolean zeroPadLastBuffer) {
		this.zeroPadLastBuffer = zeroPadLastBuffer;
	}
	

	/**
	 * Adds an AudioProcessor to the chain of processors.
	 * 
	 * @param audioProcessor
	 *            The AudioProcessor to add.
	 */
	public void addAudioProcessor(final AudioProcessor audioProcessor) {
		audioProcessors.add(audioProcessor);
		LOG.fine("Added an audioprocessor to the list of processors: " + audioProcessor.toString());
	}
	
	/**
	 * Removes an AudioProcessor to the chain of processors and calls its <code>processingFinished</code> method.
	 * 
	 * @param audioProcessor
	 *            The AudioProcessor to remove.
	 */
	public void removeAudioProcessor(final AudioProcessor audioProcessor) {
		audioProcessors.remove(audioProcessor);
		audioProcessor.processingFinished();
		LOG.fine("Remove an audioprocessor to the list of processors: " + audioProcessor.toString());
	}

	public void run() {

		int bytesRead = 0;

		runStarted = true;

		if(bytesToSkip!=0){
			skipToStart();
		}

		if(hasFrameRange){
			runFrameRange();
			return;
		}

		//Read the first (and in some cases last) audio block.
		try {
			//needed to get correct time info when skipping first x seconds
			audioEvent.setBytesProcessed(bytesProcessed);
			bytesRead = readNextAudioBlock();
		} catch (IOException e) {
			String message="Error while reading audio input stream: " + e.getMessage();
			LOG.warning(message);
			throw new Error(message);
		}

		// As long as the stream has not ended
		while (bytesRead != 0 && !stopped) {

			//Makes sure the right buffers are processed, they can be changed by audio processors.
			for (final AudioProcessor processor : audioProcessors) {
				if(!processor.process(audioEvent)){
					//skip to the next audio processors if false is returned.
					break;
				}
			}

			if(!stopped){
				//Update the number of bytes processed;
				bytesProcessed += bytesRead;
				audioEvent.setBytesProcessed(bytesProcessed);

				// Read, convert and process consecutive overlapping buffers.
				// Slide the buffer.
				try {
					bytesRead = readNextAudioBlock();
					audioEvent.setOverlap(floatOverlap);
				} catch (IOException e) {
					String message="Error while reading audio input stream: " + e.getMessage();
					LOG.warning(message);
					throw new Error(message);
				}
			}
		}

		// Notify all processors that no more data is available.
		// when stop() is called processingFinished is called explicitly, no need to do this again.
		// The explicit call is to prevent timing issues.
		if(!stopped){
			stop();
		}
	}

	/**
	 * Runs the dispatcher over an explicit absolute frame range. The input is
	 * positioned at the range start, windows are laid out from there and no
	 * byte outside the range is consumed. The input is left open for the
	 * caller.
	 */
	private void runFrameRange() {
		// Anchor the window grid at the selection start. When the first buffer
		// is zero padded, the real input starts at array position 'overlap', so
		// the array itself starts 'overlap' frames before the selection.
		rangeNextWindowStart = zeroPadFirstBuffer ? rangeStart - floatOverlap : rangeStart;
		try {
			positionAtRangeStart();

			while(!stopped){
				if(nextFrameRangeWindow()){
					for (final AudioProcessor processor : audioProcessors) {
						if(!processor.process(audioEvent)){
							break;
						}
					}
				}
				if(stopped || rangeReachedEnd){
					break;
				}
			}
		} catch (IOException e) {
			String message="Error while reading audio input stream: " + e.getMessage();
			LOG.warning(message);
			throw new Error(message);
		} finally {
			if(!stopped){
				// Notify all processors exactly once. In explicit frame range
				// mode the caller owns the input stream, so it is not closed.
				stopped = true;
				for (final AudioProcessor processor : audioProcessors) {
					processor.processingFinished();
				}
			}
			bytesProcessed = rangeNextReadFrame * format.getFrameSize();
		}
	}

	/**
	 * Positions the input at the start of the explicit frame range. Bytes
	 * before the range are skipped so that the caller's stream is advanced
	 * exactly to the selection start.
	 */
	private void positionAtRangeStart() throws IOException {
		if(rangePrepared){
			return;
		}
		rangePrepared = true;
		if(rangeStart >= rangeEnd){
			// An empty selection never touches the input.
			rangeReachedEnd = true;
			return;
		}
		long bytesToSkipToRange = rangeStart * format.getFrameSize();
		long skipped = 0;
		while(skipped < bytesToSkipToRange){
			long step = audioInputStream.skip(bytesToSkipToRange - skipped);
			if(step <= 0){
				// The input ended before the selection start: the selection
				// contains no audio.
				rangeReachedEnd = true;
				return;
			}
			skipped += step;
		}
	}

	/**
	 * Produces the next window for the explicit frame range.
	 * <p>
	 * Windows are anchored at the selection start: the first window starts at
	 * {@code rangeStart - overlap} when the first buffer is zero padded (so the
	 * real input sits at array position {@code overlap}), and at
	 * {@code rangeStart} otherwise. Consecutive windows advance by the step
	 * size.
	 * <p>
	 * A window is only dispatched when it contains at least one frame that was
	 * not yet seen in an earlier window. A trailing window that would only
	 * repeat overlap is therefore not dispatched again.
	 *
	 * @return true if a window was produced and should be processed.
	 */
	private boolean nextFrameRangeWindow() throws IOException {
		if(rangeReachedEnd){
			return false;
		}

		final long windowStart = rangeNextWindowStart;
		if(windowStart >= rangeEnd){
			rangeReachedEnd = true;
			return false;
		}

		final int frameSize = format.getFrameSize();
		final int windowSize = audioFloatBuffer.length;
		final boolean isFirst = !rangeEmittedAnyWindow;

		// Position in the array where the fresh step of audio is written. The
		// leading overlap positions either hold zeros (first, padded) or the
		// overlap copied from the previous window.
		final int windowOffset = (isFirst && !zeroPadFirstBuffer) ? 0 : floatOverlap;

		final long arrayEnd = windowStart + windowSize;
		long validFrom = Math.max(windowStart, rangeStart);
		long validTo = Math.min(arrayEnd, rangeEnd);
		long readFrom = Math.max(validFrom, rangeNextReadFrame);
		long readTo = validTo;

		// No fresh frames means this window would only repeat the previous
		// overlap; do not dispatch it.
		if(readFrom >= readTo){
			rangeReachedEnd = true;
			return false;
		}

		// Read exactly the new frames into the byte buffer.
		int newFrameOffset = (int) (readFrom - windowStart);
		int bytesWanted = (int) (readTo - readFrom) * frameSize;
		int totalBytesRead = 0;
		boolean endOfStream = false;
		while(totalBytesRead < bytesWanted){
			int bytesRead = audioInputStream.read(audioByteBuffer,
					newFrameOffset * frameSize + totalBytesRead, bytesWanted - totalBytesRead);
			if(bytesRead < 0){
				endOfStream = true;
				break;
			}
			if(bytesRead == 0){
				continue;
			}
			totalBytesRead += bytesRead;
		}

		if(endOfStream){
			// The input ended early: process what actually exists.
			if(totalBytesRead % frameSize != 0){
				throw new IOException(String.format(
						"The audio input ended with an incomplete PCM frame (%d trailing bytes).",
						totalBytesRead % frameSize));
			}
			readTo = readFrom + totalBytesRead / frameSize;
			validTo = readTo;
			rangeReachedEnd = true;
			if(readTo <= readFrom){
				// Nothing new was read for this window.
				return false;
			}
		}else{
			rangeReachedEnd = (readTo >= rangeEnd);
		}

		// Build the array contents.
		if(isFirst && zeroPadFirstBuffer){
			java.util.Arrays.fill(audioFloatBuffer, 0f);
		}else if(!isFirst && floatOverlap > 0){
			// The previous window's trailing overlap becomes this window's
			// leading overlap.
			System.arraycopy(audioFloatBuffer, floatStepSize, audioFloatBuffer, 0, floatOverlap);
		}

		int validFromInArray = (int) (validFrom - windowStart);
		int validToInArray = (int) (validTo - windowStart);
		java.util.Arrays.fill(audioFloatBuffer, 0,
				Math.min(Math.max(validFromInArray, 0), windowSize), 0f);
		java.util.Arrays.fill(audioFloatBuffer,
				Math.min(Math.max(validToInArray, 0), windowSize), windowSize, 0f);

		int newFrames = (int) (readTo - readFrom);
		if(newFrames > 0){
			converter.toFloatArray(audioByteBuffer, newFrameOffset * frameSize,
					audioFloatBuffer, newFrameOffset, newFrames);
		}

		FrameSpan span = new FrameSpan(windowStart, validFrom, validTo, readFrom, readTo);

		audioEvent.setFloatBuffer(audioFloatBuffer);
		audioEvent.setOverlap(windowOffset);
		audioEvent.setFrameSpan(span);
		audioEvent.setBytesProcessing((int) ((validTo - validFrom) * frameSize));
		// Absolute clock: the event is anchored at the window start.
		bytesProcessed = windowStart * frameSize;
		audioEvent.setBytesProcessed(bytesProcessed);

		// The last-buffer zero padding switch still decides the array shape.
		if(!zeroPadLastBuffer && validTo < arrayEnd){
			audioFloatBuffer = java.util.Arrays.copyOf(audioFloatBuffer, validToInArray);
			audioEvent.setFloatBuffer(audioFloatBuffer);
		}

		rangeEmittedAnyWindow = true;
		rangeNextWindowStart = windowStart + floatStepSize;
		if(readTo > rangeNextReadFrame){
			rangeNextReadFrame = readTo;
		}

		return true;
	}

	
	
	private void skipToStart() {
		long skipped = 0l;
		try{
			skipped = audioInputStream.skip(bytesToSkip);
			if(skipped !=bytesToSkip){
				throw new IOException();
			}
			bytesProcessed += bytesToSkip;
		}catch(IOException e){
			String message=String.format("Did not skip the expected amount of bytes,  %d skipped, %d expected!", skipped,bytesToSkip);	
			LOG.warning(message);
			throw new Error(message);
		}
	}

	/**
	 * Stops dispatching audio data.
	 */
	public void stop() {
		stopped = true;
		for (final AudioProcessor processor : audioProcessors) {
			processor.processingFinished();
		}
		if(hasFrameRange){
			// The caller owns the input stream in explicit frame range mode.
			return;
		}
		try {
			audioInputStream.close();
		} catch (IOException e) {
			LOG.log(Level.SEVERE, "Closing audio stream error.", e);
		}
	}

	/**
	 * Reads the next audio block. It tries to read the number of bytes defined
	 * by the audio buffer size minus the overlap. If the expected number of
	 * bytes could not be read either the end of the stream is reached or
	 * something went wrong.
	 * 
	 * The behavior for the first and last buffer is defined by their corresponding the zero pad settings. The method also handles the case if
	 * the first buffer is also the last.
	 * 
	 * @return The number of bytes read.
	 * @throws IOException
	 *             When something goes wrong while reading the stream. In
	 *             particular, an IOException is thrown if the input stream has
	 *             been closed.
	 */
	private int readNextAudioBlock() throws IOException {
		assert floatOverlap < audioFloatBuffer.length;
		
		// Is this the first buffer?
		boolean isFirstBuffer = (bytesProcessed ==0 || bytesProcessed == bytesToSkip);
		
		final int offsetInBytes;
		
		final int offsetInSamples;
		
		final int bytesToRead;
		//Determine the amount of bytes to read from the stream
		if(isFirstBuffer && !zeroPadFirstBuffer){
			//If this is the first buffer and we do not want to zero pad the
			//first buffer then read a full buffer
			bytesToRead =  audioByteBuffer.length;
			// With an offset in bytes of zero;
			offsetInBytes = 0;
			offsetInSamples=0;
		}else{
			//In all other cases read the amount of bytes defined by the step size
			bytesToRead = byteStepSize;
			offsetInBytes = byteOverlap;
			offsetInSamples = floatOverlap;
		}
		
		//Shift the audio information using array copy since it is probably faster than manually shifting it.
		// No need to do this on the first buffer
		if(!isFirstBuffer && audioFloatBuffer.length == floatOverlap + floatStepSize ){
			System.arraycopy(audioFloatBuffer,floatStepSize, audioFloatBuffer,0 ,floatOverlap);
			/*
			for(int i = floatStepSize ; i < floatStepSize+floatOverlap ; i++){
				audioFloatBuffer[i-floatStepSize] = audioFloatBuffer[i];
			}*/
		}
		
		// Total amount of bytes read
		int totalBytesRead = 0;
		
		// The amount of bytes read from the stream during one iteration.
		int bytesRead=0;
		
		// Is the end of the stream reached?
		boolean endOfStream = false;
				
		// Always try to read the 'bytesToRead' amount of bytes.
		// unless the stream is closed (stopped is true) or no bytes could be read during one iteration 
		while(!stopped && !endOfStream && totalBytesRead<bytesToRead){
			try{
				bytesRead = audioInputStream.read(audioByteBuffer, offsetInBytes + totalBytesRead , bytesToRead - totalBytesRead);
			}catch(IndexOutOfBoundsException e){
				// The pipe decoder generates an out of bounds if end
				// of stream is reached. Ugly hack...
				bytesRead = -1;
			}
			if(bytesRead == -1){
				// The end of the stream is reached if the number of bytes read during this iteration equals -1
				endOfStream = true;
			}else{
				// Otherwise add the number of bytes read to the total 
				totalBytesRead += bytesRead;
			}
		}
		
		if(endOfStream){
			// Could not read a full buffer from the stream, there are two options:
			if(zeroPadLastBuffer){
				//Make sure the last buffer has the same length as all other buffers and pad with zeros
				for(int i = offsetInBytes + totalBytesRead; i < audioByteBuffer.length; i++){
					audioByteBuffer[i] = 0;
				}
				converter.toFloatArray(audioByteBuffer, offsetInBytes, audioFloatBuffer, offsetInSamples, floatStepSize);
			}else{
				// Send a smaller buffer through the chain.
				byte[] audioByteBufferContent = audioByteBuffer;
				audioByteBuffer = new byte[offsetInBytes + totalBytesRead];
				for(int i = 0 ; i < audioByteBuffer.length ; i++){
					audioByteBuffer[i] = audioByteBufferContent[i];
				}
				int totalSamplesRead = totalBytesRead/format.getFrameSize();
				audioFloatBuffer = new float[offsetInSamples + totalBytesRead/format.getFrameSize()];
				converter.toFloatArray(audioByteBuffer, offsetInBytes, audioFloatBuffer, offsetInSamples, totalSamplesRead);
				
				
			}			
		}else if(bytesToRead == totalBytesRead) {
			// The expected amount of bytes have been read from the stream.
			if(isFirstBuffer && !zeroPadFirstBuffer){
				converter.toFloatArray(audioByteBuffer, 0, audioFloatBuffer, 0, audioFloatBuffer.length);
			}else{
				converter.toFloatArray(audioByteBuffer, offsetInBytes, audioFloatBuffer, offsetInSamples, floatStepSize);
			}
		} else if(!stopped) {
			// If the end of the stream has not been reached and the number of bytes read is not the
			// expected amount of bytes, then we are in an invalid state; 
			throw new IOException(String.format("The end of the audio stream has not been reached and the number of bytes read (%d) is not equal "
					+ "to the expected amount of bytes(%d).", totalBytesRead,bytesToRead));
		}
		
		
		// Makes sure AudioEvent contains correct info.
		audioEvent.setFloatBuffer(audioFloatBuffer);
		audioEvent.setOverlap(offsetInSamples);
		
		return totalBytesRead; 
	}

	/**
	 * The current format used to convert floats to bytes and back.
	 * @return The current format used to convert floats to bytes and back.
	 */
	public TarsosDSPAudioFormat getFormat(){
		return format;
	}
	
	/**
	 * 
	 * @return The currently processed number of seconds.
	 */
	public float secondsProcessed(){
		return bytesProcessed / (format.getSampleSizeInBits() / 8) / format.getSampleRate() / format.getChannels() ;
	}

	/**
	 * Set a new audio buffer
	 * @param audioBuffer The audio buffer to use.
	 */
	public void setAudioFloatBuffer(float[] audioBuffer){
		audioFloatBuffer = audioBuffer;
	}
	/**
	 * @return True if the dispatcher is stopped or the end of stream has been reached.
	 */
	public boolean isStopped(){
		return stopped;
	}
	
}
