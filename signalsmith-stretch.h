#ifndef SIGNALSMITH_STRETCH_H
#define SIGNALSMITH_STRETCH_H

#include "signalsmith-linear/stft.h" // https://github.com/Signalsmith-Audio/linear

#include <vector>
#include <array>
#include <algorithm>
#include <functional>
#include <random>
#include <limits>
#include <type_traits>
#include <cmath>
#include <cstdint>

namespace signalsmith { namespace stretch {

namespace _impl {
	template<bool conjugateSecond=false, typename V>
	static std::complex<V> mul(const std::complex<V> &a, const std::complex<V> &b) {
		return conjugateSecond ? std::complex<V>{
			b.real()*a.real() + b.imag()*a.imag(),
				b.real()*a.imag() - b.imag()*a.real()
		} : std::complex<V>{
			a.real()*b.real() - a.imag()*b.imag(),
			a.real()*b.imag() + a.imag()*b.real()
		};
	}
	template<typename V>
	static V norm(const std::complex<V> &a) {
		V r = a.real(), i = a.imag();
		return r*r + i*i;
	}
}

template<typename Sample=float, class RandomEngine=void>
struct SignalsmithStretch {
	static constexpr size_t version[3] = {1, 3, 2};

	SignalsmithStretch() : randomEngine(std::random_device{}()) {}
	SignalsmithStretch(long seed) : randomEngine(seed) {}

	// Read-only per-analysis-window pitch/auto-tune decision. Reported once per
	// actual analysis window (every `intervalSamples()` input samples, centred on
	// `inputSample`), counted from the most recent reset()/seek()/re-configure().
	struct AutoTuneDecision {
		long long inputSample = 0; // input sample index of the analysis-window centre
		bool voiced = false;       // monophonic pitch was detected
		double detectedFreq = 0;   // tracked fundamental (Hz), 0 when unvoiced
		int targetMidi = -1;       // snapped note (MIDI 45..81), -1 when unvoiced
		double multiplier = 1;     // multiplier actually applied to this window
	};
	// The callback is invoked from inside process() while the decision is final; it
	// must not modify the stretcher. It is read-only and adds no buffering/latency.
	using AutoTuneCallback = std::function<void(const AutoTuneDecision &)>;

	// The difference between the internal position (centre of a block) and the input samples you're supplying
	int inputLatency() const {
		return int(stft.analysisLatency());
	}
	int outputLatency() const {
		return int(stft.synthesisLatency() + _splitComputation*stft.defaultInterval());
	}
	
	void reset() {
		stft.reset(0.1);
		stashedInput = stft.input;
		stashedOutput = stft.output;

		prevInputOffset = -1;
		_channelBands.assign(_channelBands.size(), Band());
		silenceCounter = 0;
		didSeek = false;
		blockProcess = {};
		freqEstimateWeighted = freqEstimateWeight = 0;
		resetAutoTuneState();
	}

	// Configures using a default preset
	void presetDefault(int nChannels, Sample sampleRate, bool splitComputation=false) {
		configure(nChannels, static_cast<int>(sampleRate*0.12), static_cast<int>(sampleRate*0.03), splitComputation);
	}
	void presetCheaper(int nChannels, Sample sampleRate, bool splitComputation=true) {
		configure(nChannels, static_cast<int>(sampleRate*0.1), static_cast<int>(sampleRate*0.04), splitComputation);
	}

	// Manual setup
	void configure(int nChannels, int blockSamples, int intervalSamples, bool splitComputation=false) {
		_splitComputation = splitComputation;
		channels = nChannels;
		configuredBlock = blockSamples;
		configuredInterval = intervalSamples;
		// Re-configuring rebuilds the block-sized (manual) STFT, so auto-tune is
		// switched off; call setAutoTune() again afterwards to re-enable it.
		autoTuneEnabled = false;
		freqMultiplier = 1;
		freqTonalityLimit = 1;
		customFreqMap = nullptr;
		applyStftConfig(blockSamples);
	}

private:
	void applyStftConfig(int fftMinSize) {
		stft.configure(channels, channels, configuredBlock, configuredInterval + 1, 0, Sample(0), fftMinSize);
		stft.setInterval(configuredInterval, stft.kaiser);
		stft.reset(Sample(0.1));
		stashedInput = stft.input;
		stashedOutput = stft.output;

		bands = int(stft.bands());
		_channelBands.assign(bands*channels, Band());

		peaks.reserve(bands/2);
		energy.resize(bands);
		smoothedEnergy.resize(bands);
		outputMap.resize(bands);
		channelPredictions.resize(channels*bands);

		blockProcess = {};
		formantMetric.resize(bands + 2);

		tmpProcessBuffer.resize(configuredBlock + configuredInterval);
		tmpPreRollBuffer.resize(outputLatency()*channels);

		// Re-configuring clears note hysteresis and tracking history, for auto-tune too
		resetAutoTuneState();
	}

public:
	// For querying the existing config
	int blockSamples() const {
		return int(stft.blockSamples());
	}
	int intervalSamples() const {
		return int(stft.defaultInterval());
	}
	bool splitComputation() const {
		return _splitComputation;
	}

	/// Frequency multiplier, and optional tonality limit (as multiple of sample-rate)
	void setTransposeFactor(Sample multiplier, Sample tonalityLimit=0) {
		autoTuneEnabled = false; // manual transpose always wins and restores the original path
		useAutoTuneFft(false);   // ensure the original block-sized FFT/path is used
		freqMultiplier = multiplier;
		if (tonalityLimit > 0) {
			freqTonalityLimit = tonalityLimit/std::sqrt(multiplier); // compromise between input and output limits
		} else {
			freqTonalityLimit = 1;
		}
		customFreqMap = nullptr;
	}
	void setTransposeSemitones(Sample semitones, Sample tonalityLimit=0) {
		setTransposeFactor(std::pow(2, semitones/12), tonalityLimit);
	}
	// Sets a custom frequency map - should be monotonically increasing
	void setFreqMap(std::function<Sample(Sample)> inputToOutput) {
		autoTuneEnabled = false;
		useAutoTuneFft(false);
		customFreqMap = inputToOutput;
	}

	// Enables monophonic automatic pitch correction, driven by the built-in pitch
	// tracker and scale snapping. Manual transpose is forced back to 1x and any
	// custom frequency map is removed. Returns false (without changing the current
	// configuration) for invalid arguments:
	//   - only 48 kHz is supported, only 1-2 channels
	//   - pitchClasses uses the low 12 bits (C = bit 0), high bits must be clear,
	//     and at least one class must be set
	//   - concertA must be finite in [400, 480]
	// Requires the 2048/256 block/interval config; process() must be called with
	// equal-length input/output while enabled.
	bool setAutoTune(double sampleRate, unsigned pitchClasses, double concertA=440) {
		if (!std::isfinite(sampleRate) || sampleRate != 48000.0) return false;
		if (channels < 1 || channels > 2) return false;
		if (pitchClasses == 0 || (pitchClasses & ~0xFFFu) != 0) return false;
		if (!std::isfinite(concertA) || concertA < 400.0 || concertA > 480.0) return false;
		if (blockSamples() != 2048 || intervalSamples() != 256) return false;

		autoTuneEnabled = true;
		autoTuneSampleRate = sampleRate;
		autoTunePitchClasses = pitchClasses;
		autoTuneConcertA = concertA;
		buildAutoTuneTargets();
		// Manual path settings while auto-tune owns the frequency mapping
		freqMultiplier = 1;
		freqTonalityLimit = 1;
		customFreqMap = nullptr;
		// A denser, zero-padded FFT keeps the same 2048 window and reported latency,
		// but gives sub-bin frequency resolution so snapping can land within 10 cents.
		useAutoTuneFft(true);
		return true;
	}
	// Returns to the original manual phase-vocoder path (multiplier 1, no map).
	void disableAutoTune() {
		autoTuneEnabled = false;
		useAutoTuneFft(false); // restore the original block-sized FFT/output path
		freqMultiplier = 1;
		freqTonalityLimit = 1;
		customFreqMap = nullptr;
	}
private:
	// Auto-tune swaps in a 4096-point zero-padded FFT; the manual path keeps the
	// original block-sized FFT so its output is byte-for-byte unchanged.
	void useAutoTuneFft(bool dense) {
		int wantedFft = dense ? 2*configuredBlock : configuredBlock;
		if (int(stft.fftSamples()) == wantedFft) { resetAutoTuneState(); return; }
		applyStftConfig(wantedFft);
	}
public:
	bool autoTuneActive() const {
		return autoTuneEnabled;
	}
	// Registers (or clears) the read-only per-window analysis decision callback.
	void setAutoTuneCallback(AutoTuneCallback callback) {
		autoTuneCallback = std::move(callback);
	}

