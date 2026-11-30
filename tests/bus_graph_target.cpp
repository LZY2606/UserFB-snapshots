#include "task_support/check.h"

#include "ISound.h"
#include "IReader.h"
#include "sequence/Sequence.h"
#include "sequence/SequenceEntry.h"
#include "sequence/BusGraph.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace aud;

namespace
{
	const SampleRate RATE = 48000.0;
	const float PAN = 0.70710678118654752f;
	const double EPS = 2e-5;

	long long framesFor(double seconds)
	{
		return static_cast<long long>(seconds * RATE + 0.5);
	}

	double timeFor(long long frame)
	{
		return static_cast<double>(frame) / RATE;
	}

	std::vector<float> makeSignal(int frames, int channels, float phase)
	{
		std::vector<float> data(static_cast<size_t>(frames) * channels);

		for(int i = 0; i < frames; i++)
		{
			for(int c = 0; c < channels; c++)
				data[static_cast<size_t>(i) * channels + c] =
					0.11f * std::sin(0.0131f * i + 0.7f * c + phase) +
					0.031f * std::cos(0.041f * i + 0.3f * c + phase) +
					0.007f * std::sin(0.19f * i + phase);
		}

		return data;
	}

	struct Counters
	{
		long long readers = 0;
		long long samples = 0;
	};

	class TestReader : public IReader
	{
	private:
		std::shared_ptr<const std::vector<float> > m_data;
		Specs m_specs;
		long long m_position;
		std::shared_ptr<Counters> m_counters;

	public:
		TestReader(std::shared_ptr<const std::vector<float> > data, Specs specs, std::shared_ptr<Counters> counters) :
			m_data(data), m_specs(specs), m_position(0), m_counters(counters)
		{
		}

		virtual bool isSeekable() const { return true; }

		virtual void seek(int position)
		{
			m_position = std::max(0, position);
		}

		virtual int getLength() const
		{
			return static_cast<int>(m_data->size() / m_specs.channels);
		}

		virtual int getPosition() const
		{
			return static_cast<int>(m_position);
		}

		virtual Specs getSpecs() const
		{
			return m_specs;
		}

		virtual void read(int& length, bool& eos, sample_t* buffer)
		{
			long long frames = static_cast<long long>(m_data->size() / m_specs.channels);
			long long available = std::max<long long>(0, frames - m_position);
			int n = static_cast<int>(std::min<long long>(length, available));

			if(n > 0)
			{
				std::copy(m_data->begin() + m_position * m_specs.channels,
						  m_data->begin() + (m_position + n) * m_specs.channels,
						  buffer);
				m_position += n;
				m_counters->samples += n;
			}

			length = n;
			eos = m_position >= frames;

			if(n == 0)
				eos = true;
		}
	};

	class TestSound : public ISound
	{
	private:
		std::shared_ptr<const std::vector<float> > m_data;
		Specs m_specs;

	public:
		std::shared_ptr<Counters> counters;

		TestSound(std::vector<float> data, int channels) :
			m_data(std::make_shared<const std::vector<float> >(std::move(data))),
			counters(std::make_shared<Counters>())
		{
			m_specs.rate = RATE;
			m_specs.channels = static_cast<Channels>(channels);
		}

		virtual std::shared_ptr<IReader> createReader()
		{
			counters->readers++;
			return std::make_shared<TestReader>(m_data, m_specs, counters);
		}
	};

	Specs monoSpecs()
	{
		Specs specs;
		specs.rate = RATE;
		specs.channels = CHANNELS_MONO;
		return specs;
	}

	Specs stereoSpecs()
	{
		Specs specs;
		specs.rate = RATE;
		specs.channels = CHANNELS_STEREO;
		return specs;
	}

	BusSend send(unsigned bus, float gain)
	{
		BusSend result;
		result.bus = bus;
		result.gain = gain;
		return result;
	}

	BusEdge edge(unsigned id, unsigned from, unsigned to, unsigned delay, float gain)
	{
		BusEdge result;
		result.id = id;
		result.from = from;
		result.to = to;
		result.delay = delay;
		result.gain = gain;
		return result;
	}

	BusGraph graph(unsigned buses, std::vector<BusEdge> edges, std::vector<float> output)
	{
		BusGraph result;
		result.buses = buses;
		result.edges = std::move(edges);
		result.output = std::move(output);
		return result;
	}

	bool sameGraph(const BusGraph& a, const BusGraph& b)
	{
		if(a.buses != b.buses || a.output != b.output || a.edges.size() != b.edges.size())
			return false;

		for(size_t i = 0; i < a.edges.size(); i++)
		{
			const BusEdge& x = a.edges[i];
			const BusEdge& y = b.edges[i];

			if(x.id != y.id || x.from != y.from || x.to != y.to || x.delay != y.delay || x.gain != y.gain)
				return false;
		}

		return true;
	}

	bool sameSends(const std::vector<BusSend>& a, const std::vector<BusSend>& b)
	{
		if(a.size() != b.size())
			return false;

		for(size_t i = 0; i < a.size(); i++)
			if(a[i].bus != b[i].bus || a[i].gain != b[i].gain)
				return false;

		return true;
	}

	bool throwsInvalid(const std::function<void()>& fn)
	{
		try
		{
			fn();
		}
		catch(const std::invalid_argument&)
		{
			return true;
		}
		catch(...)
		{
			return false;
		}

		return false;
	}

