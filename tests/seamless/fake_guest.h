/*
 *  fake_guest.h - Guest memory built by hand, for the seamless unit tests
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Low memory (0 to 0x3000) and whatever pages a test writes; everything
 *  else is not mapped, as in the emulator outside low memory and RAM.
 */

#ifndef FAKE_GUEST_H
#define FAKE_GUEST_H

#include "../../SheepRazor/src/seamless/seamless_guest.h"

#include <map>
#include <string>
#include <vector>

struct FakeGuest : public seamless::GuestMemory {
	enum { PAGE = 4096 };
	std::map<uint32, std::vector<uint8> > pages;
	mutable unsigned reads;				// Calls of Read(), to bound the work on a tree that loops
	uint32 next;						// alloc()'s next address

	FakeGuest() : reads(0), next(0x10000000) { for (uint32 a = 0; a < 0x3000; a += PAGE) page(a); }

	std::vector<uint8> &page(uint32 addr)
	{
		std::vector<uint8> &p = pages[addr / PAGE];
		if (p.empty())
			p.assign(PAGE, 0);
		return p;
	}
	virtual bool Read(uint32 addr, uint8 *dst, uint32 len) const
	{
		reads++;
		for (uint32 i = 0; i < len; i++)
			if (pages.find((addr + i) / PAGE) == pages.end() || addr + i < addr)
				return false;
		for (uint32 i = 0; i < len; i++)
			dst[i] = pages.find((addr + i) / PAGE)->second[(addr + i) % PAGE];
		return true;
	}

	void w8(uint32 a, uint8 v) { page(a)[a % PAGE] = v; }
	void w16(uint32 a, uint16 v) { w8(a, v >> 8); w8(a + 1, (uint8)v); }
	void w32(uint32 a, uint32 v) { w16(a, v >> 16); w16(a + 2, (uint16)v); }
	void bytes(uint32 a, const std::vector<uint8> &v) { for (size_t i = 0; i < v.size(); i++) w8(a + (uint32)i, v[i]); }

	// Room for n bytes, zeroed, on an even address
	uint32 alloc(uint32 n)
	{
		const uint32 a = next;
		next += (n + 15) & ~15u;
		for (uint32 i = 0; i < n; i++)
			w8(a + i, 0);
		return a;
	}
	// A handle to a copy of these bytes
	uint32 handle(const std::vector<uint8> &v)
	{
		const uint32 p = alloc((uint32)v.size() + 2), h = alloc(4);
		bytes(p, v);
		w32(h, p);
		return h;
	}

	// A rectangular region
	static std::vector<uint8> rect_region(int top, int left, int bottom, int right)
	{
		const int v[5] = { 10, top, left, bottom, right };
		std::vector<uint8> r;
		for (int i = 0; i < 5; i++) { r.push_back((uint8)(v[i] >> 8)); r.push_back((uint8)v[i]); }
		return r;
	}

	// A layer record: returns its address. Children and siblings are linked
	// with link().
	uint32 layer(uint32 parent, bool visible = true)
	{
		const uint32 rec = alloc(0x9c);
		w16(rec + 0x4a, 0xdead);
		w8(rec + 0x6e, visible);
		w32(rec + 0x82, parent);
		return rec;
	}
	// A window record with a structure region, a content region 'title_bar'
	// rows below its top, and a title
	uint32 window(const std::vector<uint8> &struc, int title_bar, const std::string &title, bool visible = true, bool hilited = false)
	{
		const uint32 rec = alloc(0x9c);
		w8(rec + 0x6e, visible);
		w8(rec + 0x6f, hilited);
		w32(rec + 0x72, handle(struc));
		if (struc.size() >= 10) {
			const int top = (int16)((struc[2] << 8) | struc[3]), left = (int16)((struc[4] << 8) | struc[5]);
			const int bottom = (int16)((struc[6] << 8) | struc[7]), right = (int16)((struc[8] << 8) | struc[9]);
			w32(rec + 0x76, handle(rect_region(top + title_bar, left, bottom, right)));
		}
		std::vector<uint8> t(1, (uint8)title.size());
		t.insert(t.end(), title.begin(), title.end());
		w32(rec + 0x86, handle(t));
		return rec;
	}
	// Make 'kids' the children of 'parent', front to back
	void link(uint32 parent, const std::vector<uint32> &kids)
	{
		w32(parent + 0x94, kids.empty() ? 0 : kids[0]);
		for (size_t i = 0; i < kids.size(); i++)
			w32(kids[i] + 0x90, i + 1 < kids.size() ? kids[i + 1] : 0);
	}
};

#endif
