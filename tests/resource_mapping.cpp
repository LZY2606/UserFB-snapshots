// Regression tests for section-aware resource directory reading.
//
// Coordinate convention used by the images below:
//   * offsets stored INSIDE the resource tree (directory entries, UTF-16 names)
//     are relative to the resource directory root RVA;
//   * a leaf's IMAGE_RESOURCE_DATA_ENTRY::OffsetToData is an independent image RVA.
// The reader must translate both through the real section mapping instead of
// treating the whole image as one contiguous file region.
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

#include "task_support/check.h"
#include "pelib/MzHeader.h"
#include "pelib/PeHeader.h"
#include "pelib/ResourceDirectory.h"

using namespace PeLib;

namespace
{
	// --------------------------------------------------------------- tiny PE builder

	constexpr std::uint32_t kPeOffset = 0x80;       // e_lfanew
	constexpr std::uint32_t kSizeOfHeaders = 0x200;
	constexpr std::uint32_t kNameString = 0x80000000u;
	constexpr std::uint32_t kDataIsDirectory = 0x80000000u;

	struct SectionSpec
	{
		const char* name;
		std::uint32_t va;
		std::uint32_t virtualSize;
		std::uint32_t raw;
		std::uint32_t rawSize;
	};

	struct Blob
	{
		std::size_t offset;
		std::vector<unsigned char> data;
	};

	void put16(std::vector<unsigned char>& b, std::size_t p, std::uint32_t v)
	{
		b.at(p) = static_cast<unsigned char>(v & 0xff);
		b.at(p + 1) = static_cast<unsigned char>((v >> 8) & 0xff);
	}

	void put32(std::vector<unsigned char>& b, std::size_t p, std::uint32_t v)
	{
		for (int i = 0; i < 4; ++i)
			b.at(p + i) = static_cast<unsigned char>((v >> (8 * i)) & 0xff);
	}

	void put64(std::vector<unsigned char>& b, std::size_t p, std::uint64_t v)
	{
		for (int i = 0; i < 8; ++i)
			b.at(p + i) = static_cast<unsigned char>((v >> (8 * i)) & 0xff);
	}

	void putBytes(std::vector<unsigned char>& b, std::size_t p, const char* s)
	{
		for (; *s; ++s)
			b.at(p++) = static_cast<unsigned char>(*s);
	}