	/// Reference entry state in output frames.
	struct RefEntry
	{
		const std::vector<float>* pcm;
		int channels;
		long long begin;
		long long end; // negative means source determined
		long long skip;
		std::vector<BusSend> sends;
		bool muted;

		RefEntry() : pcm(nullptr), channels(1), begin(0), end(-1), skip(0), muted(false) {}
	};

	/// Sample by sample reference renderer, independent from the library.
	class RefRenderer
	{
	private:
		struct Arrival
		{
			unsigned bus;
			double l;
			double r;
		};

		BusGraph m_graph;
		std::map<long long, std::vector<Arrival> > m_pending;

		void resolve(unsigned bus, int channel, long long frame, const std::vector<double>& input,
					 std::vector<double>& cache, std::vector<char>& known)
		{
			size_t index = static_cast<size_t>(bus) * m_channels + channel;

			if(known[index])
				return;

			double value = input[index];
			known[index] = 1;

			for(const BusEdge& e : m_graph.edges)
				if(e.delay == 0 && e.to == bus && e.from != bus)
				{
					resolve(e.from, channel, frame, input, cache, known);
					value += cache[static_cast<size_t>(e.from) * m_channels + channel] * e.gain;
				}
				else if(e.delay == 0 && e.to == bus && e.from == bus)
				{
					// A zero delay self loop is rejected by validation.
					value += value * e.gain;
				}

			cache[index] = value;
		}

	public:
		int m_channels;

		RefRenderer() : m_graph(), m_channels(2)
		{
			m_graph.buses = 1;
			m_graph.output.push_back(1.0f);
		}

		void setGraph(const BusGraph& g, int channels = 2)
		{
			m_graph = g;
			m_channels = channels;

			for(auto it = m_pending.begin(); it != m_pending.end();)
			{
				std::vector<Arrival>& list = it->second;
				auto out = list.begin();

				for(auto a = list.begin(); a != list.end(); ++a)
					if(a->bus < g.buses)
					{
						*out = *a;
						++out;
					}

				list.erase(out, list.end());

				if(list.empty())
					it = m_pending.erase(it);
				else
					++it;
			}
		}

		void render(long long start, int count, const std::vector<RefEntry>& entries, std::vector<float>& out)
		{
			out.clear();
			const unsigned buses = m_graph.buses;
			const int channels = m_channels;

			std::vector<double> input(static_cast<size_t>(buses) * channels);
			std::vector<double> value(static_cast<size_t>(buses) * channels);
			std::vector<double> cache(static_cast<size_t>(buses) * channels);
			std::vector<char> known(static_cast<size_t>(buses) * channels);

			for(int i = 0; i < count; i++)
			{
				long long frame = start + i;

				std::fill(input.begin(), input.end(), 0.0);

				for(const RefEntry& e : entries)
				{
					long long frames = static_cast<long long>(e.pcm->size() / e.channels);
					long long end = e.end < 0 ? frames : std::min(e.end, frames);

					if(frame < e.begin || frame >= end)
						continue;

					long long index = e.skip + (frame - e.begin);

					if(index < 0 || index >= frames)
						continue;

					double l, r;

					if(e.channels == 1)
					{
						l = r = (*e.pcm)[index];

						if(channels == 2)
						{
							l *= PAN;
							r *= PAN;
						}
					}
					else
					{
						l = (*e.pcm)[index * 2];
						r = (*e.pcm)[index * 2 + 1];

						if(channels == 1)
						{
							l += r;
							r = 0;
						}
					}

					if(e.muted)
						l = r = 0;

					for(const BusSend& s : e.sends)
					{
						input[static_cast<size_t>(s.bus) * channels] += l * s.gain;

						if(channels > 1)
							input[static_cast<size_t>(s.bus) * channels + 1] += r * s.gain;
					}
				}

				auto pending = m_pending.find(frame);

				if(pending != m_pending.end())
				{
					for(const Arrival& a : pending->second)
					{
						input[static_cast<size_t>(a.bus) * channels] += a.l;

						if(channels > 1)
							input[static_cast<size_t>(a.bus) * channels + 1] += a.r;
					}

					m_pending.erase(pending);
				}

				std::fill(known.begin(), known.end(), 0);

				for(unsigned b = 0; b < buses; b++)
					for(int c = 0; c < channels; c++)
						resolve(b, c, frame, input, cache, known);

				for(unsigned b = 0; b < buses; b++)
				{
					double l = cache[static_cast<size_t>(b) * channels];
					double r = channels > 1 ? cache[static_cast<size_t>(b) * channels + 1] : l;

					for(const BusEdge& e : m_graph.edges)
						if(e.delay > 0 && e.from == b)
						{
							Arrival a;
							a.bus = e.to;
							a.l = l * e.gain;
							a.r = r * e.gain;
							m_pending[frame + e.delay].push_back(a);
						}
				}

				for(int c = 0; c < channels; c++)
				{
					double sum = 0;

					for(unsigned b = 0; b < buses; b++)
						sum += cache[static_cast<size_t>(b) * channels + c] * m_graph.output[b];

					out.push_back(static_cast<float>(sum));
				}
			}
		}
	};

	struct EditPoint
	{
		long long frame;
		std::function<void()> fn;
	};