	void setFormantFactor(Sample multiplier, bool compensatePitch=false) {
		formantMultiplier = multiplier;
		invFormantMultiplier = 1/multiplier;
		formantCompensation = compensatePitch;
	}
	void setFormantSemitones(Sample semitones, bool compensatePitch=false) {
		setFormantFactor(std::pow(2, semitones/12), compensatePitch);
	}
	// Rough guesstimate of the fundamental frequency, used for formant analysis. 0 means attempting to detect the pitch
	void setFormantBase(Sample baseFreq=0) {
		formantBaseFreq = baseFreq;
	}
	
	// Provide previous input ("pre-roll") to smoothly change the input location without interrupting the output.  This doesn't do any calculation, just copies intput to a buffer.
	// You should ideally feed it `seekLength()` frames of input, unless it's directly after a `.reset()` (in which case `.outputSeek()` might be a better choice)
	template<class Inputs>
	void seek(Inputs &&inputs, int inputSamples, double playbackRate) {
		tmpProcessBuffer.resize(0);
		tmpProcessBuffer.resize(stft.blockSamples() + stft.defaultInterval());

		int startIndex = std::max<int>(0, inputSamples - int(tmpProcessBuffer.size())); // start position in input
		int padStart = int(tmpProcessBuffer.size() + startIndex) - inputSamples; // start position in tmpProcessBuffer

		Sample totalEnergy = 0;
		for (int c = 0; c < channels; ++c) {
			auto &&inputChannel = inputs[c];
			for (int i = startIndex; i < inputSamples; ++i) {
				Sample s = inputChannel[i];
				totalEnergy += s*s;
				tmpProcessBuffer[i - startIndex + padStart] = s;
			}
			
			stft.writeInput(c, tmpProcessBuffer.size(), tmpProcessBuffer.data());
		}
		stft.moveInput(tmpProcessBuffer.size());
		if (totalEnergy >= noiseFloor) {
			silenceCounter = 0;
			silenceFirst = true;
		}
		didSeek = true;
		seekTimeFactor = (playbackRate*stft.defaultInterval() > 1) ? 1/playbackRate : stft.defaultInterval();
		// The supplied history still prerolls the vocoder, but auto-tune rebuilds
		// its note hysteresis/tracking state from the new input segment.
		resetAutoTuneState();
	}
	int seekLength() const {
		return int(stft.blockSamples() + stft.defaultInterval());
	}
	
	// Moves the input position *and* pre-calculates some output, so that the next samples returned from `.process()` are aligned to the beginning of the sample.
	// The time-stretch rate is inferred from `inputLength`, so use `.outputSeekLength()` to get a correct value for that.
	template<class Inputs>
	void outputSeek(Inputs &&inputs, int inputLength) {
		// TODO: add fade-out parameter to avoid clicks, instead of doing a full reset
		reset();
		// Assume we've been handed enough surplus input to produce `outputLatency()` samples of pre-roll
		int surplusInput = std::max<int>(inputLength - inputLatency(), 0);
		Sample playbackRate = surplusInput/Sample(outputLatency());

		// Move the input position to the start of the sound
		int seekSamples = inputLength - surplusInput;
		seek(inputs, seekSamples, playbackRate);
		
		tmpPreRollBuffer.resize(outputLatency()*channels);
		struct BufferOutput {
			Sample *samples;
			int length;
			
			Sample * operator[](int c) {
				return samples + c*length;
			}
		} preRollOutput{tmpPreRollBuffer.data(), outputLatency()};
		
		// Use the surplus input to produce pre-roll output
		OffsetIO<Inputs> offsetInput{inputs, seekSamples};
		process(offsetInput, surplusInput, preRollOutput, preRollOutput.length);
		
		// put the thing down, flip it and reverse it
		for (auto &v : tmpPreRollBuffer) v = -v;
		for (int c = 0; c < channels; ++c) {
			std::reverse(preRollOutput[c], preRollOutput[c] + preRollOutput.length);
			stft.addOutput(c, preRollOutput.length, preRollOutput[c]);
		}
	}
	int outputSeekLength(Sample playbackRate) const {
		return inputLatency() + playbackRate*outputLatency();
	}