	// Builds a synthetic, non-executable PE image. Section specs are emitted in the
	// given order, which is intentionally allowed to differ from virtual address order.
	std::vector<unsigned char> buildImage(
			int bits,
			std::uint32_t resourceRva,
			std::uint32_t sizeOfImage,
			const std::vector<SectionSpec>& sections,
			const std::vector<Blob>& blobs)
	{
		const bool pe32 = (bits == 32);
		const std::uint32_t optMagic = pe32 ? 0x10b : 0x20b;
		const std::uint16_t machine = pe32 ? 0x14c : 0x8664;
		const std::uint32_t optSize = pe32 ? 224 : 240;

		std::size_t needed = kSizeOfHeaders;
		for (const SectionSpec& s : sections)
			needed = std::max(needed, static_cast<std::size_t>(s.raw) + s.rawSize);
		for (const Blob& blob : blobs)
			needed = std::max(needed, blob.offset + blob.data.size());

		std::vector<unsigned char> img(needed, 0);

		// DOS header: signature and e_lfanew only.
		put16(img, 0x00, 0x5a4d);
		put32(img, 0x3c, kPeOffset);

		// NT signature and file header.
		put32(img, kPeOffset, 0x4550);
		put16(img, kPeOffset + 4, machine);
		put16(img, kPeOffset + 6, static_cast<std::uint32_t>(sections.size()));
		put16(img, kPeOffset + 20, optSize);
		put16(img, kPeOffset + 22, 0x0102); // EXECUTABLE_IMAGE | 32BIT_MACHINE

		// Optional header, laid out in exactly the order PeHeader::readHeader parses it.
		std::size_t o = kPeOffset + 24;
		put16(img, o, optMagic); o += 2;
		o += 2; // linker versions
		o += 12; // SizeOfCode / InitializedData / UninitializedData
		o += 4;  // AddressOfEntryPoint
		o += 4;  // BaseOfCode
		if (pe32)
			o += 4; // BaseOfData
		if (pe32) { put32(img, o, 0x400000); o += 4; }
		else { put64(img, o, 0x140000000ULL); o += 8; }
		put32(img, o, 0x1000); o += 4; // SectionAlignment
		put32(img, o, 0x200);  o += 4; // FileAlignment
		o += 12; // OS / image / subsystem versions: six 16-bit fields
		o += 4; // Win32VersionValue
		put32(img, o, sizeOfImage); o += 4;      // SizeOfImage
		put32(img, o, kSizeOfHeaders); o += 4;   // SizeOfHeaders
		o += 4; // CheckSum
		put16(img, o, 3); o += 2;  // Subsystem = CUI
		o += 2; // DllCharacteristics
		o += pe32 ? 16 : 32; // stack/heap reserves and commits
		o += 4; // LoaderFlags
		put32(img, o, 16); o += 4; // NumberOfRvaAndSizes
		const std::size_t dataDirOffset = o;
		// Resource directory is data directory index 2.
		put32(img, dataDirOffset + 2 * 8, resourceRva);
		put32(img, dataDirOffset + 2 * 8 + 4, 0x400);

		// Section headers.
		std::size_t sh = kPeOffset + 24 + optSize;
		for (const SectionSpec& s : sections)
		{
			for (std::size_t i = 0; s.name[i] && i < 8; ++i)
				img.at(sh + i) = static_cast<unsigned char>(s.name[i]);
			put32(img, sh + 8, s.virtualSize);
			put32(img, sh + 12, s.va);
			put32(img, sh + 16, s.rawSize);
			put32(img, sh + 20, s.raw);
			put32(img, sh + 36, 0x40000040);
			sh += 40;
		}

		for (const Blob& blob : blobs)
			for (std::size_t i = 0; i < blob.data.size(); ++i)
				img.at(blob.offset + i) = blob.data[i];

		return img;
	}

	// ------------------------------------------------------------- resource builders

	void writeDirHeader(std::vector<unsigned char>& img, std::size_t off,
			std::uint16_t namedEntries, std::uint16_t idEntries)
	{
		put16(img, off + 12, namedEntries);
		put16(img, off + 14, idEntries);
	}

	void writeEntry(std::vector<unsigned char>& img, std::size_t off,
			std::uint32_t name, std::uint32_t offsetToData)
	{
		put32(img, off, name);
		put32(img, off + 4, offsetToData);
	}

	void writeDataEntry(std::vector<unsigned char>& img, std::size_t off,
			std::uint32_t dataRva, std::uint32_t size, std::uint32_t codePage, std::uint32_t reserved)
	{
		put32(img, off, dataRva);
		put32(img, off + 4, size);
		put32(img, off + 8, codePage);
		put32(img, off + 12, reserved);
	}

	std::vector<unsigned char> bytes(const char* s)
	{
		std::vector<unsigned char> out;
		for (; *s; ++s)
			out.push_back(static_cast<unsigned char>(*s));
		return out;
	}

	// ------------------------------------------------------------- parse / navigate

	template <int bits>
	PeHeaderT<bits> parseHeader(const std::vector<unsigned char>& image)
	{
		std::istringstream in(std::string(image.begin(), image.end()));
		MzHeader mz;
		if (mz.read(in) != ERROR_NONE)
			throw std::runtime_error("DOS header parse failed");
		PeHeaderT<bits> header;
		if (header.read(in, mz.getAddressOfPeHeader(), mz) != ERROR_NONE)
			throw std::runtime_error("PE header parse failed");
		return header;
	}

	template <int bits>
	int readResource(const std::vector<unsigned char>& image, ResourceDirectoryT<bits>& directory)
	{
		std::istringstream in(std::string(image.begin(), image.end()));
		PeHeaderT<bits> header = parseHeader<bits>(image);
		return directory.read(in, header);
	}

	const ResourceNode* asNode(const ResourceElement* element)
	{
		return dynamic_cast<const ResourceNode*>(element);
	}