	std::vector<float> readChunked(Sequence& sequence, int total, int channels, int chunk, std::vector<EditPoint> edits)
	{
		std::shared_ptr<IReader> reader = sequence.createReader();
		std::vector<float> out(static_cast<size_t>(total) * channels, 0.0f);

		std::sort(edits.begin(), edits.end(), [](const EditPoint& a, const EditPoint& b) { return a.frame < b.frame; });

		long long position = 0;
		size_t next_edit = 0;

		while(position < total)
		{
			// Apply every edit whose absolute frame is reached. A pending
			// edit never falls inside a read because reads stop on the edit
			// boundary, so the same absolute frame is hit for any chunking.
			while(next_edit < edits.size() && edits[next_edit].frame <= position)
			{
				edits[next_edit].fn();
				next_edit++;
			}

			long long stop = total;

			if(next_edit < edits.size())
			{
				stop = edits[next_edit].frame;

				if(stop <= position)
				{
					edits[next_edit].fn();
					next_edit++;
					continue;
				}
			}

			while(position < stop)
			{
				int length = static_cast<int>(std::min<long long>(chunk, stop - position));
				bool eos = false;
				reader->read(length, eos, out.data() + static_cast<size_t>(position) * channels);

				if(length <= 0)
					return out;

				position += length;
			}
		}

		return out;
	}

	double maxError(const std::vector<float>& actual, const std::vector<float>& expected, size_t begin = 0)
	{
		if(actual.size() != expected.size())
			return std::numeric_limits<double>::infinity();

		double result = 0;

		for(size_t i = begin; i < actual.size(); i++)
			result = std::max(result, std::fabs(static_cast<double>(actual[i]) - expected[i]));

		return result;
	}

	void fill(RefEntry& entry, const std::vector<float>& pcm, int channels, long long begin, long long end, long long skip)
	{
		entry.pcm = &pcm;
		entry.channels = channels;
		entry.begin = begin;
		entry.end = end;
		entry.skip = skip;
	}

	std::shared_ptr<SequenceEntry> addEntry(Sequence& sequence, std::shared_ptr<TestSound> sound,
											long long begin, long long end, long long skip,
											const std::vector<BusSend>& sends)
	{
		std::shared_ptr<SequenceEntry> entry = sequence.add(sound,
			timeFor(begin),
			end < 0 ? -1.0 : timeFor(end),
			timeFor(skip));
		entry->setRelative(true);
		entry->setBusSends(sends);
		return entry;
	}

	// ------------------------------------------------------------------
	// recurrence
	// ------------------------------------------------------------------

	RefEntry referenceEntry(const std::vector<float>& pcm, int channels, long long begin, long long end, long long skip,
							const std::vector<BusSend>& sends)
	{
		RefEntry entry;
		fill(entry, pcm, channels, begin, end, skip);
		entry.sends = sends;
		return entry;
	}

	int case_zero_delay_diamond()
	{
		std::vector<float> pcm = makeSignal(4000, 1, 0.0f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 4000, 0, {send(0, 1.0f)});

		BusGraph g = graph(4,
			{edge(1, 0, 1, 0, 0.5f), edge(2, 0, 2, 0, 0.25f), edge(3, 1, 3, 0, 0.5f), edge(4, 2, 3, 0, 0.5f)},
			{0.0f, 0.0f, 0.0f, 1.0f});
		sequence.setBusGraph(g);

		std::vector<float> actual = readChunked(sequence, 4000, 1, 64, {});

		RefRenderer reference;
		reference.setGraph(g, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 4000, 0, {send(0, 1.0f)})};
		std::vector<float> expected;
		reference.render(0, 4000, entries, expected);

		TASK_CHECK(maxError(actual, expected) <= EPS);

