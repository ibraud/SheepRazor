/*
 *  test_patches.cpp - PatchROM() on made-up ROM images, against recorded results
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor. GNU GPL, version 2
 *  or later.
 *
 *  No ROM file is needed. For each kind of ROM that rom_patches.cpp knows
 *  (and each processor version it has data for) the test makes an image of
 *  zeros that holds only what PatchROM() looks for: the nanokernel's name,
 *  the byte strings it searches, and the few words it checks beside them.
 *  The image is found by trying: PatchROM() runs on the image so far; when
 *  it fails, the byte string it searched last (seen through memcmp, see
 *  stubs/watch_memcmp.h) is put into the range it searched, and it runs
 *  again on a fresh copy. The words that are checked without a search are
 *  listed by hand in fixups().
 *
 *  The patched image's digest, and the number of bytes the patches changed,
 *  are compared with digests.txt. "record" rewrites that file: do it only
 *  when a patch was meant to change, and say why in the commit.
 *
 *  The NewWorld ROMs of Mac OS 9.1 and later (the pseudo-kernel's patch
 *  list) are not run here; PkDetect() says no.
 */

#include "sysdeps.h"
#include "rom_patches.h"
#include "main.h"
#include "prefs.h"
#include "cpu_emulation.h"
#include "emul_op.h"
#include "xlowmem.h"
#include "sony.h"
#include "disk.h"
#include "cdrom.h"
#include "audio_defs.h"
#include "macos_util.h"
#include "thunks.h"
#include "pseudo_kernel.h"

#include <map>
#include <string>
#include <vector>

/*
 *  What rom_patches.cpp takes from the rest of the emulator
 */

static std::vector<uint8> rom_area(ROM_AREA_SIZE);
static uint8 other_memory[0x10000];		// everything outside the ROM area

uint32 RAMBase = 0x10000000, RAMSize = 0x08000000;
uint8 *RAMBaseHost = NULL;
uint32 ROMBase = 0x40800000;
uint8 *ROMBaseHost = &rom_area[0];
uint32 KernelDataAddr = 0x68ffe000, BootGlobsAddr = 0x17ff0000, PVR = 0x000c0000;
int64 CPUClockSpeed = 100000000, BusClockSpeed = 25000000;

uint8 *test_guest_byte(uint32 addr)
{
	if (addr - ROMBase < ROM_AREA_SIZE)
		return &rom_area[addr - ROMBase];
	return &other_memory[addr & 0xffff];
}

const uint8 SonyDiskIcon[258] = { 1 }, SonyDriveIcon[258] = { 2 }, DiskIcon[258] = { 3 }, CDROMIcon[258] = { 4 };
uint32 SonyDiskIconAddr, SonyDriveIconAddr, DiskIconAddr, CDROMIconAddr;

static bool pref_idlewait = true;
bool PrefsFindBool(const char *name) { return strcmp(name, "idlewait") == 0 ? pref_idlewait : false; }

bool PkDetect(void) { return false; }
bool PkActive(void) { return false; }
bool PkPatchROM(void) { return false; }
uint32 PkNanoKernelVersion(void) { return 0; }

uint32 NativeTVECT(int selector) { return 0x5f000000 + selector * 8; }
uint32 NativeFunction(int selector) { return 0x5f100000 + selector * 8; }
uint32 SheepMem::page_size;
uintptr SheepMem::zero_page, SheepMem::base, SheepMem::data = 0x8000, SheepMem::proc;
void Execute68kTrap(uint16, M68kRegisters *) { }

/*
 *  The searches PatchROM() makes, as memcmp shows them
 */

struct Search {
	uint32 first, last;				// ROM offsets tried
	std::vector<uint8> bytes;
	bool found;
};
static std::vector<Search> searches;
static const void *search_data;

int test_watch_memcmp(const void *a, const void *b, size_t n)
{
	const int r = (memcmp)(a, b, n);
	const uint8 *p = (const uint8 *)a;
	if (p < &rom_area[0] || p >= &rom_area[0] + ROM_AREA_SIZE)
		return r;
	const uint32 ofs = p - &rom_area[0];
	if (searches.empty() || search_data != b || searches.back().bytes.size() != n || ofs != searches.back().last + 1) {
		Search s;
		s.first = ofs;
		s.bytes.assign((const uint8 *)b, (const uint8 *)b + n);
		s.found = false;
		searches.push_back(s);
		search_data = b;
	}
	searches.back().last = ofs;
	if (r == 0)
		searches.back().found = true;
	return r;
}

/*
 *  The image: zeros, the byte strings planted so far, and the fixups
 */

struct Plant {
	uint32 at;
	std::vector<uint8> bytes;
};
static std::vector<Plant> plants;