	const ResourceLeaf* asLeaf(const ResourceElement* element)
	{
		return dynamic_cast<const ResourceLeaf*>(element);
	}

	// Follows the leftmost path from the root until it reaches a leaf. The resource
	// trees here have varying directory depth (an aliased subdirectory adds one level),
	// so the walk does not assume a fixed number of intermediate nodes.
	const ResourceLeaf* firstLeaf(const ResourceDirectory& directory)
	{
		const ResourceNode* node = directory.getRoot();
		while (node != nullptr && node->getNumberOfChildren() > 0)
		{
			const ResourceElement* next = node->getChild(0)->getNode();
			if (next->isLeaf())
				return asLeaf(next);
			node = asNode(next);
		}
		return nullptr;
	}

	bool occupiesRva(const ResourceDirectory& directory, std::uint32_t rva)
	{
		for (const auto& range : directory.getOccupiedAddresses())
			if (range.first <= rva && rva <= range.second)
				return true;
		return false;
	}

	std::string leafText(const ResourceLeaf* leaf)
	{
		const auto data = leaf->getData();
		return std::string(data.begin(), data.end());
	}

	// Three sections, deliberately not ordered by virtual address in the section table.
	// .rsrc  RVA 0x2000 file 0x0400 | .more RVA 0x3000 file 0x1800 | .early RVA 0x1000 file 0x0200
	const std::vector<SectionSpec> shuffledSections()
	{
		return {
			{".rsrc",  0x2000, 0x1000, 0x0400, 0x0200},
			{".more",  0x3000, 0x1000, 0x1800, 0x0200},
			{".early", 0x1000, 0x0200, 0x0200, 0x0200}
		};
	}

	// Builds the shared-subdirectory image. Two sibling type entries reference the very
	// same subdirectory RVA; its language leaf's payload lives in the .more section,
	// i.e. a different section than the directory metadata.
	std::vector<unsigned char> buildAliasImage(int bits)
	{
		const std::uint32_t rootRva = 0x2000;
		const std::uint32_t sharedRva = 0x2040;
		const std::uint32_t langRva = 0x2060;
		const std::uint32_t dataEntryRva = 0x2080;
		const std::uint32_t payloadRva = 0x3010; // .more, after and outside the root section

		auto file = [](std::uint32_t rva) { return rva - 0x2000 + 0x400; };

		std::vector<Blob> blobs;

		// Root directory: two sibling type entries (10 and 11) aliasing one subdirectory.
		{
			std::vector<unsigned char> block(0xa0, 0);
			writeDirHeader(block, 0, 0, 2);
			writeEntry(block, 16, 10, kDataIsDirectory | (sharedRva - rootRva));
			writeEntry(block, 24, 11, kDataIsDirectory | (sharedRva - rootRva));
			blobs.push_back({file(rootRva), block});
		}
		// Shared subdirectory: one name entry pointing at the language node.
		{
			std::vector<unsigned char> block(0x20, 0);
			writeDirHeader(block, 0, 0, 1);
			writeEntry(block, 16, 1, kDataIsDirectory | (langRva - rootRva));
			blobs.push_back({file(sharedRva), block});
		}
		// Language node: one language entry pointing at the data entry.
		{
			std::vector<unsigned char> block(0x20, 0);
			writeDirHeader(block, 0, 0, 1);
			writeEntry(block, 16, 1033, dataEntryRva - rootRva);
			blobs.push_back({file(langRva), block});
		}
		// Data entry: payload is an independent RVA in the .more section.
		{
			std::vector<unsigned char> block(16, 0);
			writeDataEntry(block, 0, payloadRva, 4, 1200, 7);
			blobs.push_back({file(dataEntryRva), block});
		}
		// Payload bytes at .more RVA 0x3010 -> file 0x1810.
		blobs.push_back({0x1810, bytes("PAYL")});

		return buildImage(bits, rootRva, 0x4000, shuffledSections(), blobs);
	}
}

// =================================================================== Mapping group

