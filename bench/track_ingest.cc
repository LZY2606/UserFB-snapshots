// Fleet tracking replay: vehicles report GPS fixes in time order, each fix is
// inserted into a disk-backed R*-tree behind a page buffer, then the dispatch
// console runs viewport and nearest-vehicle lookups against the index.
//
// usage: track_ingest [--vehicles N] [--fixes N] [--seed N] [--buffer PAGES]
//                     [--burst N] [--queries N] [--knn N] [--dump FILE] [--dir DIR]
//
// --burst N: each device uploads N consecutive fixes per connection.
#include <spatialindex/SpatialIndex.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

using namespace SpatialIndex;

// Pass-through storage manager that counts the page traffic reaching the
// on-disk files (everything the buffer could not absorb).
class CountingStorage : public IStorageManager
{
public:
	explicit CountingStorage(IStorageManager* sm) : m_sm(sm) {}
	void loadByteArray(const id_type page, uint32_t& len, uint8_t** data) override
	{
		++loads;
		m_sm->loadByteArray(page, len, data);
		bytesRead += len;
	}
	void storeByteArray(id_type& page, const uint32_t len, const uint8_t* const data) override
	{
		++stores;
		bytesWritten += len;
		m_sm->storeByteArray(page, len, data);
	}
	void deleteByteArray(const id_type page) override
	{
		++deletes;
		m_sm->deleteByteArray(page);
	}
	void flush() override { m_sm->flush(); }

	uint64_t loads = 0, stores = 0, deletes = 0, bytesRead = 0, bytesWritten = 0;

private:
	IStorageManager* m_sm;
};

class IdCollector : public IVisitor
{
public:
	std::vector<id_type> ids;
	void visitNode(const INode&) override {}
	void visitData(const IData& d) override { ids.push_back(d.getIdentifier()); }
	void visitData(std::vector<const IData*>& v) override
	{
		for (auto* d : v) ids.push_back(d->getIdentifier());
	}
};

static double cpuSeconds()
{
	return static_cast<double>(clock()) / CLOCKS_PER_SEC;
}

static uint64_t fnv(uint64_t h, uint64_t v)
{
	for (int i = 0; i < 8; ++i)
	{
		h ^= (v >> (8 * i)) & 0xff;
		h *= 1099511628211ULL;
	}
	return h;
}