	template<class Inputs, class Outputs>
	void process(Inputs &&inputs, int inputSamples, Outputs &&outputs, int outputSamples) {
#ifdef SIGNALSMITH_STRETCH_PROFILE_PROCESS_START
		SIGNALSMITH_STRETCH_PROFILE_PROCESS_START(inputSamples, outputSamples);
#endif
		int prevCopiedInput = 0;
		auto copyInput = [&](int toIndex){

			int length = std::min<int>(int(stft.blockSamples() + stft.defaultInterval()), toIndex - prevCopiedInput);
			tmpProcessBuffer.resize(length);
			int offset = toIndex - length;
			for (int c = 0; c < channels; ++c) {
				auto &&inputBuffer = inputs[c];
				for (int i = 0; i < length; ++i) {
					tmpProcessBuffer[i] = inputBuffer[i + offset];
				}
				stft.writeInput(c, length, tmpProcessBuffer.data());
			}
			stft.moveInput(length);
			prevCopiedInput = toIndex;
		};

		Sample totalEnergy = 0;
		for (int c = 0; c < channels; ++c) {
			auto &&inputChannel = inputs[c];
			for (int i = 0; i < inputSamples; ++i) {
				Sample s = inputChannel[i];
				totalEnergy += s*s;
			}
		}

		if (totalEnergy < noiseFloor) {
			if (silenceCounter >= 2*stft.blockSamples()) {
				if (silenceFirst) { // first block of silence processing
					silenceFirst = false;
					//stft.reset();
					blockProcess = {};
					for (auto &b : _channelBands) {
						b.input = b.prevInput = b.output = 0;
						b.inputEnergy = 0;
					}
				}
				if (autoTuneEnabled) {
					autoTuneUnvoicedRun += inputSamples;
				}

				if (inputSamples > 0) {
					// copy from the input, wrapping around if needed
					for (int outputIndex = 0; outputIndex < outputSamples; ++outputIndex) {
						int inputIndex = outputIndex%inputSamples;
						for (int c = 0; c < channels; ++c) {
							outputs[c][outputIndex] = inputs[c][inputIndex];
						}
					}
				} else {
					for (int c = 0; c < channels; ++c) {
						auto &&outputChannel = outputs[c];
						for (int outputIndex = 0; outputIndex < outputSamples; ++outputIndex) {
							outputChannel[outputIndex] = 0;
						}
					}
				}

				// Store input in history buffer (this also feeds the pitch tracker)
				copyInput(inputSamples);
				if (autoTuneEnabled) pollAutoTune();
				return;
			} else {
				silenceCounter += inputSamples;
			}
		} else {
			silenceCounter = 0;
			silenceFirst = true;
		}

		for (int outputIndex = 0; outputIndex < outputSamples; ++outputIndex) {
			bool newBlock = blockProcess.samplesSinceLast >= stft.defaultInterval();
			if (newBlock) {
				blockProcess.step = 0;
				blockProcess.steps = 0; // how many processing steps this block will have
				blockProcess.samplesSinceLast = 0;
				blockProcess.autoTuneDone = false;
				
				// Time to process a spectrum!  Where should it come from in the input?
				int inputOffset = static_cast<int>(std::round(outputIndex*Sample(inputSamples)/outputSamples));
				int inputInterval = inputOffset - prevInputOffset;
				prevInputOffset = inputOffset;
				
				copyInput(inputOffset);
				stashedInput = stft.input; // save the input state, since that's what we'll analyse later
				if (_splitComputation) {
					stashedOutput = stft.output; // save the current output, and read from it
					stft.moveOutput(stft.defaultInterval()); // the actual input jumps forward in time by one interval, ready for the synthesis
				}

				blockProcess.newSpectrum = didSeek || (inputInterval > 0);
				blockProcess.mappedFrequencies = autoTuneEnabled || customFreqMap || freqMultiplier != 1;
				if (blockProcess.newSpectrum) {
					// make sure the previous input is the correct distance in the past (give or take 1 sample)
					blockProcess.reanalysePrev = didSeek || std::abs(inputInterval - int(stft.defaultInterval())) > 1;
					if (blockProcess.reanalysePrev) blockProcess.steps += stft.analyseSteps() + 1;

					// analyse a new input
					blockProcess.steps += stft.analyseSteps() + 1;
				}
				
				blockProcess.processFormants = formantMultiplier != 1 || (formantCompensation && blockProcess.mappedFrequencies);

				blockProcess.timeFactor = didSeek ? seekTimeFactor : stft.defaultInterval()/static_cast<Sample>(std::max(1, inputInterval));
				didSeek = false;

				updateProcessSpectrumSteps();
				blockProcess.steps += processSpectrumSteps;

				blockProcess.steps += stft.synthesiseSteps() + 1;
			}
			
			size_t processToStep = newBlock ? blockProcess.steps : 0;
			if (_splitComputation) {
				Sample processRatio = Sample(blockProcess.samplesSinceLast + 1)/stft.defaultInterval();
				processToStep = std::min(blockProcess.steps, static_cast<size_t>((blockProcess.steps + 0.999f)*processRatio));
			}
			
			while (blockProcess.step < processToStep) {
				size_t step = blockProcess.step++;
#ifdef SIGNALSMITH_STRETCH_PROFILE_PROCESS_STEP
				SIGNALSMITH_STRETCH_PROFILE_PROCESS_STEP(step, blockProcess.steps);
#endif
				if (blockProcess.newSpectrum) {
					if (blockProcess.reanalysePrev) {
						// analyse past input
						if (step < stft.analyseSteps()) {
							stashedInput.swap(stft.input);
							stft.analyseStep(step, stft.defaultInterval());
							stashedInput.swap(stft.input);
							continue;
						}
						step -= stft.analyseSteps();
						if (step < 1) {
							// Copy previous analysis to our band objects
							for (int c = 0; c < channels; ++c) {
								auto channelBands = bandsForChannel(c);
								auto *spectrumBands = stft.spectrum(c);
								for (int b = 0; b < bands; ++b) {
									channelBands[b].prevInput = spectrumBands[b];
								}
							}
							continue;
						}
						step -= 1;
					}

					// Analyse latest (stashed) input
					if (step < stft.analyseSteps()) {
						stashedInput.swap(stft.input);
						stft.analyseStep(step);
						stashedInput.swap(stft.input);
						continue;
					}
					step -= stft.analyseSteps();
					if (step < 1) {
						// Copy analysed spectrum into our band objects
						for (int c = 0; c < channels; ++c) {
							auto channelBands = bandsForChannel(c);
							auto *spectrumBands = stft.spectrum(c);
							for (int b = 0; b < bands; ++b) {
								channelBands[b].input = spectrumBands[b];
							}
						}
						if (autoTuneEnabled && !blockProcess.autoTuneDone) {
							runAutoTuneAnalysis();
							blockProcess.autoTuneDone = true;
						}
						continue;
					}
					step -= 1;
				}

				if (step < processSpectrumSteps) {
					processSpectrum(step);
					continue;
				}
				step -= processSpectrumSteps;

				if (step < 1) {
					// Copy band objects into spectrum
					for (int c = 0; c < channels; ++c) {
						auto channelBands = bandsForChannel(c);
						auto *spectrumBands = stft.spectrum(c);
						for (int b = 0; b < bands; ++b) {
							spectrumBands[b] = channelBands[b].output;
						}
					}
					continue;
				}
				step -= 1;
				
				if (step < stft.synthesiseSteps()) {
					stft.synthesiseStep(step);
					continue;
				}
			}
#ifdef SIGNALSMITH_STRETCH_PROFILE_PROCESS_ENDSTEP
			SIGNALSMITH_STRETCH_PROFILE_PROCESS_ENDSTEP();
#endif

			++blockProcess.samplesSinceLast;
			if (_splitComputation) stashedOutput.swap(stft.output);
			for (int c = 0; c < channels; ++c) {
				auto &&outputChannel = outputs[c];
				Sample v = 0;
				stft.readOutput(c, 1, &v);
				outputChannel[outputIndex] = v;
			}
			stft.moveOutput(1);
			if (_splitComputation) stashedOutput.swap(stft.output);
		}
		
		copyInput(inputSamples);
		prevInputOffset -= inputSamples;
#ifdef SIGNALSMITH_STRETCH_PROFILE_PROCESS_END
		SIGNALSMITH_STRETCH_PROFILE_PROCESS_END();
#endif
	}

	// Read the remaining output, providing no further input.  If `outputSamples` is more than one interval, it will compute additional blocks assuming a zero-valued input
	template<class Outputs>
	void flush(Outputs &&outputs, int outputSamples, Sample playbackRate=0) {
		struct Zeros {
			struct Channel {
				Sample operator[](int) {
					return 0;
				}
			};
			Channel operator[](int) {
				return {};
			}
		} zeros;
		// If we're asked for more than an interval of extra output, then zero-pad the input
		int outputBlock = std::max<int>(0, outputSamples - stft.defaultInterval());
		if (outputBlock > 0) process(zeros, outputBlock*playbackRate, outputs, outputBlock);

		int tailSamples = outputSamples - outputBlock; // at most one interval
		tmpProcessBuffer.resize(tailSamples);
		stft.finishOutput(1);
		for (int c = 0; c < channels; ++c) {
			stft.readOutput(c, tailSamples, tmpProcessBuffer.data());
			auto &&outputChannel = outputs[c];
			for (int i = 0; i < tailSamples; ++i) {
				outputChannel[outputBlock + i] = tmpProcessBuffer[i];
			}
			stft.readOutput(c, tailSamples, tailSamples, tmpProcessBuffer.data());
			for (int i = 0; i < tailSamples; ++i) {
				outputChannel[outputBlock + tailSamples - 1 - i] -= tmpProcessBuffer[i];
			}
		}
		stft.reset(0.1f);
		// Reset the phase-vocoder stuff, so the next block gets a fresh start
		for (int c = 0; c < channels; ++c) {
			auto channelBands = bandsForChannel(c);
			for (int b = 0; b < bands; ++b) {
				channelBands[b].prevInput = channelBands[b].output = 0;
			}
		}
	}

