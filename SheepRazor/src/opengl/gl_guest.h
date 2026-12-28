/*
 *  gl_guest.h - The guest's memory as the OpenGL state machine reads and writes it
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GL_GUEST_H
#define GL_GUEST_H

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "gl_enums.h"

#include <string.h>

namespace gl {

// The copies a display list keeps of the guest memory its calls read. While
// the list runs, the addresses from BLOB_BASE up to BLOB_BASE + blob_size
// are its copies: blob_data holds them. Outside a list blob_data is NULL,
// and no address is one of them.
const uint32 BLOB_BASE = 0xf0000000;
extern uint8 *blob_data;
extern uint32 blob_size;

inline bool in_blob(uint32 addr, uint32 size)
{
	return blob_data && addr >= BLOB_BASE && addr - BLOB_BASE < blob_size && size <= blob_size - (addr - BLOB_BASE);
}

// Whether the guest's range is in its RAM
inline bool in_ram(uint32 addr, uint32 size)
{
	return addr >= RAMBase && addr - RAMBase < RAMSize && size <= RAMSize - (addr - RAMBase);
}

// Whether the guest's pointer is to its RAM, or to a copy in a running list
bool not_readable();		// Notes it, and returns false
inline bool readable(uint32 addr, uint32 size)
{
	return in_ram(addr, size) || in_blob(addr, size) || not_readable();
}

// Whether 'size' bytes from 'offset' past addr are readable(), where offset
// and size may be as large as a guest's pixel storage makes them: an end at
// 2^32 or beyond is not in the guest's memory (it would wrap)
inline bool readable_at(uint32 addr, uint64 offset, uint64 size)
{
	const uint64 beyond = (uint64)1 << 32;
	if (offset >= beyond || size >= beyond || addr + offset + size > beyond)
		return not_readable();
	return readable((uint32)(addr + offset), (uint32)size);
}

// The host address of guest memory the caller has checked with readable()
inline uint8 *host_addr(uint32 addr)
{
	if (in_blob(addr, 0))
		return blob_data + (addr - BLOB_BASE);
	return Mac2HostAddr(addr);
}

inline uint32 be16(const uint8 *p) { return (uint32)p[0] << 8 | p[1]; }
inline uint32 be32(const uint8 *p) { return (uint32)p[0] << 24 | (uint32)p[1] << 16 | (uint32)p[2] << 8 | p[3]; }

inline float bef(const uint8 *p)
{
	const uint32 u = be32(p);
	float f;
	memcpy(&f, &u, 4);
	return f;
}

inline double bed(const uint8 *p)
{
	const uint64 u = (uint64)be32(p) << 32 | be32(p + 4);
	double d;
	memcpy(&d, &u, 8);
	return d;
}

// The bytes of an index in glDrawElements, 0 for a type that is not one of
// its three; and index i of them
inline int index_size(uint32 type)
{
	return type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
}

inline uint32 read_index(const uint8 *p, int size, int i)
{
	return size == 1 ? p[i] : size == 2 ? be16(p + 2 * i) : be32(p + 4 * i);
}

// One value of a type, as OpenGL turns it into a float: integers as they
// are, or for colours and normals scaled so that the type's greatest value
// is 1: a signed c of b bits is (2c + 1) / (2^b - 1), whose least is -1
// (table 2.6).
inline float read_value(const uint8 *p, uint32 type, bool normalize)
{
	switch (type) {
	case GL_BYTE: { const int v = (int8)p[0]; return normalize ? (2 * v + 1) / 255.0f : v; }
	case GL_UNSIGNED_BYTE: return normalize ? p[0] / 255.0f : p[0];
	case GL_SHORT: { const int v = (int16)be16(p); return normalize ? (2 * v + 1) / 65535.0f : v; }
	case GL_UNSIGNED_SHORT: return normalize ? be16(p) / 65535.0f : be16(p);
	case GL_INT: { const int32 v = (int32)be32(p); return normalize ? (float)((2.0 * v + 1) / 4294967295.0) : v; }
	case GL_UNSIGNED_INT: return normalize ? (float)(be32(p) / 4294967295.0) : be32(p);
	case GL_FLOAT: return bef(p);
	case GL_DOUBLE: return (float)bed(p);
	}
	return 0;
}

inline void write_float(uint32 addr, float x)
{
	uint32 bits;
	memcpy(&bits, &x, 4);
	WriteMacInt32(addr, bits);
}

inline void write_double(uint32 addr, double x)
{
	uint64 bits;
	memcpy(&bits, &x, 8);
	WriteMacInt32(addr, (uint32)(bits >> 32));
	WriteMacInt32(addr + 4, (uint32)bits);
}

}

#endif
