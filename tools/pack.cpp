// FoxPlayPack <folder> <out.bin>: packs every file under <folder> into one LZMS-compressed blob that the setup
// program embeds. Build tool only (not shipped).
//
// Format: "FPPK" u32 version=1 u32 count, then per file: u16 name_len, name (UTF-8, '\' separated, relative),
// u64 size, u64 offset (into the uncompressed data); then u64 raw_size, u64 packed_size, packed bytes.
#include <windows.h>
#include <compressapi.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static void Put(std::vector<uint8_t> &o, const void *p, size_t n)
{
	o.insert(o.end(), (const uint8_t *)p, (const uint8_t *)p + n);
}

int wmain(int argc, wchar_t **argv)
{
	if(argc != 3)
	{
		fprintf(stderr, "usage: FoxPlayPack <folder> <out.bin>\n");
		return 2;
	}
	fs::path root = argv[1];
	struct Entry { std::string name; uint64_t size, off; };
	std::vector<Entry> entries;
	std::vector<uint8_t> raw;
	for(auto &e : fs::recursive_directory_iterator(root))
	{
		if(!e.is_regular_file())
			continue;
		std::ifstream f(e.path(), std::ios::binary);
		std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
		std::u8string rel = fs::relative(e.path(), root).make_preferred().u8string();
		entries.push_back({ std::string(rel.begin(), rel.end()), data.size(), raw.size() });
		raw.insert(raw.end(), data.begin(), data.end());
	}
	COMPRESSOR_HANDLE c = nullptr;
	if(!CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &c))
	{
		fprintf(stderr, "CreateCompressor failed (%lu)\n", GetLastError());
		return 1;
	}
	SIZE_T need = 0;
	Compress(c, raw.data(), raw.size(), nullptr, 0, &need);
	std::vector<uint8_t> packed(need);
	SIZE_T got = 0;
	if(!Compress(c, raw.data(), raw.size(), packed.data(), packed.size(), &got))
	{
		fprintf(stderr, "Compress failed (%lu)\n", GetLastError());
		return 1;
	}
	CloseCompressor(c);
	packed.resize(got);

	std::vector<uint8_t> out;
	uint32_t ver = 1, count = (uint32_t)entries.size();
	Put(out, "FPPK", 4);
	Put(out, &ver, 4);
	Put(out, &count, 4);
	for(auto &e : entries)
	{
		uint16_t n = (uint16_t)e.name.size();
		Put(out, &n, 2);
		Put(out, e.name.data(), n);
		Put(out, &e.size, 8);
		Put(out, &e.off, 8);
	}
	uint64_t rs = raw.size(), ps = packed.size();
	Put(out, &rs, 8);
	Put(out, &ps, 8);
	Put(out, packed.data(), packed.size());
	std::ofstream f(argv[2], std::ios::binary | std::ios::trunc);
	f.write((const char *)out.data(), (std::streamsize)out.size());
	printf("packed %u files: %llu -> %llu bytes\n", count, (unsigned long long)rs, (unsigned long long)ps);
	return f ? 0 : 1;
}