	// Process a complete audio buffer all in one go
	template<class Inputs, class Outputs>
	bool exact(Inputs &&inputs, int inputSamples, Outputs &&outputs, int outputSamples) {
		Sample playbackRate = inputSamples/Sample(outputSamples);
		auto seekLength = outputSeekLength(playbackRate);
		if (inputSamples < seekLength) {
			// to short for this - zero the output just to be polite
			for (int c = 0; c < channels; ++c) {
				auto &&channel = outputs[c];
				for (int i = 0; i < outputSamples; ++i) {
					channel[i] = 0;
				}
			}
			return false;
		}

		outputSeek(inputs, seekLength);

		int outputIndex = outputSamples - seekLength/playbackRate;
		OffsetIO<Inputs> offsetInput{inputs, seekLength};
		process(offsetInput, inputSamples - seekLength, outputs, outputIndex);
		
		OffsetIO<Outputs> offsetOutput{outputs, outputIndex};
		flush(offsetOutput, outputSamples - outputIndex, playbackRate);
		return true;
	}

private:
	bool _splitComputation = false;
	struct {
		size_t samplesSinceLast = std::numeric_limits<size_t>::max();
		size_t steps = 0;
		size_t step = 0;

		bool newSpectrum = false;
		bool reanalysePrev = false;
		bool mappedFrequencies = false;
		bool processFormants = false;
		bool autoTuneDone = false;
		Sample timeFactor;
	} blockProcess;

	using Complex = std::complex<Sample>;
	static constexpr Sample noiseFloor{Sample(1e-15)};
	static constexpr Sample maxCleanStretch{2}; // time-stretch ratio before we start randomising phases
	size_t silenceCounter = 0;
	bool silenceFirst = true;

	Sample freqMultiplier = 1, freqTonalityLimit = 0.5;
	std::function<Sample(Sample)> customFreqMap = nullptr;

	// --- Monophonic auto-tune state ---
	bool autoTuneEnabled = false;
	double autoTuneSampleRate = 48000;
	double autoTuneConcertA = 440;
	unsigned autoTunePitchClasses = 0;
	std::vector<int> autoTuneTargetNotes; // allowed MIDI notes, ascending (45..81)
	AutoTuneCallback autoTuneCallback;

	// Monophonic pitch tracker. It reuses the exact STFT analysis window the
	// vocoder synthesises from (so the multiplier and the reported decision always
	// belong to the same window), and never buffers audio of its own.
	struct AutoTuneTracker {
		static constexpr int hopSamples = 256;
		static constexpr double minF0 = 110, maxF0 = 880;
		struct Peak { double freq, mag; };
		std::vector<Peak> peaks;
		std::vector<Complex> prevChannelSpec;
		std::vector<double> mag, magSm;
		bool havePrev = false;

		void reset() {
			peaks.clear();
			prevChannelSpec.clear();
			mag.clear();
			magSm.clear();
			havePrev = false;
		}

		double interpMag(double freq, int fftSize, double sampleRate) const {
			double b = freq*fftSize/sampleRate;
			int lo = int(std::floor(b));
			if (lo < 1) return magSm[std::max(0, lo)];
			if (lo >= (int)magSm.size() - 1) return magSm.back();
			double x = b - lo;
			double a = magSm[lo - 1], m = magSm[lo], c = magSm[lo + 1];
			return m + 0.5*((c - a)*x + (a + c - 2*m)*x*x);
		}

		// Fraction of detected-peak magnitude explained by f0's harmonic grid.
		// A missing fundamental is explained by its 2nd/3rd harmonics, while an
		// octave-down guess with an empty odd grid cannot win.
		double explainedFraction(double f0) const {
			double explainedMag = 0, totalMag = 0;
			for (const Peak &p : peaks) {
				totalMag += p.mag;
				double r = p.freq/f0;
				int k = int(std::round(r));
				if (k < 1 || k > 12) continue;
				if (std::abs(r - k)/k < 0.03) explainedMag += p.mag;
			}
			return totalMag > 0 ? explainedMag/totalMag : 0;
		}

		double combScore(double f0, int fftSize, double sampleRate) const {
			double score = 0, wsum = 0;
			int H = std::min(10, int(std::floor(sampleRate*0.45/f0)));
			for (int h = 1; h <= H; ++h) {
				double w = 1.0/std::sqrt(h);
				score += w*interpMag(f0*h, fftSize, sampleRate);
				wsum += w;
			}
			return score/wsum;
		}

		// Weighted average of matched harmonic peak frequencies (sub-bin accurate).
		double refineFromPeaks(double f0) const {
			double num = 0, den = 0;
			for (const Peak &p : peaks) {
				double r = p.freq/f0;
				int k = int(std::round(r));
				if (k < 1 || k > 12 || std::abs(r - k)/k > 0.03) continue;
				double w = p.mag/std::sqrt(k);
				num += w*(p.freq/k);
				den += w;
			}
			return den > 0 ? num/den : f0;
		}