		// The diamond must sum both paths, not overwrite one of them.
		TASK_CHECK(std::fabs(actual[100] - 0.375f * pcm[100]) <= 2e-6f);
		return 0;
	}

	int case_one_frame_feedback()
	{
		std::vector<float> pcm = makeSignal(3000, 1, 1.3f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 3000, 0, {send(0, 1.0f)});

		BusGraph g = graph(1, {edge(1, 0, 0, 1, 0.5f)}, {1.0f});
		sequence.setBusGraph(g);

		std::vector<float> actual = readChunked(sequence, 3000, 1, 37, {});

		RefRenderer reference;
		reference.setGraph(g, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 3000, 0, {send(0, 1.0f)})};
		std::vector<float> expected;
		reference.render(0, 3000, entries, expected);

		TASK_CHECK(maxError(actual, expected) <= EPS);

		// Direct recurrence y[n] = x[n] + 0.5 y[n-1] (pcm is already routed).
		double previous = 0;
		double error = 0;

		for(int i = 0; i < 3000; i++)
		{
			double value = pcm[i] + 0.5 * previous;
			error = std::max(error, std::fabs(actual[i] - value));
			previous = value;
		}

		TASK_CHECK(error <= EPS);
		return 0;
	}

	int case_positive_delay_cycle()
	{
		std::vector<float> pcm = makeSignal(2600, 1, 2.1f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 2600, 0, {send(0, 1.0f)});

		// A cycle through positive delays stays causal.
		BusGraph g = graph(2, {edge(1, 0, 1, 2, 0.5f), edge(2, 1, 0, 1, 0.5f)}, {1.0f, 0.0f});
		sequence.setBusGraph(g);

		std::vector<float> actual = readChunked(sequence, 2600, 1, 113, {});

		RefRenderer reference;
		reference.setGraph(g, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 2600, 0, {send(0, 1.0f)})};
		std::vector<float> expected;
		reference.render(0, 2600, entries, expected);

		TASK_CHECK(maxError(actual, expected) <= EPS);
		return 0;
	}

	int case_stereo_channels()
	{
		std::vector<float> pcm = makeSignal(2500, 2, 0.8f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 2);

		Sequence sequence(stereoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 2500, 0, {send(0, 1.0f)});

		BusGraph g = graph(2, {edge(1, 0, 1, 3, 0.5f), edge(2, 1, 0, 5, 0.25f)}, {1.0f, 0.75f});
		sequence.setBusGraph(g);

		std::vector<float> actual = readChunked(sequence, 2500, 2, 29, {});

		RefRenderer reference;
		reference.setGraph(g);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 2, 0, 2500, 0, {send(0, 1.0f)})};
		std::vector<float> expected;
		reference.render(0, 2500, entries, expected);

		TASK_CHECK(maxError(actual, expected) <= EPS);

		double difference = 0;

		for(int i = 0; i < 2500; i++)
			difference = std::max(difference, std::fabs(static_cast<double>(actual[i * 2]) - actual[i * 2 + 1]));

		// The two channels are genuinely independent.
		TASK_CHECK(difference > 0.01);
		return 0;
	}

	int case_mono_to_stereo_default_pan()
	{
		std::vector<float> pcm = makeSignal(1200, 1, 0.4f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(stereoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 1200, 0, {send(0, 1.0f)});

		BusGraph g = graph(1, {}, {1.0f});
		sequence.setBusGraph(g);

		std::vector<float> actual = readChunked(sequence, 1200, 2, 61, {});

		for(int i = 0; i < 1200; i++)
		{
			TASK_CHECK(std::fabs(actual[i * 2] - PAN * pcm[i]) <= EPS);
			TASK_CHECK(std::fabs(actual[i * 2 + 1] - PAN * pcm[i]) <= EPS);
		}

		return 0;
	}

	int case_tail_after_entry_end()
	{
		std::vector<float> pcm = makeSignal(500, 1, 0.0f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 100, 0, {send(0, 1.0f)});

		BusGraph g = graph(2, {edge(1, 0, 1, 120, 1.0f)}, {0.0f, 1.0f});
		sequence.setBusGraph(g);

		std::vector<float> actual = readChunked(sequence, 500, 1, 41, {});

		RefRenderer reference;
		reference.setGraph(g, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 100, 0, {send(0, 1.0f)})};
		std::vector<float> expected;
		reference.render(0, 500, entries, expected);

		TASK_CHECK(maxError(actual, expected) <= EPS);

		// The delayed tail is audible after the entry ended, exactly in the
		// arrival window and nowhere else.
		float peak = 0;

		for(int i = 0; i < 120; i++)
			TASK_CHECK(std::fabs(actual[i]) < 2e-6f);

		for(int i = 120; i < 220; i++)
			peak = std::max(peak, std::fabs(actual[i]));

		TASK_CHECK(peak > 0.05f);

		for(int i = 220; i < 500; i++)
			TASK_CHECK(std::fabs(actual[i]) < 2e-6f);
		return 0;
	}

	int case_multiple_output_gains()
	{
		std::vector<float> pcm = makeSignal(1800, 1, 1.7f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 1800, 0, {send(0, 1.0f)});

		BusGraph g = graph(3,
			{edge(1, 0, 1, 0, 0.5f), edge(2, 1, 2, 4, 0.5f), edge(3, 2, 0, 2, 0.25f)},
			{0.25f, 0.5f, 1.0f});
		sequence.setBusGraph(g);

		std::vector<float> actual = readChunked(sequence, 1800, 1, 67, {});

		RefRenderer reference;
		reference.setGraph(g, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 1800, 0, {send(0, 1.0f)})};
		std::vector<float> expected;
		reference.render(0, 1800, entries, expected);

		TASK_CHECK(maxError(actual, expected) <= EPS);
		return 0;
	}

	// ------------------------------------------------------------------
	// live_routes
	// ------------------------------------------------------------------

	int case_edge_change_between_reads()
	{
		std::vector<float> pcm = makeSignal(2500, 1, 0.9f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 2500, 0, {send(0, 1.0f)});

		BusGraph first = graph(2, {edge(1, 0, 1, 30, 0.5f)}, {1.0f, 1.0f});
		BusGraph second = graph(2, {edge(1, 0, 1, 30, -0.5f), edge(2, 1, 0, 0, 0.25f)}, {1.0f, 0.5f});
		sequence.setBusGraph(first);

		std::vector<float> actual = readChunked(sequence, 2500, 1, 93, {{700, [&]() { sequence.setBusGraph(second); }}});

		RefRenderer reference;
		reference.setGraph(first, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 2500, 0, {send(0, 1.0f)})};
		std::vector<float> part, expected;
		reference.render(0, 700, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		reference.setGraph(second, 1);
		reference.render(700, 1800, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());

		TASK_CHECK(maxError(actual, expected) <= EPS);
		return 0;
	}

	int case_inflight_retarget()
	{
		std::vector<float> pcm = makeSignal(1400, 1, 2.6f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 1400, 0, {send(0, 1.0f)});

		BusGraph first = graph(3, {edge(7, 0, 1, 50, 0.5f)}, {1.0f, 1.0f, 1.0f});
		BusGraph second = graph(3, {edge(7, 0, 2, 5, -0.25f)}, {1.0f, 1.0f, 1.0f});
		sequence.setBusGraph(first);

		std::vector<float> actual = readChunked(sequence, 1400, 1, 53, {{100, [&]() { sequence.setBusGraph(second); }}});

		RefRenderer reference;
		reference.setGraph(first, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 1400, 0, {send(0, 1.0f)})};
		std::vector<float> part, expected;
		reference.render(0, 100, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		reference.setGraph(second, 1);
		reference.render(100, 1300, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());

		TASK_CHECK(maxError(actual, expected) <= EPS);

		// The in flight contribution from frame 10 still arrives on bus 1 at 60.
		TASK_CHECK(std::fabs(actual[60]) > 0.001f);
		return 0;
	}

	int case_delete_and_reuse_id()
	{
		std::vector<float> pcm = makeSignal(1600, 1, 4.2f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 1600, 0, {send(0, 1.0f)});

		BusGraph first = graph(3, {edge(7, 0, 1, 40, 0.5f)}, {1.0f, 1.0f, 1.0f});
		BusGraph removed = graph(3, {}, {1.0f, 1.0f, 1.0f});
		BusGraph reused = graph(3, {edge(7, 0, 2, 3, 0.25f)}, {1.0f, 1.0f, 1.0f});
		sequence.setBusGraph(first);

		std::vector<float> actual = readChunked(sequence, 1600, 1, 17, {
			{100, [&]() { sequence.setBusGraph(removed); }},
			{150, [&]() { sequence.setBusGraph(reused); }}
		});

		RefRenderer reference;
		reference.setGraph(first, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 1600, 0, {send(0, 1.0f)})};
		std::vector<float> part, expected;
		reference.render(0, 100, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		reference.setGraph(removed, 1);
		reference.render(100, 50, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		reference.setGraph(reused, 1);
		reference.render(150, 1450, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());

		TASK_CHECK(maxError(actual, expected) <= EPS);
		return 0;
	}

	int case_shrink_cancels_pending()
	{
		std::vector<float> pcm = makeSignal(900, 1, 0.2f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 900, 0, {send(0, 1.0f)});

		BusGraph first = graph(3,
			{edge(1, 0, 2, 200, 1.0f), edge(2, 0, 1, 200, 0.5f)},
			{1.0f, 1.0f, 1.0f});
		BusGraph smaller = graph(2, {edge(2, 0, 1, 200, 0.5f)}, {1.0f, 1.0f});
		BusGraph widened = graph(3, {edge(2, 0, 1, 200, 0.5f)}, {1.0f, 1.0f, 1.0f});
		sequence.setBusGraph(first);

		// While shrunk, the pending contribution targeting bus 2 is dropped.
		// Widening back to three buses must not revive it.
		std::vector<float> actual = readChunked(sequence, 900, 1, 31, {
			{50, [&]() { sequence.setBusGraph(smaller); }},
			{150, [&]() { sequence.setBusGraph(widened); }}
		});

		RefRenderer reference;
		reference.setGraph(first, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 900, 0, {send(0, 1.0f)})};
		std::vector<float> part, expected;
		reference.render(0, 50, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		reference.setGraph(smaller, 1);
		reference.render(50, 100, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		reference.setGraph(widened, 1);
		reference.render(150, 750, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());

		TASK_CHECK(maxError(actual, expected) <= EPS);

		// Compare against a scene that never had the bus 2 edge at all.
		Sequence plainScene(monoSpecs(), 24, false);
		addEntry(plainScene, sound, 0, 900, 0, {send(0, 1.0f)});
		plainScene.setBusGraph(widened);
		std::vector<float> plain = readChunked(plainScene, 900, 1, 31, {});
		TASK_CHECK(maxError(actual, plain) <= EPS);
		return 0;
	}

	int case_send_change_between_reads()
	{
		std::vector<float> pcm = makeSignal(1100, 1, 3.3f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		std::shared_ptr<SequenceEntry> entry = addEntry(sequence, sound, 0, 1100, 0, {send(0, 1.0f)});

		BusGraph g = graph(2, {edge(1, 0, 1, 20, 0.5f)}, {1.0f, 1.0f});
		sequence.setBusGraph(g);

		std::vector<BusSend> changed = {send(0, 0.5f), send(1, 0.5f)};
		std::vector<float> actual = readChunked(sequence, 1100, 1, 43, {{400, [&]() { entry->setBusSends(changed); }}});

		RefRenderer reference;
		reference.setGraph(g, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 1100, 0, {send(0, 1.0f)})};
		std::vector<float> part, expected;
		reference.render(0, 400, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		entries[0].sends = changed;
		reference.render(400, 700, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());

		TASK_CHECK(maxError(actual, expected) <= EPS);
		return 0;
	}

	int case_multiple_readers()
	{
		std::vector<float> pcm = makeSignal(1500, 1, 1.1f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 1500, 0, {send(0, 1.0f)});

		BusGraph g = graph(2, {edge(1, 0, 1, 11, 0.5f), edge(2, 1, 0, 7, 0.25f)}, {1.0f, 0.5f});
		sequence.setBusGraph(g);

		RefRenderer reference;
		reference.setGraph(g, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 1500, 0, {send(0, 1.0f)})};
		std::vector<float> expected;
		reference.render(0, 1500, entries, expected);

		std::shared_ptr<IReader> a = sequence.createReader();
		std::shared_ptr<IReader> b = sequence.createReader();
		std::vector<float> outA(1500), outB(1500);

		int length = 300;
		bool eos = false;
		b->read(length, eos, outB.data());
		TASK_CHECK(length == 300);
		TASK_CHECK(maxError(std::vector<float>(outB.begin(), outB.begin() + 300),
							std::vector<float>(expected.begin(), expected.begin() + 300)) <= EPS);

		length = 1500;
		a->read(length, eos, outA.data());
		TASK_CHECK(length == 1500);
		TASK_CHECK(maxError(outA, expected) <= EPS);

		length = 1200;
		b->read(length, eos, outB.data() + 300);
		TASK_CHECK(length == 1200);
		TASK_CHECK(maxError(outB, expected) <= EPS);
		return 0;
	}

	int case_one_source_read_once()
	{
		std::vector<float> pcm = makeSignal(900, 1, 2.2f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);

		BusGraph g = graph(4,
			{edge(1, 1, 0, 0, 0.5f), edge(2, 2, 3, 2, 0.5f)},
			{1.0f, 0.5f, 0.25f, 0.75f});
		sequence.setBusGraph(g);
		addEntry(sequence, sound, 0, 900, 0, {send(0, 0.25f), send(1, 0.25f), send(2, 0.25f), send(3, 0.25f)});

		std::vector<float> actual = readChunked(sequence, 900, 1, 128, {});

		RefRenderer reference;
		reference.setGraph(g, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 900, 0,
			{send(0, 0.25f), send(1, 0.25f), send(2, 0.25f), send(3, 0.25f)})};
		std::vector<float> expected;
		reference.render(0, 900, entries, expected);

		TASK_CHECK(maxError(actual, expected) <= EPS);

		// Four sends must share one reader and one pass over the material.
		TASK_CHECK(sound->counters->readers == 1);
		TASK_CHECK(sound->counters->samples == 900);
		return 0;
	}

	int case_invalid_inputs_preserve_state()
	{
		std::vector<float> pcm = makeSignal(600, 1, 0.6f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		std::shared_ptr<SequenceEntry> entry = addEntry(sequence, sound, 0, 600, 0, {send(0, 1.0f)});

		// Defaults.
		BusGraph defaults = sequence.getBusGraph();
		TASK_CHECK(defaults.buses == 1);
		TASK_CHECK(defaults.output.size() == 1 && defaults.output[0] == 1.0f);
		TASK_CHECK(defaults.edges.empty());
		TASK_CHECK(sameSends(entry->getBusSends(), {send(0, 1.0f)}));

		BusGraph good = graph(2, {edge(1, 0, 1, 10, 0.5f)}, {1.0f, 1.0f});
		sequence.setBusGraph(good);
		TASK_CHECK(sameGraph(sequence.getBusGraph(), good));

		std::vector<BusGraph> badGraphs;

		BusGraph g = good;
		g.buses = 0;
		g.output = {};
		badGraphs.push_back(g);

		g = good;
		g.buses = 9;
		g.output = std::vector<float>(9, 1.0f);
		badGraphs.push_back(g);

		g = good;
		g.output = {1.0f};
		badGraphs.push_back(g);

		g = good;
		g.output = {1.0f, std::numeric_limits<float>::quiet_NaN()};
		badGraphs.push_back(g);

		g = good;
		g.output = {1.0f, 1.5f};
		badGraphs.push_back(g);

		g = good;
		g.edges.push_back(edge(1, 0, 0, 5, 0.5f));
		badGraphs.push_back(g);

		g = good;
		g.edges.push_back(edge(2, 0, 2, 5, 0.5f));
		badGraphs.push_back(g);

		g = good;
		g.edges.push_back(edge(2, 1, 0, 5000, 0.5f));
		badGraphs.push_back(g);

		g = good;
		g.edges.push_back(edge(2, 1, 0, 5, std::numeric_limits<float>::infinity()));
		badGraphs.push_back(g);

		g = good;
		g.edges.push_back(edge(2, 1, 0, 5, 2.0f));
		badGraphs.push_back(g);

		g = graph(2, {edge(1, 0, 0, 0, 0.5f)}, {1.0f, 1.0f});
		badGraphs.push_back(g);

		g = graph(2, {edge(1, 0, 1, 0, 0.5f), edge(2, 1, 0, 0, 0.5f)}, {1.0f, 1.0f});
		badGraphs.push_back(g);

		for(const BusGraph& bad : badGraphs)
			TASK_CHECK(throwsInvalid([&]() { sequence.setBusGraph(bad); }));

		TASK_CHECK(sameGraph(sequence.getBusGraph(), good));

		// Shrinking below an existing send target is rejected and keeps the graph.
		BusGraph shrink = graph(1, {}, {1.0f});
		entry->setBusSends({send(1, 0.5f)});
		TASK_CHECK(throwsInvalid([&]() { sequence.setBusGraph(shrink); }));
		TASK_CHECK(sameGraph(sequence.getBusGraph(), good));
		TASK_CHECK(sameSends(entry->getBusSends(), {send(1, 0.5f)}));

		std::vector<std::vector<BusSend> > badSends;

		badSends.push_back({send(0, 0.5f), send(0, 0.5f)});
		badSends.push_back({send(2, 0.5f)});
		badSends.push_back({send(0, std::numeric_limits<float>::quiet_NaN())});
		badSends.push_back({send(0, std::numeric_limits<float>::infinity())});

		for(const auto& bad : badSends)
			TASK_CHECK(throwsInvalid([&]() { entry->setBusSends(bad); }));

		TASK_CHECK(sameSends(entry->getBusSends(), {send(1, 0.5f)}));

		// The still valid configuration keeps rendering correctly.
		entry->setBusSends({send(0, 1.0f)});
		BusGraph finalGraph = graph(2, {edge(1, 0, 1, 10, 0.5f)}, {1.0f, 0.5f});
		sequence.setBusGraph(finalGraph);

		std::vector<float> actual = readChunked(sequence, 600, 1, 47, {});

		RefRenderer reference;
		reference.setGraph(finalGraph, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 600, 0, {send(0, 1.0f)})};
		std::vector<float> expected;
		reference.render(0, 600, entries, expected);

		TASK_CHECK(maxError(actual, expected) <= EPS);
		return 0;
	}

	// ------------------------------------------------------------------
	// timeline
	// ------------------------------------------------------------------

	int case_frame_boundaries_not_fps()
	{
		std::vector<float> pcm = makeSignal(6000, 1, 0.0f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 1000, 3500, 200, {send(0, 1.0f)});

		BusGraph g = graph(1, {}, {1.0f});
		sequence.setBusGraph(g);

		std::vector<float> actual = readChunked(sequence, 6000, 1, 97, {});

		RefRenderer reference;
		reference.setGraph(g, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 1000, 3500, 200, {send(0, 1.0f)})};
		std::vector<float> expected;
		reference.render(0, 6000, entries, expected);

		TASK_CHECK(maxError(actual, expected) <= EPS);

		// The edit boundaries are audio frames, not 1/24 s video frames.
		TASK_CHECK(std::fabs(actual[999]) < 1e-7f);
		TASK_CHECK(std::fabs(actual[1000] - pcm[200]) <= EPS);
		TASK_CHECK(std::fabs(actual[3499] - pcm[200 + 2499]) <= EPS);
		TASK_CHECK(std::fabs(actual[3500]) < 1e-7f);
		return 0;
	}

	int case_chunk_invariance()
	{
		std::vector<float> pcm = makeSignal(4000, 1, 1.9f);

		BusGraph first = graph(3,
			{edge(1, 0, 1, 0, 0.5f), edge(2, 0, 2, 17, 0.5f)},
			{1.0f, 0.5f, 1.0f});
		BusGraph second = graph(3,
			{edge(2, 0, 2, 7, -0.5f)},
			{0.5f, 1.0f, 0.0f});

		// 1582 is divisible by 1, 7 and 113 so every chunking hits the edit.
		const long long editFrame = 1582;
		const int total = 4000;

		std::vector<std::vector<float> > results;

		for(int chunk : {1, 7, 113, total})
		{
			std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);
			Sequence sequence(monoSpecs(), 24, false);
			addEntry(sequence, sound, 0, total, 0, {send(0, 1.0f)});
			sequence.setBusGraph(first);

			results.push_back(readChunked(sequence, total, 1, chunk, {
				{editFrame, [&]() { sequence.setBusGraph(second); }}
			}));
		}

		RefRenderer reference;
		reference.setGraph(first, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, total, 0, {send(0, 1.0f)})};
		std::vector<float> part, expected;
		reference.render(0, static_cast<int>(editFrame), entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		reference.setGraph(second, 1);
		reference.render(static_cast<int>(editFrame), total - static_cast<int>(editFrame), entries, part);
		expected.insert(expected.end(), part.begin(), part.end());

		for(const auto& result : results)
			TASK_CHECK(maxError(result, expected) <= EPS);

		for(size_t i = 1; i < results.size(); i++)
			TASK_CHECK(maxError(results[i], results[0]) <= EPS);

		return 0;
	}

	int case_seek_matches_suffix()
	{
		std::vector<float> pcm = makeSignal(4000, 1, 0.35f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 3000, 0, {send(0, 1.0f)});

		BusGraph g = graph(2, {edge(1, 0, 1, 5, 0.5f), edge(2, 1, 0, 3, 0.25f)}, {1.0f, 0.5f});
		sequence.setBusGraph(g);

		std::shared_ptr<IReader> full = sequence.createReader();
		std::vector<float> expected(4000);
		int length = 4000;
		bool eos = false;
		full->read(length, eos, expected.data());
		TASK_CHECK(length == 4000);

		std::shared_ptr<IReader> seeker = sequence.createReader();
		seeker->seek(1500);
		TASK_CHECK(seeker->getPosition() == 1500);

		std::vector<float> actual(2500);
		length = 2500;
		seeker->read(length, eos, actual.data());
		TASK_CHECK(length == 2500);
		TASK_CHECK(maxError(actual, std::vector<float>(expected.begin() + 1500, expected.end())) <= EPS);
		return 0;
	}

	int case_seek_uses_current_graph()
	{
		std::vector<float> pcm = makeSignal(4000, 1, 1.4f);

		BusGraph first = graph(2, {edge(1, 0, 1, 200, 1.0f)}, {1.0f, 0.0f});
		BusGraph current = graph(2, {edge(1, 0, 1, 9, 0.5f)}, {1.0f, 1.0f});

		// Reference for the current configuration played from the start.
		RefRenderer reference;
		reference.setGraph(current, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm, 1, 0, 4000, 0, {send(0, 1.0f)})};
		std::vector<float> expected;
		reference.render(0, 3000, entries, expected);

		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);
		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 0, 4000, 0, {send(0, 1.0f)});
		sequence.setBusGraph(first);

		std::shared_ptr<IReader> reader = sequence.createReader();
		std::vector<float> warmup(1000);
		int length = 1000;
		bool eos = false;
		reader->read(length, eos, warmup.data());

		// A new graph applies to the seek replay and all old arrivals are dropped.
		sequence.setBusGraph(current);
		reader->seek(1200);

		std::vector<float> actual(1800);
		length = 1800;
		reader->read(length, eos, actual.data());
		TASK_CHECK(length == 1800);
		TASK_CHECK(maxError(actual, std::vector<float>(expected.begin() + 1200, expected.begin() + 3000)) <= EPS);
		return 0;
	}

	int case_seek_with_crop()
	{
		std::vector<float> pcm = makeSignal(5000, 1, 2.8f);
		std::shared_ptr<TestSound> sound = std::make_shared<TestSound>(pcm, 1);

		Sequence sequence(monoSpecs(), 24, false);
		addEntry(sequence, sound, 300, 2800, 150, {send(0, 1.0f)});

		BusGraph g = graph(2,
			{edge(1, 0, 1, 13, 0.5f), edge(2, 1, 0, 2, 0.25f)},
			{1.0f, 0.5f});
		sequence.setBusGraph(g);

		std::shared_ptr<IReader> full = sequence.createReader();
		std::vector<float> expected(3200);
		int length = 3200;
		bool eos = false;
		full->read(length, eos, expected.data());
		TASK_CHECK(length == 3200);

		std::shared_ptr<IReader> seeker = sequence.createReader();
		seeker->seek(1500);
		std::vector<float> actual(1700);
		length = 1700;
		seeker->read(length, eos, actual.data());
		TASK_CHECK(length == 1700);
		TASK_CHECK(maxError(actual, std::vector<float>(expected.begin() + 1500, expected.end())) <= EPS);
		return 0;
	}

	int case_move_mute_and_setsound()
	{
		std::vector<float> pcm1 = makeSignal(4000, 1, 0.15f);
		std::vector<float> pcm2 = makeSignal(4000, 1, 1.25f);
		std::shared_ptr<TestSound> sound1 = std::make_shared<TestSound>(pcm1, 1);
		std::shared_ptr<TestSound> sound2 = std::make_shared<TestSound>(pcm2, 1);

		Sequence sequence(monoSpecs(), 24, false);
		std::shared_ptr<SequenceEntry> entry = addEntry(sequence, sound1, 0, 4000, 0, {send(0, 1.0f)});

		BusGraph g = graph(2, {edge(1, 0, 1, 3, 0.5f)}, {1.0f, 0.5f});
		sequence.setBusGraph(g);

		std::vector<EditPoint> edits = {
			{800, [&]() { entry->move(timeFor(1000), timeFor(3500), timeFor(50)); }},
			{1600, [&]() { entry->mute(true); }},
			{2000, [&]() { entry->mute(false); entry->setSound(sound2); }}
		};

		std::vector<float> actual = readChunked(sequence, 4000, 1, 71, edits);

		RefRenderer reference;
		reference.setGraph(g, 1);
		std::vector<RefEntry> entries = {referenceEntry(pcm1, 1, 0, 4000, 0, {send(0, 1.0f)})};
		std::vector<float> part, expected;
		reference.render(0, 800, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		fill(entries[0], pcm1, 1, 1000, 3500, 50);
		reference.render(800, 800, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		entries[0].muted = true;
		reference.render(1600, 400, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());
		entries[0].muted = false;
		fill(entries[0], pcm2, 1, 1000, 3500, 50);
		reference.render(2000, 2000, entries, part);
		expected.insert(expected.end(), part.begin(), part.end());

		TASK_CHECK(maxError(actual, expected) <= EPS);
		return 0;
	}

} // namespace

extern const struct task_case task_cases[] = {
	{"recurrence", "zero_delay_diamond", case_zero_delay_diamond},
	{"recurrence", "one_frame_feedback", case_one_frame_feedback},
	{"recurrence", "positive_delay_cycle", case_positive_delay_cycle},
	{"recurrence", "stereo_channels", case_stereo_channels},
	{"recurrence", "mono_to_stereo_default_pan", case_mono_to_stereo_default_pan},
	{"recurrence", "tail_after_entry_end", case_tail_after_entry_end},
	{"recurrence", "multiple_output_gains", case_multiple_output_gains},
	{"live_routes", "edge_change_between_reads", case_edge_change_between_reads},
	{"live_routes", "inflight_retarget", case_inflight_retarget},
	{"live_routes", "delete_and_reuse_id", case_delete_and_reuse_id},
	{"live_routes", "shrink_cancels_pending", case_shrink_cancels_pending},
	{"live_routes", "send_change_between_reads", case_send_change_between_reads},
	{"live_routes", "multiple_readers", case_multiple_readers},
	{"live_routes", "one_source_read_once", case_one_source_read_once},
	{"live_routes", "invalid_inputs_preserve_state", case_invalid_inputs_preserve_state},
	{"timeline", "frame_boundaries_not_fps", case_frame_boundaries_not_fps},
	{"timeline", "chunk_invariance", case_chunk_invariance},
	{"timeline", "seek_matches_suffix", case_seek_matches_suffix},
	{"timeline", "seek_uses_current_graph", case_seek_uses_current_graph},
	{"timeline", "seek_with_crop", case_seek_with_crop},
	{"timeline", "move_mute_and_setsound", case_move_mute_and_setsound},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