static int mapping_cross_section_alias()
{
	const auto image = buildAliasImage(32);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_NONE);
	TASK_CHECK(directory.loaderError() == LDR_ERROR_NONE);

	const ResourceNode* root = directory.getRoot();
	TASK_CHECK(root->getNumberOfChildren() == 2);

	const ResourceLeaf* leaf = firstLeaf(directory);
	TASK_CHECK(leaf != nullptr);
	TASK_CHECK(leafText(leaf) == "PAYL");
	// Raw leaf fields keep their original image values and coordinates.
	TASK_CHECK(leaf->getOffsetToData() == 0x3010);
	TASK_CHECK(leaf->getSize() == 4);
	TASK_CHECK(leaf->getCodePage() == 1200);
	TASK_CHECK(leaf->getReserved() == 7);
	TASK_CHECK(leaf->getElementRva() == 0x2080);

	// Occupied ranges are RVAs: the payload RVA is present, its file offset is not.
	TASK_CHECK(occupiesRva(directory, 0x3010));
	TASK_CHECK(!occupiesRva(directory, 0x1810));
	return 0;
}

static int mapping_directory_crosses_sections()
{
	// Two RVA-adjacent sections whose file positions are far apart. The root header
	// ends exactly at the boundary, so its entry array lives in the second section.
	const std::vector<SectionSpec> sections = {
		{".a", 0x2000, 0x0200, 0x0400, 0x0200}, // RVA 0x2000-0x2200, file 0x0400-0x0600
		{".b", 0x2200, 0x0200, 0x1000, 0x0200}  // RVA 0x2200-0x2400, file 0x1000-0x1200
	};
	const std::uint32_t rootRva = 0x21f0;
	const std::uint32_t dataEntryRva = 0x2210;
	const std::uint32_t payloadRva = 0x2220;

	std::vector<Blob> blobs;
	{
		// Root header only: its entry array starts at RVA 0x2200 in section .b.
		std::vector<unsigned char> header(16, 0);
		writeDirHeader(header, 0, 0, 1);
		blobs.push_back({0x5f0, header}); // 0x21f0 -> file 0x5f0
	}
	{
		std::vector<unsigned char> entryBlock(0x40, 0);
		writeEntry(entryBlock, 0, 6, dataEntryRva - rootRva);
		writeDataEntry(entryBlock, 0x10, payloadRva, 4, 0, 0);
		blobs.push_back({0x1000, entryBlock}); // RVA 0x2200 -> file 0x1000
	}
	blobs.push_back({0x1020, bytes("CROS")}); // RVA 0x2220 -> file 0x1020

	const auto image = buildImage(32, rootRva, 0x3000, sections, blobs);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_NONE);

	const ResourceNode* root = directory.getRoot();
	TASK_CHECK(root->getNumberOfChildren() == 1);
	const ResourceLeaf* leaf = asLeaf(root->getChild(0)->getNode());
	TASK_CHECK(leaf != nullptr);
	TASK_CHECK(leafText(leaf) == "CROS");
	TASK_CHECK(leaf->getOffsetToData() == payloadRva);
	return 0;
}

static int mapping_name_crosses_sections()
{
	// A UTF-16 entry name straddles the same kind of adjacent-section boundary.
	const std::vector<SectionSpec> sections = {
		{".a", 0x2000, 0x0100, 0x0400, 0x0100}, // RVA 0x2000-0x2100
		{".b", 0x2100, 0x0200, 0x1000, 0x0200}  // RVA 0x2100-0x2300
	};
	const std::uint32_t rootRva = 0x2020;
	const std::uint32_t nameRva = 0x20fc; // length word in .a, characters spill into .b
	const std::uint32_t dataEntryRva = 0x2110;
	const std::uint32_t payloadRva = 0x2120;

	std::vector<Blob> blobs;
	{
		// This block ends exactly at RVA 0x2100: the length word and 'A' are in .a.
		std::vector<unsigned char> block(0xe0, 0);
		writeDirHeader(block, 0, 1, 0);
		writeEntry(block, 16, kNameString | (nameRva - rootRva), dataEntryRva - rootRva);
		// Name length 2, then the first UTF-16 character 'A' still inside section .a.
		put16(block, nameRva - rootRva, 2);
		block.at((nameRva + 2) - rootRva) = 'A';
		blobs.push_back({0x420, block}); // root RVA 0x2020 -> file 0x420
	}
	{
		// Section .b starts at RVA 0x2100: the second character 'B' lives here.
		std::vector<unsigned char> block(0x30, 0);
		block.at(0) = 'B'; // RVA 0x2100 -> file 0x1000
		writeDataEntry(block, 0x10, payloadRva, 4, 0, 0);
		blobs.push_back({0x1000, block}); // RVA 0x2100 -> file 0x1000
	}
	blobs.push_back({0x1020, bytes("NAME")}); // RVA 0x2120 -> file 0x1020

	const auto image = buildImage(32, rootRva, 0x3000, sections, blobs);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_NONE);

	const ResourceNode* root = directory.getRoot();
	TASK_CHECK(root->getNumberOfChildren() == 1);
	TASK_CHECK(root->getChild(0)->getName() == "AB");
	const ResourceLeaf* leaf = asLeaf(root->getChild(0)->getNode());
	TASK_CHECK(leaf != nullptr);
	TASK_CHECK(leafText(leaf) == "NAME");
	return 0;
}