		// Returns true and writes f0 when a monophonic pitched source is present.
		// Magnitudes are combined across channels (no averaging of anti-phase signals),
		// phase comes from channel 0 alone.
		bool analyse(const Complex * const *spectra, int nChannels, int bandCount,
				int fftSize, double sampleRate, double &f0Out) {
			peaks.clear();
			mag.assign(bandCount, 0);
			magSm.assign(bandCount, 0);
			double spectralEnergy = 0;
			for (int b = 0; b < bandCount; ++b) {
				double m = 0;
				for (int c = 0; c < nChannels; ++c) m += std::abs(spectra[c][b]);
				mag[b] = m;
				for (int c = 0; c < nChannels; ++c) {
					double re = spectra[c][b].real(), im = spectra[c][b].imag();
					spectralEnergy += re*re + im*im;
				}
			}
			// Window RMS via Parseval; the STFT is self-normalising so this is the
			// RMS of the signal across the analysis window, independent of host chunking.
			double windowRms = std::sqrt(spectralEnergy/fftSize);
			for (int b = 1; b < bandCount - 1; ++b)
				magSm[b] = 0.25*mag[b - 1] + 0.5*mag[b] + 0.25*mag[b + 1];
			magSm[0] = mag[0];
			magSm[bandCount - 1] = mag[bandCount - 1];

			// Amplitude gate evaluated over the whole analysis window (a full-scale
			// sine's RMS is ~1/sqrt(2), so this matches a 1e-6 peak level), not over
			// whatever host process() chunk happened to trigger the analysis.
			if (!(windowRms > Sample(1e-6)*0.7)) { finishWindow(spectra[0], bandCount); return false; }

			int bMin = std::max(1, int(std::floor(60.0*fftSize/sampleRate)));
			int bMax = std::min(bandCount - 1, int(std::ceil(4000.0*fftSize/sampleRate)));
			double maxMag = 0;
			for (int b = bMin; b < bMax; ++b) {
				if (!(magSm[b] > magSm[b - 1] && magSm[b] >= magSm[b + 1] && magSm[b] > 1e-12)) continue;
				double freq;
				if (havePrev && b < (int)prevChannelSpec.size()) {
					// Phase-vocoder instantaneous frequency; the STFT uses half-bin shift,
					// so bin b's centre frequency is (b + 0.5)*sr/N.
					double expected = 2*M_PI*(b + 0.5)*hopSamples/fftSize;
					double dp = std::arg(spectra[0][b]) - std::arg(prevChannelSpec[b]) - expected;
					dp = std::atan2(std::sin(dp), std::cos(dp));
					freq = ((b + 0.5) + dp*fftSize/(2*M_PI*hopSamples))*sampleRate/fftSize;
				} else {
					double a = magSm[b - 1], c = magSm[b + 1], d = a - 2*magSm[b] + c;
					double shift = d != 0 ? 0.5*(a - c)/d : 0;
					freq = (b + 0.5 + std::max(-1.0, std::min(1.0, shift)))*sampleRate/fftSize;
				}
				peaks.push_back({freq, magSm[b]});
				maxMag = std::max(maxMag, magSm[b]);
			}
			finishWindow(spectra[0], bandCount);
			if (peaks.empty()) return false;

			// Noise rejection: white noise is spectrally flat with no dominant peak.
			double sumM = 0, sumL = 0;
			for (int b = bMin; b < bMax; ++b) {
				sumM += magSm[b];
				sumL += std::log(magSm[b] + 1e-20);
			}
			double avgM = sumM/(bMax - bMin);
			double geoM = std::exp(sumL/(bMax - bMin));
			double flatness = geoM/avgM;
			double prominence = maxMag/(avgM + 1e-20);

			// Score every peak/k candidate. A subharmonic grid can contain the true
			// strong peak as one of its higher harmonics and tie the explained score,
			// so among near-equal scores we keep the highest f0 (the true fundamental
			// cannot be below the lowest partial the data actually contains).
			struct Candidate { double f, explained; };
			std::vector<Candidate> candidates;
			double maxExplained = -1;
			for (const Peak &p : peaks) {
				for (int k = 1; k <= 6; ++k) {
					double f = p.freq/k;
					if (f < minF0*0.97 || f > maxF0*1.03) continue;
					double e = explainedFraction(f);
					candidates.push_back({f, e});
					maxExplained = std::max(maxExplained, e);
				}
			}
			double bestF = 0;
			for (const Candidate &cand : candidates) {
				if (cand.explained >= maxExplained - 0.01 && cand.f > bestF) bestF = cand.f;
			}
			if (flatness > 0.3 || prominence < 4.0 || maxExplained < 0.55) {
				return false;
			}

			double f0 = refineFromPeaks(bestF);
			// Octave sanity check, but never accept a subharmonic whose extra (odd)
			// grid positions are not backed by real spectral energy.
			double cHere = combScore(f0, fftSize, sampleRate);
			double cHalf = f0*0.5 >= minF0*0.97 ? combScore(f0*0.5, fftSize, sampleRate) : -1;
			double cDouble = f0*2 <= maxF0*1.03 ? combScore(f0*2, fftSize, sampleRate) : -1;
			if (cHalf > cHere*1.1 && explainedFraction(f0*0.5) > maxExplained - 0.02)
				f0 = refineFromPeaks(f0*0.5);
			else if (cDouble > cHere*1.1 && explainedFraction(f0*2) >= maxExplained - 0.01)
				f0 = refineFromPeaks(f0*2);
			if (!(f0 >= minF0 && f0 <= maxF0)) return false;
			f0Out = f0;
			return true;
		}

		void finishWindow(const Complex *channelSpec, int bandCount) {
			prevChannelSpec.assign(channelSpec, channelSpec + bandCount);
			havePrev = true;
		}
	};
	AutoTuneTracker autoTuneTracker;

	long long autoTuneWindowIndex = 0;   // analysis windows emitted since last reset/seek/re-configure
	int autoTuneTargetMidi = -1;         // current snapped note (-1 = none)
	int autoTuneUnvoicedRun = 0;         // consecutive unvoiced/quiet input samples

	// Builds the ascending list of allowed MIDI notes (45..81) from the bitmask.
	void buildAutoTuneTargets() {
		autoTuneTargetNotes.clear();
		for (int m = 45; m <= 81; ++m) {
			if (autoTunePitchClasses & (1u << (m % 12))) autoTuneTargetNotes.push_back(m);
		}
	}
	void resetAutoTuneState() {
		autoTuneTracker.reset();
		autoTuneWindowIndex = 0;
		autoTuneTargetMidi = -1;
		autoTuneUnvoicedRun = 0;
	}
	static double midiFreqHz(int midi, double concertA) {
		return concertA*std::pow(2.0, (midi - 69)/12.0);
	}
	// Nearest allowed note; equidistant pitches choose the lower note.
	int nearestTarget(double freqHz) const {
		int best = autoTuneTargetNotes.front();
		double bestDist = std::abs(1200.0*std::log2(freqHz/midiFreqHz(best, autoTuneConcertA)));
		for (int m : autoTuneTargetNotes) {
			double d = std::abs(1200.0*std::log2(freqHz/midiFreqHz(m, autoTuneConcertA)));
			if (d < bestDist - 1e-9 || (std::abs(d - bestDist) <= 1e-9 && m < best)) {
				best = m;
				bestDist = d;
			}
		}
		return best;
	}
	// Note hysteresis: keep the held note until the pitch passes the logarithmic
	// midpoint to an adjacent allowed note plus another 20 cents, so small vibrato
	// cannot flip the target back and forth.
	int chooseTarget(double freqHz) {
		int candidate = nearestTarget(freqHz);
		if (autoTuneTargetMidi < 0) {
			autoTuneTargetMidi = candidate;
			return candidate;
		}
		if (candidate == autoTuneTargetMidi) return autoTuneTargetMidi;
		double fCurr = midiFreqHz(autoTuneTargetMidi, autoTuneConcertA);
		double fCand = midiFreqHz(candidate, autoTuneConcertA);
		double midpoint = std::sqrt(fCurr*fCand); // logarithmic midpoint
		double threshold = midpoint*std::pow(2.0, 20.0/1200.0);
		bool switchNow = (fCand > fCurr) ? (freqHz >= threshold) : (freqHz <= midpoint*std::pow(2.0, -20.0/1200.0));
		if (switchNow) autoTuneTargetMidi = candidate;
		return autoTuneTargetMidi;
	}

	// Called once per actual analysis window, right after the vocoder's spectrum is
	// available. The multiplier decided here drives this same window's synthesis.
	void runAutoTuneAnalysis() {
		const int fftSize = int(stft.fftSamples());
		// Centre of the analysis window, in input samples since reset/seek/re-configure.
		// Derived from the window count rather than consumed-sample accounting, so it is
		// identical for 1:1 processing regardless of host chunk sizes or split computation.
		long long center = -(long long)stft.analysisLatency() + autoTuneWindowIndex*(long long)stft.defaultInterval();
		++autoTuneWindowIndex;

		std::vector<const Complex *> spectra(channels);
		for (int c = 0; c < channels; ++c) spectra[c] = stft.spectrum(c);

		AutoTuneDecision d;
		d.inputSample = center;
		d.targetMidi = -1;
		d.multiplier = 1;

		double f0 = 0;
		bool voiced = autoTuneTracker.analyse(spectra.data(), channels, bands, fftSize,
				autoTuneSampleRate, f0);
		// The amplitude gate (inside the tracker) is window-based and chunking-independent.

		if (voiced) {
			d.voiced = true;
			d.detectedFreq = f0;
			int note = chooseTarget(f0);
			double targetFreq = midiFreqHz(note, autoTuneConcertA);
			d.targetMidi = note;
			d.multiplier = Sample(targetFreq/f0);
			autoTuneTargetMidi = note;
			autoTuneUnvoicedRun = 0;
		} else {
			d.voiced = false;
			d.detectedFreq = 0;
			d.targetMidi = -1;
			d.multiplier = 1;
			// Each analysis window spans one hop; a 4096-sample unvoiced/quiet run
			// releases the held note so a previous phrase cannot control the next.
			autoTuneUnvoicedRun += AutoTuneTracker::hopSamples;
			if (autoTuneUnvoicedRun >= 4096) {
				autoTuneTargetMidi = -1;
				freqMultiplier = 1;
			}
		}

		// Apply the per-window multiplier through the existing frequency-map path.
		freqMultiplier = voiced ? d.multiplier : Sample(1);
		freqTonalityLimit = 1;
		customFreqMap = nullptr;

		if (autoTuneCallback) autoTuneCallback(d);
	}