static void put32(uint32 ofs, uint32 v)
{
	rom_area[ofs] = v >> 24; rom_area[ofs + 1] = v >> 16; rom_area[ofs + 2] = v >> 8; rom_area[ofs + 3] = v;
}

// Where a byte string was planted (0: not yet)
static uint32 planted(const char *hex)
{
	std::vector<uint8> b;
	for (const char *p = hex; p[0] && p[1]; p += 2) {
		unsigned v;
		sscanf(p, "%2x", &v);
		b.push_back(v);
	}
	for (size_t i = 0; i < plants.size(); i++)
		if (plants[i].bytes.size() >= b.size() && (memcmp)(&plants[i].bytes[0], &b[0], b.size()) == 0)
			return plants[i].at;
	return 0;
}

static uint32 branch_to(uint32 from, uint32 to)
{
	return 0x48000000 | ((to - from) & 0x03fffffc);
}

// The words PatchROM() checks without searching for them, beside the byte
// strings it did search. Each is put in once its byte string has a place
static void fixups(int rom_type)
{
	uint32 at, to;

	// patch_nanokernel_boot: cmpwi r12,1 after the PVR read, and a branch
	// that leads to the code searched next
	if ((at = planted("7d9f42a6")) != 0) {
		put32(at + 6 * 4, 0x2c0c0001);
		put32(at + 7 * 4, 0x3a000200);		// the offset of the processor's data
		put32(at + 8 * 4, 0x41820040);
	}
	// A branch from the caller to the routine found
	if ((at = planted("3ed6ffff4181ffdcb2c80002")) != 0 && (to = planted("7c0004ac839d0000938105e8")) != 0)
		put32(at + 16, branch_to(at + 16, to));
	if ((at = planted("8513000856bf503e63ff0c00")) != 0 && (to = planted("7d9243a67d5a03a67d7b03a6")) != 0)
		put32(at + 16, branch_to(at + 16, to));

	// patch_68k_emul: the DR emulator's bclr, followed by the code looked
	// for; in the older ROMs by an absolute branch to it
	put32(0x370100, 0x4ca80020);
	if (rom_type != ROMTYPE_NEWWORLD)
		put32(0x370104, 0x48000002 | 0x37a000);

	// patch_nanokernel
	if ((at = planted("7d0000a6610820007d000124")) != 0) {
		put32(at + 4 * 4, 0x556b04e2);
		if ((to = planted("93a601ec93c601f493e601fc40")) != 0)
			put32(to + 12, 0x40000000 | ((at - (to + 12)) & 0xfffc));	// a conditional branch to it
	}
	if ((at = planted("8186008c806600948086009c40")) != 0 && (to = planted("556804a54c820020810600e4")) != 0)
		put32(at + 12, 0x40000000 | ((to - (at + 12)) & 0xfffc));
	if ((at = planted("80c10018802100044c000064")) != 0)
		put32(at - 16, 0x7d5a03a6);			// mtsrr0 r10, before the rfi
	if ((at = planted("5523a33e4b")) != 0 && (to = planted("7e04484081e106b05488103a4090")) != 0)
		put32(at - 8, branch_to(at - 8, to));
	if ((at = planted("560706742c07006040")) != 0 && (to = planted("7e04484081e106b05488103a4090")) != 0)
		put32(at - 4, branch_to(at - 4, to));
	if ((at = planted("7e0f406e81c106a47e007120")) != 0)
		put32(at - 12, 0x81e106b0);

	// patch_68k: the jump tables' relocation ends at a word that is neither
	// a table entry nor zero
	if ((at = planted("41fa000e21c820104e75")) != 0) {
		put32(at + 16, 0xff001234);
		put32(at + 20, 0xff005678);
		put32(at + 24, 0x12345678);
	}

	// patch_68k: the Shutdown Manager's routine comes after a bsr.l in some
	// ROMs and after a beq in others
	if ((at = planted("40e7007c070048e73f002c002e01")) != 0) {
		if (rom_type == ROMTYPE_GOSSAMER || rom_type == ROMTYPE_NEWWORLD) {
			rom_area[at - 8] = 0x61; rom_area[at - 7] = 0xff;
		} else if (rom_type != ROMTYPE_ZANZIBAR) {
			rom_area[at - 4] = 0x67; rom_area[at - 3] = 0x00;
		}
	}
}

static const char *const rom_names[] = { "Boot TNT", "Boot Alchemy", "Boot Zanzibar", "Boot Gazelle", "Boot Gossamer", "NewWorld" };

// The parts of a ROM that PatchROM() reads through tables: the resource
// list (with the resources it asks for, each with room of its own) and the
// trap tables. They lie where no search looks
enum {
	RESOURCE_LIST = 0x200000,		// then one entry every 0x20 bytes
	RESOURCE_DATA = 0x210000,		// then one resource every 0x8000 bytes
	TRAP_TABLE = 0x2a0000,			// 0x500 entries
	TRAP_CODE = 0x2b0000			// then one routine every 0x40 bytes
};