static int mapping_header_and_early_payload()
{
	// One payload sits inside SizeOfHeaders (identity-mapped header bytes), another
	// one in .early whose RVA is below the resource root RVA.
	const std::vector<SectionSpec> sections = {
		{".rsrc",  0x2000, 0x1000, 0x0400, 0x0200},
		{".early", 0x1000, 0x0200, 0x0200, 0x0200}
	};
	const std::uint32_t rootRva = 0x2000;
	const std::uint32_t headerDataEntry = 0x2020;
	const std::uint32_t earlyDataEntry = 0x2040;

	std::vector<Blob> blobs;
	{
		std::vector<unsigned char> block(0x60, 0);
		writeDirHeader(block, 0, 0, 2);
		writeEntry(block, 16, 1, headerDataEntry - rootRva);
		writeEntry(block, 24, 2, earlyDataEntry - rootRva);
		writeDataEntry(block, 0x20, 0x0040, 4, 0, 0); // header region RVA 0x40
		writeDataEntry(block, 0x40, 0x1100, 4, 0, 0); // .early RVA, before root
		blobs.push_back({0x400, block});
	}
	blobs.push_back({0x0040, bytes("HEAD")}); // header area, same RVA and file offset
	blobs.push_back({0x0300, bytes("EARL")}); // RVA 0x1100 -> file 0x300

	const auto image = buildImage(32, rootRva, 0x4000, sections, blobs);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_NONE);

	const ResourceNode* root = directory.getRoot();
	TASK_CHECK(root->getNumberOfChildren() == 2);
	const ResourceLeaf* headerLeaf = asLeaf(root->getChild(0)->getNode());
	const ResourceLeaf* earlyLeaf = asLeaf(root->getChild(1)->getNode());
	TASK_CHECK(headerLeaf != nullptr && earlyLeaf != nullptr);
	TASK_CHECK(leafText(headerLeaf) == "HEAD");
	TASK_CHECK(leafText(earlyLeaf) == "EARL");
	TASK_CHECK(headerLeaf->getOffsetToData() == 0x0040);
	TASK_CHECK(earlyLeaf->getOffsetToData() == 0x1100);
	return 0;
}

static int mapping_hole_is_invalid()
{
	const std::vector<SectionSpec> sections = {
		{".rsrc", 0x2000, 0x1000, 0x0400, 0x0200}
	};
	const std::uint32_t rootRva = 0x2000;
	std::vector<Blob> blobs;
	{
		std::vector<unsigned char> block(0x40, 0);
		writeDirHeader(block, 0, 0, 1);
		writeEntry(block, 16, 1, 0x20);
		writeDataEntry(block, 0x20, 0x5000, 4, 0, 0); // RVA 0x5000 is an unmapped hole
		blobs.push_back({0x400, block});
	}
	const auto image = buildImage(32, rootRva, 0x6000, sections, blobs);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_INVALID_FILE);
	return 0;
}