	// Keeps the held-note release logic correct during the silence fast path,
	// where no analysis window runs. Decisions are only ever emitted from
	// runAutoTuneAnalysis(), so each real window is reported exactly once.
	void pollAutoTune() {
		if (autoTuneUnvoicedRun >= 4096) {
			autoTuneTargetMidi = -1;
			freqMultiplier = 1;
		}
	}
	bool formantCompensation = false; // compensate for pitch/freq change
	Sample formantMultiplier = 1, invFormantMultiplier = 1;

	using STFT = signalsmith::linear::DynamicSTFT<Sample, false, true>;
	STFT stft;
	typename STFT::Input stashedInput;
	typename STFT::Output stashedOutput;
	
	std::vector<Sample> tmpProcessBuffer, tmpPreRollBuffer;

	int channels = 0, bands = 0;
	int configuredBlock = 0, configuredInterval = 0;
	int prevInputOffset = -1;
	bool didSeek = false;
	Sample seekTimeFactor = 1;

	Sample bandToFreq(Sample b) const {
		return stft.binToFreq(b);
	}
	Sample freqToBand(Sample f) const {
		return stft.freqToBin(f);
	}
	
	struct Band {
		Complex input, prevInput{0};
		Complex output{0};
		Sample inputEnergy;
	};
	std::vector<Band> _channelBands;
	Band * bandsForChannel(int channel) {
		return _channelBands.data() + channel*bands;
	}
	template<Complex Band::*member>
	Complex getBand(int channel, int index) {
		if (index < 0 || index >= bands) return 0;
		return _channelBands[index + channel*bands].*member;
	}
	template<Complex Band::*member>
	Complex getFractional(int channel, int lowIndex, Sample fractional) {
		Complex low = getBand<member>(channel, lowIndex);
		Complex high = getBand<member>(channel, lowIndex + 1);
		return low + (high - low)*fractional;
	}
	template<Complex Band::*member>
	Complex getFractional(int channel, Sample inputIndex) {
		int lowIndex = static_cast<int>(std::floor(inputIndex));
		Sample fracIndex = inputIndex - lowIndex;
		return getFractional<member>(channel, lowIndex, fracIndex);
	}
	template<Sample Band::*member>
	Sample getBand(int channel, int index) {
		if (index < 0 || index >= bands) return 0;
		return _channelBands[index + channel*bands].*member;
	}
	template<Sample Band::*member>
	Sample getFractional(int channel, int lowIndex, Sample fractional) {
		Sample low = getBand<member>(channel, lowIndex);
		Sample high = getBand<member>(channel, lowIndex + 1);
		return low + (high - low)*fractional;
	}
	template<Sample Band::*member>
	Sample getFractional(int channel, Sample inputIndex) {
		int lowIndex = std::floor(inputIndex);
		Sample fracIndex = inputIndex - lowIndex;
		return getFractional<member>(channel, lowIndex, fracIndex);
	}

	struct Peak {
		Sample input, output;
	};
	std::vector<Peak> peaks;
	std::vector<Sample> energy, smoothedEnergy;
	struct PitchMapPoint {
		Sample inputBin, freqGrad;
	};
	std::vector<PitchMapPoint> outputMap;
	
	struct Prediction {
		Sample energy = 0;
		Complex input;

		Complex makeOutput(Complex phase) {
			Sample phaseNorm = _impl::norm(phase);
			if (phaseNorm <= noiseFloor) {
				phase = input; // prediction is too weak, fall back to the input
				phaseNorm = _impl::norm(input) + noiseFloor;
			}
			return phase*std::sqrt(energy/phaseNorm);
		}
	};
	std::vector<Prediction> channelPredictions;
	Prediction * predictionsForChannel(int c) {
		return channelPredictions.data() + c*bands;
	}

	// If RandomEngine=void, use std::default_random_engine;
	using RandomEngineImpl = typename std::conditional<
		std::is_void<RandomEngine>::value,
		std::default_random_engine,
		RandomEngine
	>::type;
	RandomEngineImpl randomEngine;