static void make_tables(int rom_type)
{
	static const struct { uint32 type; int id; } resources[] = {
		{ FOURCC('n','l','i','b'), -16401 }, { FOURCC('n','l','i','b'), -16408 }, { FOURCC('n','l','i','b'), 10 },
		{ FOURCC('D','R','V','R'), 4 }, { FOURCC('D','R','V','R'), 4 }, { FOURCC('S','E','R','D'), 0 },
		{ FOURCC('s','l','0','5'), 2 }, { FOURCC('n','s','r','d'), 1 },
		{ FOURCC('t','h','n','g'), 100 }, { FOURCC('t','h','n','g'), 101 },
		{ FOURCC('s','i','f','t'), 300 }, { FOURCC('n','i','f','t'), 301 }
	};
	const int n = sizeof(resources) / sizeof(resources[0]);
	const uint32 header_size = 0x10;
	put32(0x1a, RESOURCE_LIST);
	rom_area[RESOURCE_LIST + 5] = header_size;
	put32(RESOURCE_LIST, RESOURCE_LIST + 0x20 - header_size);
	for (int i = 0; i < n; i++) {
		const uint32 entry = RESOURCE_LIST + 0x20 * (i + 1), data = RESOURCE_DATA + 0x8000 * i;
		put32(entry, i + 1 < n ? entry + 0x20 - header_size : 0);
		put32(entry + 4, data);
		put32(entry + 8, resources[i].type);
		rom_area[entry + 12] = (uint16)resources[i].id >> 8;
		rom_area[entry + 13] = (uint8)resources[i].id;
		if (resources[i].type == FOURCC('t','h','n','g')) {
			// A sound output component, which the patches take over with its
			// code resources; and one of another kind, left alone
			put32(data, resources[i].id == 100 ? FOURCC('s','d','e','v') : FOURCC('s','d','e','c'));
			put32(data + 4, FOURCC('s','i','n','g'));
			put32(data + componentResType, FOURCC('s','i','f','t'));
			rom_area[data + componentResID] = 300 >> 8;
			rom_area[data + componentResID + 1] = 300 & 0xff;
			put32(data + componentPFCount, 1);
			put32(data + componentPFResType, FOURCC('n','i','f','t'));
			rom_area[data + componentPFResID] = 301 >> 8;
			rom_area[data + componentPFResID + 1] = 301 & 0xff;
		}
	}

	put32(0x22, TRAP_TABLE);
	for (int i = 0; i < 0x500; i++)
		put32(TRAP_TABLE + 4 * i, TRAP_CODE + 0x40 * i);
	// SynchIdleTime ($ABF7) in its two forms
	const uint32 idle = TRAP_CODE + 0x40 * 0x3f7 + 4;
	rom_area[idle] = rom_type == ROMTYPE_NEWWORLD ? 0x20 : 0x70;
	rom_area[idle + 1] = rom_type == ROMTYPE_NEWWORLD ? 0x78 : 0xfe;
}

static void make_image(int rom_type)
{
	std::fill(rom_area.begin(), rom_area.end(), 0);
	memcpy(&rom_area[0x30d064], rom_names[rom_type], strlen(rom_names[rom_type]));
	make_tables(rom_type);
	for (size_t i = 0; i < plants.size(); i++)
		memcpy(&rom_area[plants[i].at], &plants[i].bytes[0], plants[i].bytes.size());
	fixups(rom_type);
}

// A place for a byte string in the range a search covered, clear of the
// others by GAP bytes; 0 when there is none
static uint32 find_place(const Search &s, uint32 gap)
{
	for (uint32 at = (s.first + 3) & ~3u; at <= s.last; at += 4) {
		bool free_here = true;
		for (size_t i = 0; i < plants.size() && free_here; i++)
			if (at < plants[i].at + plants[i].bytes.size() + gap && plants[i].at < at + s.bytes.size() + gap)
				free_here = false;
		if (free_here)
			return at;
	}
	return 0;
}