static int mapping_ambiguous_mapping_is_invalid()
{
	// Two sections claim the same virtual range: translating an RVA is ambiguous.
	const std::vector<SectionSpec> sections = {
		{".a", 0x2000, 0x1000, 0x0400, 0x0200},
		{".b", 0x2000, 0x1000, 0x0800, 0x0200}
	};
	const std::vector<Blob> blobs = {{0x400, std::vector<unsigned char>(16, 0)}};
	const auto image = buildImage(32, 0x2000, 0x4000, sections, blobs);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_INVALID_FILE);
	return 0;
}

static int mapping_zero_fill_is_not_data()
{
	// VirtualSize 0x1000 but only 0x200 raw bytes: the rest is loader zero fill and
	// must not be treated as resource content.
	const std::vector<SectionSpec> sections = {
		{".rsrc", 0x2000, 0x1000, 0x0400, 0x0200}
	};
	const std::uint32_t rootRva = 0x2000;
	std::vector<Blob> blobs;
	{
		std::vector<unsigned char> block(0x40, 0);
		writeDirHeader(block, 0, 0, 1);
		writeEntry(block, 16, 1, 0x20);
		writeDataEntry(block, 0x20, 0x2500, 4, 0, 0); // inside VirtualSize, beyond raw data
		blobs.push_back({0x400, block});
	}
	const auto image = buildImage(32, rootRva, 0x4000, sections, blobs);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_INVALID_FILE);
	return 0;
}

// =================================================================== Aliases group

static int aliases_sibling_paths_remain_distinct()
{
	const auto image = buildAliasImage(32);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_NONE);

	const ResourceNode* root = directory.getRoot();
	TASK_CHECK(root->getNumberOfChildren() == 2);

	const ResourceNode* sharedA = asNode(root->getChild(0)->getNode());
	const ResourceNode* sharedB = asNode(root->getChild(1)->getNode());
	TASK_CHECK(sharedA != nullptr && sharedB != nullptr);
	// Each path owns its own freshly read subtree; aliasing is not pointer sharing.
	TASK_CHECK(sharedA != sharedB);
	TASK_CHECK(sharedA->getNumberOfChildren() == 1);
	TASK_CHECK(sharedB->getNumberOfChildren() == 1);

	const ResourceNode* langA = asNode(sharedA->getChild(0)->getNode());
	const ResourceNode* langB = asNode(sharedB->getChild(0)->getNode());
	TASK_CHECK(langA != langB);

	const ResourceLeaf* leafA = asLeaf(langA->getChild(0)->getNode());
	const ResourceLeaf* leafB = asLeaf(langB->getChild(0)->getNode());
	TASK_CHECK(leafA != leafB);
	// Same payload content must not collapse the two paths into one.
	TASK_CHECK(leafText(leafA) == "PAYL");
	TASK_CHECK(leafText(leafB) == "PAYL");
	TASK_CHECK(leafA->getElementRva() == 0x2080);
	TASK_CHECK(leafB->getElementRva() == 0x2080);
	return 0;
}

static int aliases_identical_leaves_are_not_merged()
{
	const std::vector<SectionSpec> sections = {
		{".rsrc", 0x2000, 0x1000, 0x0400, 0x0200}
	};
	const std::uint32_t rootRva = 0x2000;
	std::vector<Blob> blobs;
	{
		std::vector<unsigned char> block(0x60, 0);
		writeDirHeader(block, 0, 0, 2);
		writeEntry(block, 16, 1, 0x20);
		writeEntry(block, 24, 2, 0x30);
		writeDataEntry(block, 0x20, 0x2100, 4, 0, 0);
		writeDataEntry(block, 0x30, 0x2100, 4, 0, 0); // same payload RVA and content
		blobs.push_back({0x400, block});
	}
	blobs.push_back({0x500, bytes("SAME")}); // RVA 0x2100 -> file 0x500

	const auto image = buildImage(32, rootRva, 0x4000, sections, blobs);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_NONE);

	const ResourceNode* root = directory.getRoot();
	TASK_CHECK(root->getNumberOfChildren() == 2);
	const ResourceLeaf* leafA = asLeaf(root->getChild(0)->getNode());
	const ResourceLeaf* leafB = asLeaf(root->getChild(1)->getNode());
	TASK_CHECK(leafA != leafB);
	TASK_CHECK(leafText(leafA) == "SAME");
	TASK_CHECK(leafText(leafB) == "SAME");
	return 0;
}