	size_t processSpectrumSteps = 0;
	static constexpr size_t splitMainPrediction = 8; // it's just heavy, since we're blending up to 4 different phase predictions
	void updateProcessSpectrumSteps() {
		processSpectrumSteps = 0;
		if (blockProcess.newSpectrum) processSpectrumSteps += channels;
		if (blockProcess.mappedFrequencies) {
			processSpectrumSteps += smoothEnergySteps;
			processSpectrumSteps += 1; // findPeaks
		}
		processSpectrumSteps += 1; // updating the output map
		processSpectrumSteps += channels; // preliminary phase-vocoder prediction
		processSpectrumSteps += splitMainPrediction;
		if (blockProcess.newSpectrum) processSpectrumSteps += 1; // .input -> .prevInput
		if (blockProcess.processFormants) processSpectrumSteps += 3;
	}
	void processSpectrum(size_t step) {
		Sample timeFactor = blockProcess.timeFactor;
		
		Sample smoothingBins = Sample(stft.fftSamples())/stft.defaultInterval();
		int longVerticalStep = static_cast<int>(std::round(smoothingBins));
		timeFactor = std::max<Sample>(timeFactor, 1/maxCleanStretch);
		bool randomTimeFactor = (timeFactor > maxCleanStretch);
		std::uniform_real_distribution<Sample> timeFactorDist(maxCleanStretch*2*randomTimeFactor - timeFactor, timeFactor);

		if (blockProcess.newSpectrum) {
			if (step < size_t(channels)) {
				int channel = int(step);
				auto bins = bandsForChannel(channel);

				Complex rot = std::polar(Sample(1), bandToFreq(0)*stft.defaultInterval()*Sample(2*M_PI));
				Sample freqStep = bandToFreq(1) - bandToFreq(0);
				Complex rotStep = std::polar(Sample(1), freqStep*stft.defaultInterval()*Sample(2*M_PI));
				 
				for (int b = 0; b < bands; ++b) {
					auto &bin = bins[b];
					bin.output = _impl::mul(bin.output, rot);
					bin.prevInput = _impl::mul(bin.prevInput, rot);
					rot = _impl::mul(rot, rotStep);
				}
				return;
			}
			step -= channels;
		}
		if (blockProcess.mappedFrequencies) {
			if (step < smoothEnergySteps) {
				smoothEnergy(step, smoothingBins);
				return;
			}
			step -= smoothEnergySteps;
			if (step-- == 0) {
				findPeaks();
				return;
			}
		}
		if (step-- == 0) {
			if (blockProcess.mappedFrequencies) {
				updateOutputMap();
			} else { // we're not pitch-shifting, so no need to find peaks etc.
				for (int c = 0; c < channels; ++c) {
					Band *bins = bandsForChannel(c);
					for (int b = 0; b < bands; ++b) {
						bins[b].inputEnergy = _impl::norm(bins[b].input);
					}
				}

				for (int b = 0; b < bands; ++b) {
					outputMap[b] = {Sample(b), 1};
				}
			}
			return;
		}
		if (blockProcess.processFormants) {
			if (step < 3) {
				updateFormants(step);
				return;
			}
			step -= 3;
		}
		// Preliminary output prediction from phase-vocoder
		if (step < size_t(channels)) {
			int c = int(step);
			Band *bins = bandsForChannel(c);
			auto *predictions = predictionsForChannel(c);
			for (int b = 0; b < bands; ++b) {
				auto mapPoint = outputMap[b];
				int lowIndex = static_cast<int>(std::floor(mapPoint.inputBin));
				Sample fracIndex = mapPoint.inputBin - lowIndex;

				Prediction &prediction = predictions[b];
				Sample prevEnergy = prediction.energy;
				prediction.energy = getFractional<&Band::inputEnergy>(c, lowIndex, fracIndex);
				prediction.energy *= std::max<Sample>(0, mapPoint.freqGrad); // scale the energy according to local stretch factor
				prediction.input = getFractional<&Band::input>(c, lowIndex, fracIndex);

				auto &outputBin = bins[b];
				Complex prevInput = getFractional<&Band::prevInput>(c, lowIndex, fracIndex);
				Complex freqTwist = _impl::mul<true>(prediction.input, prevInput);
				Complex phase = _impl::mul(outputBin.output, freqTwist);
				outputBin.output = phase/(std::max(prevEnergy, prediction.energy) + noiseFloor);
			}
			return;
		}
		step -= channels;

		if (step < splitMainPrediction) {
			// Re-predict using phase differences between frequencies
			size_t chunk = step;
			int startB = int(bands*chunk/splitMainPrediction);
			int endB = int(bands*(chunk + 1)/splitMainPrediction);
			for (int b = startB; b < endB; ++b) {
				// Find maximum-energy channel and calculate that
				int maxChannel = 0;
				Sample maxEnergy = predictionsForChannel(0)[b].energy;
				for (int c = 1; c < channels; ++c) {
					Sample e = predictionsForChannel(c)[b].energy;
					if (e > maxEnergy) {
						maxChannel = c;
						maxEnergy = e;
					}
				}

				auto *predictions = predictionsForChannel(maxChannel);
				auto &prediction = predictions[b];
				auto *bins = bandsForChannel(maxChannel);
				auto &outputBin = bins[b];

				Complex phase = 0;
				auto mapPoint = outputMap[b];

				// Upwards vertical steps
				if (b > 0) {
					Sample binTimeFactor = randomTimeFactor ? timeFactorDist(randomEngine) : timeFactor;
					Complex downInput = getFractional<&Band::input>(maxChannel, mapPoint.inputBin - binTimeFactor);
					Complex shortVerticalTwist = _impl::mul<true>(prediction.input, downInput);

					auto &downBin = bins[b - 1];
					phase += _impl::mul(downBin.output, shortVerticalTwist);
					
					if (b >= longVerticalStep) {
						Complex longDownInput = getFractional<&Band::input>(maxChannel, mapPoint.inputBin - longVerticalStep*binTimeFactor);
						Complex longVerticalTwist = _impl::mul<true>(prediction.input, longDownInput);

						auto &longDownBin = bins[b - longVerticalStep];
						phase += _impl::mul(longDownBin.output, longVerticalTwist);
					}
				}
				// Downwards vertical steps
				if (b < bands - 1) {
					auto &upPrediction = predictions[b + 1];
					auto &upMapPoint = outputMap[b + 1];

					Sample binTimeFactor = randomTimeFactor ? timeFactorDist(randomEngine) : timeFactor;
					Complex downInput = getFractional<&Band::input>(maxChannel, upMapPoint.inputBin - binTimeFactor);
					Complex shortVerticalTwist = _impl::mul<true>(upPrediction.input, downInput);

					auto &upBin = bins[b + 1];
					phase += _impl::mul<true>(upBin.output, shortVerticalTwist);
					
					if (b < bands - longVerticalStep) {
						auto &longUpPrediction = predictions[b + longVerticalStep];
						auto &longUpMapPoint = outputMap[b + longVerticalStep];

						Complex longDownInput = getFractional<&Band::input>(maxChannel, longUpMapPoint.inputBin - longVerticalStep*binTimeFactor);
						Complex longVerticalTwist = _impl::mul<true>(longUpPrediction.input, longDownInput);

						auto &longUpBin = bins[b + longVerticalStep];
						phase += _impl::mul<true>(longUpBin.output, longVerticalTwist);
					}
				}

				outputBin.output = prediction.makeOutput(phase);
				
				// All other bins are locked in phase
				for (int c = 0; c < channels; ++c) {
					if (c != maxChannel) {
						auto &channelBin = bandsForChannel(c)[b];
						auto &channelPrediction = predictionsForChannel(c)[b];
						
						Complex channelTwist = _impl::mul<true>(channelPrediction.input, prediction.input);
						Complex channelPhase = _impl::mul(outputBin.output, channelTwist);
						channelBin.output = channelPrediction.makeOutput(channelPhase);
					}
				}
			}
			return;
		}
		step -= splitMainPrediction;

		if (blockProcess.newSpectrum) {
			if (step-- == 0) {
				for (auto &bin : _channelBands) {
					bin.prevInput = bin.input;
				}
			}
		}
	}
	
	// Produces smoothed energy across all channels
	static constexpr size_t smoothEnergySteps = 3;
	Sample smoothEnergyState = 0;
	void smoothEnergy(size_t step, Sample smoothingBins) {
		Sample smoothingSlew = 1/(1 + smoothingBins*Sample(0.5));
		if (step-- == 0) {
			for (auto &e : energy) e = 0;
			for (int c = 0; c < channels; ++c) {
				Band *bins = bandsForChannel(c);
				for (int b = 0; b < bands; ++b) {
					Sample e = _impl::norm(bins[b].input);
					bins[b].inputEnergy = e; // Used for interpolating prediction energy
					energy[b] += e;
				}
			}
			for (int b = 0; b < bands; ++b) {
				smoothedEnergy[b] = energy[b];
			}
			smoothEnergyState = 0;
			return;
		}

		// The two other steps are repeated smoothing passes, down and up
		Sample e = smoothEnergyState;
		for (int b = bands - 1; b >= 0; --b) {
			e += (smoothedEnergy[b] - e)*smoothingSlew;
			smoothedEnergy[b] = e;
		}
		for (int b = 0; b < bands; ++b) {
			e += (smoothedEnergy[b] - e)*smoothingSlew;
			smoothedEnergy[b] = e;
		}
		smoothEnergyState = e;
	}
	
	Sample mapFreq(Sample freq) const {
		if (customFreqMap) return customFreqMap(freq);
		if (freq > freqTonalityLimit) {
			return freq + (freqMultiplier - 1)*freqTonalityLimit;
		}
		return freq*freqMultiplier;
	}
	
