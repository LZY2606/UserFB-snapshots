# Go-MeltySynth

Go-MeltySynth is a SoundFont synthesizer written in Go, ported from [MeltySynth for C#](https://github.com/sinshu/meltysynth).



## Features

* Suitable for both real-time and offline synthesis.
* Support for standard MIDI files.
* No dependencies other than the standard library.



## Demo

https://www.youtube.com/watch?v=HLta6pASIFg

[![Youtube video](https://img.youtube.com/vi/HLta6pASIFg/0.jpg)](https://www.youtube.com/watch?v=HLta6pASIFg)



## Installation

```
go get github.com/sinshu/go-meltysynth
```



## Examples

An example code to synthesize a simple chord:

```go
// Load the SoundFont.
sf2, _ := os.Open("TimGM6mb.sf2")
soundFont, _ := meltysynth.NewSoundFont(sf2)
sf2.Close()

// Create the synthesizer.
settings := meltysynth.NewSynthesizerSettings(44100)
synthesizer, _ := meltysynth.NewSynthesizer(soundFont, settings)

// Play some notes (middle C, E, G).
synthesizer.NoteOn(0, 60, 100)
synthesizer.NoteOn(0, 64, 100)
synthesizer.NoteOn(0, 67, 100)

// The output buffer (3 seconds).
length := 3 * settings.SampleRate
left := make([]float32, length)
right := make([]float32, length)

// Render the waveform.
synthesizer.Render(left, right)
```

### Paged loading from an `io.ReaderAt`

`NewSoundFont` reads the whole `smpl` sample pool into `WaveData`. If the
source can seek, `NewSoundFontReaderAt` loads only the RIFF/list headers,
`INFO` and `pdta` up front and keeps the source for synthesis. Samples are
pulled in through a bounded, soundfont-wide LRU page cache; `WaveData` stays
`nil`.

```go
f, _ := os.Open("BigFont.sf2")
defer f.Close()
info, _ := f.Stat()

// 1024 int16 samples per page, at most 64 pages resident.
// pageFrames must be >= 2 and maxPages >= 1.
soundFont, err := meltysynth.NewSoundFontReaderAt(f, info.Size(), 1024, 64)
```

The source is owned by the caller and must stay open and unchanged for as long
as the `SoundFont`, or any `Synthesizer` using it, is in use. The loader does
not close it. Only 16-bit PCM fonts laid out as `INFO`, `sdta`, `pdta` are
supported; 24-bit (`sm24`) and compressed samples are rejected at load time,
as are out-of-range metadata addresses.

`SampleCacheStats` reports `(residentPages, capacityPages, loads)`.

When the source is paged, a failed page read is not silent. `Render` panics
with the error; `RenderChecked` returns it:

```go
left := make([]float32, 512)
right := make([]float32, 512)

n, err := synthesizer.RenderChecked(left, right)
if err != nil {
	// n frames were written before the failed block; left[:n] and
	// right[:n] are valid, the rest is untouched. This synthesizer is
	// now failed (sticky, even across Reset); other synthesizers on the
	// same SoundFont are unaffected.
}
```

Both buffers must have the same length; `RenderChecked` rejects a mismatch
before changing any state. `Render` and `RenderChecked` produce identical
audio when no read error occurs.

Another example code to synthesize a MIDI file:

```go
// Load the SoundFont.
sf2, _ := os.Open("TimGM6mb.sf2")
soundFont, _ := meltysynth.NewSoundFont(sf2)
sf2.Close()

// Create the synthesizer.
settings := meltysynth.NewSynthesizerSettings(44100)
synthesizer, _ := meltysynth.NewSynthesizer(soundFont, settings)

// Load the MIDI file.
mid, _ := os.Open("C:\\Windows\\Media\\flourish.mid")
midiFile, _ := meltysynth.NewMidiFile(mid)
mid.Close()

// Create the MIDI sequencer.
sequencer := meltysynth.NewMidiFileSequencer(synthesizer)
sequencer.Play(midiFile, true)

// The output buffer.
length := int(float64(settings.SampleRate) * float64(midiFile.GetLength()) / float64(time.Second))
left := make([]float32, length)
right := make([]float32, length)

// Render the waveform.
sequencer.Render(left, right)
```



## Todo

* __Wave synthesis__
    - [x] SoundFont reader
    - [x] Waveform generator
    - [x] Envelope generator
    - [x] Low-pass filter
    - [x] Vibrato LFO
    - [x] Modulation LFO
* __MIDI message processing__
    - [x] Note on/off
    - [x] Bank selection
    - [x] Modulation
    - [x] Volume control
    - [x] Pan
    - [x] Expression
    - [x] Hold pedal
    - [x] Program change
    - [x] Pitch bend
    - [x] Tuning
* __Effects__
    - [x] Reverb
    - [x] Chorus
* __Other things__
    - [x] Standard MIDI file support
    - [x] Performace optimization



## License

Go-MeltySynth is available under [the MIT license](LICENSE.txt).