int main(int argc, char** argv)
{
	uint32_t vehicles = 400, fixes = 60000, seed = 7, bufferPages = 64, queries = 2000, knn = 1000, burst = 24;
	std::string dump, dir;

	for (int i = 1; i < argc; ++i)
	{
		std::string a = argv[i];
		auto next = [&]() -> const char* {
			if (i + 1 >= argc) { fprintf(stderr, "missing value for %s\n", a.c_str()); exit(2); }
			return argv[++i];
		};
		if (a == "--vehicles") vehicles = static_cast<uint32_t>(atol(next()));
		else if (a == "--fixes") fixes = static_cast<uint32_t>(atol(next()));
		else if (a == "--seed") seed = static_cast<uint32_t>(atol(next()));
		else if (a == "--burst") burst = std::max<uint32_t>(1, static_cast<uint32_t>(atol(next())));
		else if (a == "--buffer") bufferPages = static_cast<uint32_t>(atol(next()));
		else if (a == "--queries") queries = static_cast<uint32_t>(atol(next()));
		else if (a == "--knn") knn = static_cast<uint32_t>(atol(next()));
		else if (a == "--dump") dump = next();
		else if (a == "--dir") dir = next();
		else { fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
	}

	bool ownDir = false;
	if (dir.empty())
	{
		char tmpl[] = "/tmp/track_ingest.XXXXXX";
		const char* base = getenv("TMPDIR");
		std::string t = std::string(base ? base : "/tmp") + "/track_ingest.XXXXXX";
		std::vector<char> buf(t.begin(), t.end());
		buf.push_back('\0');
		char* d = mkdtemp(buf.data());
		if (d == nullptr) d = mkdtemp(tmpl);
		if (d == nullptr) { perror("mkdtemp"); return 1; }
		dir = d;
		ownDir = true;
	}
	std::string baseName = dir + "/fleet";

	// Vehicles drive around a 40 km x 40 km metro area (metres), one fix
	// every few seconds; fixes arrive interleaved across the fleet.
	std::mt19937_64 rng(seed);
	std::uniform_real_distribution<double> uni(0.0, 1.0);
	std::normal_distribution<double> gauss(0.0, 1.0);
	struct Veh { double x, y, hx, hy, speed; };
	std::vector<Veh> fleet(vehicles);
	for (auto& v : fleet)
	{
		v.x = 2000.0 + 36000.0 * uni(rng);
		v.y = 2000.0 + 36000.0 * uni(rng);
		double a = 2.0 * M_PI * uni(rng);
		v.hx = std::cos(a);
		v.hy = std::sin(a);
		v.speed = 4.0 + 14.0 * uni(rng);
	}

	std::vector<double> fx(fixes), fy(fixes);

	double t0 = cpuSeconds();

	IStorageManager* disk = StorageManager::createNewDiskStorageManager(baseName, 4096);
	CountingStorage counting(disk);
	StorageManager::IBuffer* buffer = StorageManager::createNewRandomEvictionsBuffer(counting, bufferPages, false);

	id_type indexId;
	ISpatialIndex* tree = RTree::createNewRTree(*buffer, 0.7, 100, 100, 2, RTree::RV_RSTAR, indexId);

	for (uint32_t i = 0; i < fixes; ++i)
	{
		Veh& v = fleet[(i / burst) % vehicles];
		double turn = 0.15 * gauss(rng);
		double hx = v.hx * std::cos(turn) - v.hy * std::sin(turn);
		double hy = v.hx * std::sin(turn) + v.hy * std::cos(turn);
		v.hx = hx; v.hy = hy;
		double step = v.speed * (3.0 + 2.0 * uni(rng));
		v.x += v.hx * step;
		v.y += v.hy * step;
		if (v.x < 0 || v.x > 40000) { v.hx = -v.hx; v.x = std::min(40000.0, std::max(0.0, v.x)); }
		if (v.y < 0 || v.y > 40000) { v.hy = -v.hy; v.y = std::min(40000.0, std::max(0.0, v.y)); }
		double acc = 3.0 + 12.0 * uni(rng); // GPS accuracy radius in metres
		double lo[2] = {v.x - acc, v.y - acc};
		double hi[2] = {v.x + acc, v.y + acc};
		fx[i] = v.x; fy[i] = v.y;
		Region r(lo, hi, 2);
		tree->insertData(0, nullptr, r, i);
	}

	double t1 = cpuSeconds();
	uint64_t ingestLoads = counting.loads, ingestStores = counting.stores;

	FILE* out = dump.empty() ? nullptr : fopen(dump.c_str(), "w");
	uint64_t h = 1469598103934665603ULL, hits = 0;
	for (uint32_t q = 0; q < queries; ++q)
	{
		// dispatcher viewport centred near a recent fix
		uint32_t anchor = fixes - 1 - static_cast<uint32_t>(uni(rng) * std::min<uint32_t>(fixes, 20 * vehicles));
		double w = 150.0 + 1200.0 * uni(rng), hgt = 150.0 + 900.0 * uni(rng);
		double lo[2] = {fx[anchor] - w / 2, fy[anchor] - hgt / 2};
		double hi[2] = {fx[anchor] + w / 2, fy[anchor] + hgt / 2};
		Region r(lo, hi, 2);
		IdCollector c;
		tree->intersectsWithQuery(r, c);
		std::sort(c.ids.begin(), c.ids.end());
		hits += c.ids.size();
		h = fnv(h, c.ids.size());
		for (auto id : c.ids) h = fnv(h, static_cast<uint64_t>(id));
		if (out)
		{
			fprintf(out, "W %u %zu", q, c.ids.size());
			for (auto id : c.ids) fprintf(out, " %lld", static_cast<long long>(id));
			fprintf(out, "\n");
		}
	}
	for (uint32_t q = 0; q < knn; ++q)
	{
		double p[2] = {40000.0 * uni(rng), 40000.0 * uni(rng)};
		Point pt(p, 2);
		IdCollector c;
		tree->nearestNeighborQuery(8, pt, c);
		std::sort(c.ids.begin(), c.ids.end());
		h = fnv(h, c.ids.size());
		for (auto id : c.ids) h = fnv(h, static_cast<uint64_t>(id));
		if (out)
		{
			fprintf(out, "K %u %zu", q, c.ids.size());
			for (auto id : c.ids) fprintf(out, " %lld", static_cast<long long>(id));
			fprintf(out, "\n");
		}
	}
	double t2 = cpuSeconds();

	bool valid = tree->isIndexValid();
	IStatistics* st = nullptr;
	tree->getStatistics(&st);
	uint64_t data = st->getNumberOfData();
	delete st;

	delete tree;
	delete buffer;
	disk->flush();
	delete disk;
	if (out) fclose(out);

	printf("fleet: %u vehicles, %u fixes, buffer %u pages\n", vehicles, fixes, bufferPages);
	printf("index: data=%llu valid=%s\n", static_cast<unsigned long long>(data), valid ? "yes" : "no");
	printf("queries: %u windows (%llu hits), %u knn, digest=%016llx\n", queries,
		static_cast<unsigned long long>(hits), knn, static_cast<unsigned long long>(h));
	printf("disk pages: ingest loads=%llu stores=%llu | query loads=%llu stores=%llu | total=%llu\n",
		static_cast<unsigned long long>(ingestLoads), static_cast<unsigned long long>(ingestStores),
		static_cast<unsigned long long>(counting.loads - ingestLoads),
		static_cast<unsigned long long>(counting.stores - ingestStores),
		static_cast<unsigned long long>(counting.loads + counting.stores));
	printf("cpu: ingest %.3f s, queries %.3f s\n", t1 - t0, t2 - t1);

	if (ownDir)
	{
		unlink((baseName + ".idx").c_str());
		unlink((baseName + ".dat").c_str());
		rmdir(dir.c_str());
	}
	return 0;
}