static int aliases_destroy_one_path_keeps_the_other()
{
	const auto image = buildAliasImage(32);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_NONE);

	ResourceNode* root = directory.getRoot();
	TASK_CHECK(root->getNumberOfChildren() == 2);
	root->removeChild(0); // destroys only the first independently owned subtree
	TASK_CHECK(root->getNumberOfChildren() == 1);

	const ResourceNode* shared = asNode(root->getChild(0)->getNode());
	TASK_CHECK(shared != nullptr);
	const ResourceNode* language = asNode(shared->getChild(0)->getNode());
	const ResourceLeaf* leaf = asLeaf(language->getChild(0)->getNode());
	TASK_CHECK(leafText(leaf) == "PAYL");
	return 0;
}

static int aliases_ancestor_cycle_is_invalid()
{
	const std::vector<SectionSpec> sections = {
		{".rsrc", 0x2000, 0x1000, 0x0400, 0x0200}
	};
	const std::uint32_t rootRva = 0x2000;
	std::vector<Blob> blobs;
	{
		std::vector<unsigned char> block(0x20, 0);
		writeDirHeader(block, 0, 0, 1);
		// Directory entry pointing straight back at the root: a real ancestor cycle.
		writeEntry(block, 16, 1, kDataIsDirectory | 0);
		blobs.push_back({0x400, block});
	}
	const auto image = buildImage(32, rootRva, 0x4000, sections, blobs);
	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_INVALID_FILE);
	return 0;
}

static int aliases_pe32plus_uses_same_rules()
{
	const auto image = buildAliasImage(64);
	ResourceDirectoryT<64> directory;
	TASK_CHECK(readResource(image, directory) == ERROR_NONE);

	const ResourceNode* root = directory.getRoot();
	TASK_CHECK(root->getNumberOfChildren() == 2);
	const ResourceLeaf* leafA = firstLeaf(directory);
	TASK_CHECK(leafText(leafA) == "PAYL");
	TASK_CHECK(leafA->getOffsetToData() == 0x3010);

	const ResourceNode* sharedB = asNode(root->getChild(1)->getNode());
	const ResourceLeaf* leafB = asLeaf(asNode(sharedB->getChild(0)->getNode())->getChild(0)->getNode());
	TASK_CHECK(leafText(leafB) == "PAYL");
	TASK_CHECK(occupiesRva(directory, 0x3010));
	return 0;
}

// ==================================================================== Reread group

static std::vector<unsigned char> buildSimpleImage(const char* payload, std::uint32_t payloadRva)
{
	const std::vector<SectionSpec> sections = {
		{".rsrc", 0x2000, 0x1000, 0x0400, 0x0200}
	};
	const std::uint32_t rootRva = 0x2000;
	std::vector<Blob> blobs;
	{
		std::vector<unsigned char> block(0x40, 0);
		writeDirHeader(block, 0, 0, 1);
		writeEntry(block, 16, 1, 0x20);
		writeDataEntry(block, 0x20, payloadRva, static_cast<std::uint32_t>(std::string(payload).size()), 0, 0);
		blobs.push_back({0x400, block});
	}
	blobs.push_back({0x500, bytes(payload)}); // RVA 0x2100 -> file 0x500
	return buildImage(32, rootRva, 0x4000, sections, blobs);
}

static int reread_second_image_replaces_first()
{
	ResourceDirectoryT<32> directory;

	const auto first = buildSimpleImage("ONE", 0x2100);
	TASK_CHECK(readResource(first, directory) == ERROR_NONE);
	TASK_CHECK(directory.getRoot()->getNumberOfChildren() == 1);
	const std::size_t firstOccupied = directory.getOccupiedAddresses().size();
	TASK_CHECK(firstOccupied > 0);
	TASK_CHECK(leafText(firstLeaf(directory)) == "ONE");

	// A structurally different second image must fully replace the first tree.
	const auto second = buildAliasImage(32);
	TASK_CHECK(readResource(second, directory) == ERROR_NONE);
	TASK_CHECK(directory.getRoot()->getNumberOfChildren() == 2);
	TASK_CHECK(leafText(firstLeaf(directory)) == "PAYL");
	TASK_CHECK(directory.getOccupiedAddresses().size() != firstOccupied);
	TASK_CHECK(occupiesRva(directory, 0x3010));
	TASK_CHECK(!occupiesRva(directory, 0x2100)); // the previous image's payload RVA is gone
	TASK_CHECK(directory.loaderError() == LDR_ERROR_NONE);
	return 0;
}