	// Identifies spectral peaks using energy across all channels
	void findPeaks() {
		peaks.resize(0);

		int start = 0;
		while (start < bands) {
			if (energy[start] > smoothedEnergy[start]) {
				int end = start;
				Sample bandSum = 0, energySum = 0;
				int maxBin = start;
				while (end < bands && energy[end] > smoothedEnergy[end]) {
					bandSum += end*energy[end];
					energySum += energy[end];
					if (energy[end] > energy[maxBin]) maxBin = end;
					++end;
				}
				Sample avgBand = bandSum/energySum;
				// Auto-tune uses a denser zero-padded FFT and benefits from sub-bin
				// peak placement; the manual path keeps its original energy-centroid
				// behaviour exactly.
				if (autoTuneEnabled && maxBin > 0 && maxBin < bands - 1) {
					Sample eL = energy[maxBin - 1], e0 = energy[maxBin], eR = energy[maxBin + 1];
					Sample denom = eL - 2*e0 + eR;
					if (std::abs(denom) > Sample(1e-30)) {
						Sample shift = Sample(0.5)*(eL - eR)/denom;
						shift = std::max(Sample(-1), std::min(Sample(1), shift));
						avgBand = maxBin + shift;
					}
				}
				Sample avgFreq = bandToFreq(avgBand);
				peaks.emplace_back(Peak{avgBand, freqToBand(mapFreq(avgFreq))});

				start = end;
			}
			++start;
		}
	}
	
	void updateOutputMap() {
		if (peaks.empty()) {
			for (int b = 0; b < bands; ++b) {
				outputMap[b] = {Sample(b), 1};
			}
			return;
		}
		Sample bottomOffset = peaks[0].input - peaks[0].output;
		for (int b = 0; b < std::min(bands, static_cast<int>(std::ceil(peaks[0].output))); ++b) {
			outputMap[b] = {b + bottomOffset, 1};
		}
		// Interpolate between points
		for (size_t p = 1; p < peaks.size(); ++p) {
			const Peak &prev = peaks[p - 1], &next = peaks[p];
			Sample rangeScale = 1/(next.output - prev.output);
			Sample outOffset = prev.input - prev.output;
			Sample outScale = next.input - next.output - prev.input + prev.output;
			Sample gradScale = outScale*rangeScale;
			int startBin = std::max(0, static_cast<int>(std::ceil(prev.output)));
			int endBin = std::min(bands, static_cast<int>(std::ceil(next.output)));
			for (int b = startBin; b < endBin; ++b) {
				Sample r = (b - prev.output)*rangeScale;
				Sample h = r*r*(3 - 2*r);
				Sample outB = b + outOffset + h*outScale;
				
				Sample gradH = 6*r*(1 - r);
				Sample gradB = 1 + gradH*gradScale;
				
				outputMap[b] = {outB, gradB};
			}
		}
		Sample topOffset = peaks.back().input - peaks.back().output;
		for (int b = std::max(0, static_cast<int>(peaks.back().output)); b < bands; ++b) {
			outputMap[b] = {b + topOffset, 1};
		}
	}

	// If we mapped formants the same way as mapFreq(), this would be the inverse
	Sample invMapFormant(Sample freq) const {
		if (freq*invFormantMultiplier > freqTonalityLimit) {
			return freq + (1 - formantMultiplier)*freqTonalityLimit;
		}
		return freq*invFormantMultiplier;
	}

	Sample freqEstimateWeighted = 0;
	Sample freqEstimateWeight = 0;
	Sample estimateFrequency() {
		// 3 highest peaks in the input
		std::array<int, 3> peakIndices{0, 0, 0};
		for (int b = 1; b < bands - 1; ++b) {
			Sample e = formantMetric[b];
			// local maxima only
			if (e < formantMetric[b - 1] || e <= formantMetric[b + 1]) continue;
			
			if (e > formantMetric[peakIndices[0]]) {
				if (e > formantMetric[peakIndices[1]]) {
					if (e > formantMetric[peakIndices[2]]) {
						peakIndices = {peakIndices[1], peakIndices[2], b};
					} else {
						peakIndices = {peakIndices[1], b, peakIndices[2]};
					}
				} else {
					peakIndices[0] = b;
				}
			}
		}
		
		// VERY rough pitch estimation
		int peakEstimate = peakIndices[2];
		if (formantMetric[peakIndices[1]] > formantMetric[peakIndices[2]]*0.1) {
			int diff = std::abs(peakEstimate - peakIndices[1]);
			if (diff > peakEstimate/8 && diff < peakEstimate*7/8) peakEstimate = peakEstimate%diff;
			if (formantMetric[peakIndices[0]] > formantMetric[peakIndices[2]]*0.01) {
				diff = std::abs(peakEstimate - peakIndices[0]);
				if (diff > peakEstimate/8 && diff < peakEstimate*7/8) peakEstimate = peakEstimate%diff;
			}
		}
		Sample weight = formantMetric[peakIndices[2]];
		// Smooth it out a bit
		freqEstimateWeighted += (peakEstimate*weight - freqEstimateWeighted)*Sample(0.25);
		freqEstimateWeight += (weight - freqEstimateWeight)*Sample(0.25);
		
		return freqEstimateWeighted/(freqEstimateWeight + Sample(1e-30));
	}
	
	Sample freqEstimate;
	
	std::vector<Sample> formantMetric;
	Sample formantBaseFreq = 0;
	void updateFormants(size_t step) {
		if (step-- == 0) {
			for (auto &e : formantMetric) e = 0;
			for (int c = 0; c < channels; ++c) {
				Band *bins = bandsForChannel(c);
				for (int b = 0; b < bands; ++b) {
					formantMetric[b] += bins[b].inputEnergy;
				}
			}

			freqEstimate = freqToBand(formantBaseFreq);
			if (formantBaseFreq <= 0) freqEstimate = estimateFrequency();
		} else if (step-- == 0) {
			Sample decay = 1 - 1/(freqEstimate*Sample(0.5) + 1);
			Sample e = 0;
			for (size_t repeat = 0; repeat < 2; ++repeat) {
				for (int b = bands - 1; b >= 0; --b) {
					e = std::max(formantMetric[b], e*decay);
					formantMetric[b] = e;
				}
				for (int b = 0; b < bands; ++b) {
					e = std::max(formantMetric[b], e*decay);
					formantMetric[b] = e;
				}
			}
			decay = 1/decay;
			for (size_t repeat = 0; repeat < 2; ++repeat) {
				for (int b = bands - 1; b >= 0; --b) {
					e = std::min(formantMetric[b], e*decay);
					formantMetric[b] = e;
				}
				for (int b = 0; b < bands; ++b) {
					e = std::min(formantMetric[b], e*decay);
					formantMetric[b] = e;
				}
			}
		} else {
			auto getFormant = [&](Sample band) -> Sample {
				if (band < 0) return 0;
				band = std::min(band, static_cast<Sample>(bands));
				int floorBand = std::floor(band);
				Sample fracBand = band - floorBand;
				Sample low = formantMetric[floorBand], high = formantMetric[floorBand + 1];
				return low + (high - low)*fracBand;
			};

			for (int b = 0; b < bands; ++b) {
				Sample inputF = bandToFreq(static_cast<Sample>(b));
				Sample outputF = formantCompensation ? mapFreq(inputF) : inputF;
				outputF = invMapFormant(outputF);

				Sample inputE = formantMetric[b];
				Sample targetE = getFormant(freqToBand(outputF));

				Sample formantRatio = targetE/(inputE + Sample(1e-30));
				Sample energyRatio = formantRatio;

				for (int c = 0; c < channels; ++c) {
					Band *bins = bandsForChannel(c);
					// This is what's used to decide the output energy, so this affects the output
					bins[b].inputEnergy *= energyRatio;
				}
			}
		}
	}

	// Proxy class to avoid copying/allocating anything
	template<class Io>
	struct OffsetIO {
		Io &io;
		int offset;

		struct Channel {
			Io &io;
			int channel;
			int offset;
			
			auto operator[](int i) -> decltype(io[0][0]) {
				return io[channel][i + offset];
			}
		};
		Channel operator[](int c) {
			return {io, c, offset};
		}
	};
};

}} // namespace
#endif // include guard