// Make the image PatchROM() accepts and patch it. False when the trying
// cannot go on; WHY says where
static bool patch_made_up_rom(int rom_type, std::string &why)
{
	// The strings found for the last image serve again for the same kind of ROM
	static int last_rom_type = -1;
	if (rom_type != last_rom_type)
		plants.clear();
	last_rom_type = rom_type;
	for (int tries = 0; tries < 400; tries++) {
		make_image(rom_type);
		searches.clear();
		search_data = NULL;
		if (PatchROM())
			return true;
		char text[200];
		if (searches.empty() || searches.back().found) {
			snprintf(text, sizeof(text), "PatchROM() failed on a check that is not a search, after %zu searches (the last one found at 0x%x..)",
				searches.size(), searches.empty() ? 0 : searches.back().first);
			why = text;
			return false;
		}
		const Search &s = searches.back();
		uint32 at = find_place(s, 0x30);
		if (at == 0) at = find_place(s, 0x10);
		if (at == 0) at = find_place(s, 0);
		if (at == 0) {
			snprintf(text, sizeof(text), "no room for a string of %zu bytes (%02x %02x ..) in 0x%x..0x%x", s.bytes.size(), s.bytes[0], s.bytes[1], s.first, s.last);
			why = text;
			return false;
		}
		Plant p;
		p.at = at;
		p.bytes = s.bytes;
		plants.push_back(p);
	}
	why = "still failing after 400 tries";
	return false;
}

static uint64 digest(const std::vector<uint8> &b)
{
	uint64 h = 0xcbf29ce484222325ull;		// FNV-1a
	for (size_t i = 0; i < b.size(); i++)
		h = (h ^ b[i]) * 0x100000001b3ull;
	return h;
}

int main(int argc, char **argv)
{
	const bool record = argc > 2 && strcmp(argv[1], "record") == 0;
	const char *path = argc > 2 ? argv[2] : argc > 1 ? argv[1] : "digests.txt";

	// Every kind of ROM with the 7400's version; NewWorld (the patch list
	// with the most cases) with every version that has data, with one that
	// has none, and with idlewait off
	struct Case { int rom_type; uint32 pvr; bool idlewait; };
	std::vector<Case> cases;
	for (int t = ROMTYPE_TNT; t <= ROMTYPE_NEWWORLD; t++) {
		const Case c = { t, 0x000c0209, true };
		cases.push_back(c);
	}
	static const uint32 versions[] = { 1, 3, 4, 6, 7, 8, 0x7000, 9, 10, 0x800c, 0x8000, 0x8001, 0x8002, 13, 96, 0x39, 5 };
	for (size_t i = 0; i < sizeof(versions) / sizeof(versions[0]); i++) {
		const Case c = { ROMTYPE_NEWWORLD, versions[i] << 16 | 0x0100, true };
		cases.push_back(c);
	}
	const Case no_idle = { ROMTYPE_NEWWORLD, 0x000c0209, false };
	cases.push_back(no_idle);
	const Case tnt_750 = { ROMTYPE_TNT, 0x00080200, true };
	cases.push_back(tnt_750);

	std::vector<std::string> lines;
	int failures = 0;
	for (size_t i = 0; i < cases.size(); i++) {
		PVR = cases[i].pvr;
		pref_idlewait = cases[i].idlewait;
		std::string why;
		char line[200];
		if (!patch_made_up_rom(cases[i].rom_type, why)) {
			fprintf(stderr, "FAIL %s, PVR %08x: %s\n", rom_names[cases[i].rom_type], PVR, why.c_str());
			failures++;
			continue;
		}
		const std::vector<uint8> patched = rom_area;
		make_image(cases[i].rom_type);
		size_t changed = 0;
		for (size_t j = 0; j < patched.size(); j++)
			changed += patched[j] != rom_area[j];
		snprintf(line, sizeof(line), "%-13s PVR %08x idlewait %d: %zu strings planted, %zu bytes changed, digest %016llx",
			rom_names[cases[i].rom_type], PVR, (int)pref_idlewait, plants.size(), changed, (unsigned long long)digest(patched));
		lines.push_back(line);
	}

	if (record) {
		if (failures)
			return 1;
		FILE *f = fopen(path, "w");
		if (!f) { perror(path); return 1; }
		for (size_t i = 0; i < lines.size(); i++)
			fprintf(f, "%s\n", lines[i].c_str());
		fclose(f);
		printf("rom patches: recorded %zu images in %s\n", lines.size(), path);
		return 0;
	}

	FILE *f = fopen(path, "r");
	if (!f) { perror(path); return 1; }
	std::vector<std::string> want;
	char buf[300];
	while (fgets(buf, sizeof(buf), f)) {
		buf[strcspn(buf, "\n")] = 0;
		want.push_back(buf);
	}
	fclose(f);
	for (size_t i = 0; i < lines.size() || i < want.size(); i++) {
		const std::string a = i < lines.size() ? lines[i] : "(none)", b = i < want.size() ? want[i] : "(none)";
		if (a != b) {
			fprintf(stderr, "FAIL image %zu:\n  now      %s\n  recorded %s\n", i + 1, a.c_str(), b.c_str());
			failures++;
		}
	}
	printf("rom patches: %zu images, %d failed\n", lines.size(), failures);
	return failures ? 1 : 0;
}