static int reread_clears_previous_loader_error()
{
	const std::vector<SectionSpec> sections = {
		{".rsrc", 0x2000, 0x1000, 0x0400, 0x0200}
	};
	// The root claims 256 entries while SizeOfImage cannot hold them: the reader
	// records the loader error but still returns ERROR_NONE for this header.
	std::vector<Blob> badBlobs;
	{
		std::vector<unsigned char> block(16, 0);
		writeDirHeader(block, 0, 0, 256);
		badBlobs.push_back({0x400, block});
	}
	const auto badImage = buildImage(32, 0x2000, 0x2100, sections, badBlobs);

	ResourceDirectoryT<32> directory;
	TASK_CHECK(readResource(badImage, directory) == ERROR_NONE);
	TASK_CHECK(directory.loaderError() == LDR_ERROR_RSRC_OVER_END_OF_IMAGE);

	// Reading a healthy image on the same object resets the loader error.
	const auto goodImage = buildSimpleImage("OK", 0x2100);
	TASK_CHECK(readResource(goodImage, directory) == ERROR_NONE);
	TASK_CHECK(directory.loaderError() == LDR_ERROR_NONE);
	TASK_CHECK(leafText(firstLeaf(directory)) == "OK");
	return 0;
}

static int reread_two_good_images_keep_latest_only()
{
	ResourceDirectoryT<32> directory;

	const auto imageA = buildSimpleImage("AAAA", 0x2100);
	TASK_CHECK(readResource(imageA, directory) == ERROR_NONE);
	const auto occupiedA = directory.getOccupiedAddresses();
	TASK_CHECK(!occupiedA.empty());

	const auto imageB = buildSimpleImage("BB", 0x2100);
	TASK_CHECK(readResource(imageB, directory) == ERROR_NONE);
	const auto occupiedB = directory.getOccupiedAddresses();

	// No accumulation: the second, smaller image must not retain the first one's ranges.
	TASK_CHECK(occupiedB.size() <= occupiedA.size());
	TASK_CHECK(leafText(firstLeaf(directory)) == "BB");
	TASK_CHECK(firstLeaf(directory)->getSize() == 2);
	TASK_CHECK(directory.getRoot()->getNumberOfChildren() == 1);
	return 0;
}

// =================================================================== registration

const struct task_case task_cases[] = {
	{"Mapping", "cross_section_alias", mapping_cross_section_alias},
	{"Mapping", "directory_crosses_sections", mapping_directory_crosses_sections},
	{"Mapping", "name_crosses_sections", mapping_name_crosses_sections},
	{"Mapping", "header_and_early_payload", mapping_header_and_early_payload},
	{"Mapping", "hole_is_invalid", mapping_hole_is_invalid},
	{"Mapping", "ambiguous_mapping_is_invalid", mapping_ambiguous_mapping_is_invalid},
	{"Mapping", "zero_fill_is_not_data", mapping_zero_fill_is_not_data},

	{"Aliases", "sibling_paths_remain_distinct", aliases_sibling_paths_remain_distinct},
	{"Aliases", "identical_leaves_are_not_merged", aliases_identical_leaves_are_not_merged},
	{"Aliases", "destroy_one_path_keeps_other", aliases_destroy_one_path_keeps_the_other},
	{"Aliases", "ancestor_cycle_is_invalid", aliases_ancestor_cycle_is_invalid},
	{"Aliases", "pe32plus_same_rules", aliases_pe32plus_uses_same_rules},

	{"Reread", "second_image_replaces_first", reread_second_image_replaces_first},
	{"Reread", "clears_previous_loader_error", reread_clears_previous_loader_error},
	{"Reread", "two_good_images_keep_latest_only", reread_two_good_images_keep_latest_only}
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
