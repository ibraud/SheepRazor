# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""The files a classic Mac OS program is made of, for the tools that make
guest programs: a PEF container (the code fragment in the data fork), the
'cfrg' resource that names it, a resource fork, and the MacBinary II file
that carries both forks and the Finder's type and creator.

Each function returns bytes and reads nothing: no clock, no files. The
caller gives macbinary() its time stamp, from mac_time().

    import os, sys
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "common"))
    import macfile
"""

import calendar
import struct
import time
from collections import namedtuple

MAC_EPOCH = 2082844800      # seconds from 1904 to 1970


def pad(b, n):
    """b, with zeros up to a multiple of n bytes"""
    return b + bytes(-len(b) % n)


# ------------------------------------------------------------ PEF container

SECTION_CODE, SECTION_DATA, SECTION_LOADER = 0, 1, 4
SHARE_PROCESS, SHARE_GLOBAL = 1, 4      # a copy per connection; one for all
SYMBOL_DATA, SYMBOL_TVECT = 1, 2
WEAK_LIBRARY, WEAK_SYMBOL = 0x40, 0x80


def hash_word(name):
    """PEFComputeHashWord from the PEF documentation"""
    h = 0
    for c in name:
        h = ((h << 1) - (h >> 16)) ^ c
        h = (h + 0x80000000) % 0x100000000 - 0x80000000     # keep it a signed 32-bit value
    return (len(name) << 16) | ((h ^ (h >> 16)) & 0xffff)


def hash_index(word, power):
    return (word ^ (word >> power)) & ((1 << power) - 1)


def reloc_runs(op, n):
    """Relocation words of one kind for n items in a row, 512 to a word"""
    out = b""
    while n:
        run = min(n, 512)
        out += struct.pack(">H", op | (run - 1))
        n -= run
    return out


def tvect_relocs(n):
    """Relocation words for n TVECTs in a row: code address, data address"""
    return reloc_runs(0x4600, n)


def data_relocs(n):
    """Relocation words for n words in a row that are data addresses"""
    return reloc_runs(0x4200, n)


def skip_relocs(size):
    """The relocation word that passes over size bytes that need none"""
    assert 1 <= size <= 4096
    return struct.pack(">H", 0x8000 | (size - 1))


def import_relocs(n):
    """The relocation word for the next n imports, in order, a word each"""
    assert 1 <= n <= 512
    return struct.pack(">H", 0x4a00 | (n - 1))


# A library to import from, where its versions or weakness matter: current
# and old_imp are the versions the loader checks the library's against
Library = namedtuple("Library", "name symbols weak current old_imp", defaults=(False, 0, 0))


def import_tables(imports, names_first=False):
    """The loader's imported-library and imported-symbol tables and the
    strings they name. imports: [(library, [symbol, ...])] or, for a library
    that may be missing, [(library, [symbol, ...], True)], or Library
    records; every symbol is a TVECT. names_first: the strings are every
    library's name and then the symbols, instead of each library's name
    with its symbols after it. Returns (libraries, symbols, strings, symbol
    count)."""
    imports = [Library(*entry) for entry in imports]
    strings, libs, syms = b"", b"", b""
    lib_names = []
    if names_first:
        for lib in imports:
            lib_names.append(len(strings))
            strings += lib.name + b"\0"
    first = 0
    for i, lib in enumerate(imports):
        if not names_first:
            lib_names.append(len(strings))
            strings += lib.name + b"\0"
        libs += struct.pack(">5I2BH", lib_names[i], lib.old_imp, lib.current, len(lib.symbols), first,
                            WEAK_LIBRARY if lib.weak else 0, 0, 0)
        for n in lib.symbols:
            symbol_class = SYMBOL_TVECT | (WEAK_SYMBOL if lib.weak else 0)
            syms += struct.pack(">I", (symbol_class << 24) | len(strings))
            strings += n + b"\0"
        first += len(lib.symbols)
    return libs, syms, strings, first


def export_tables(exports, strings):
    """The loader's export hash table, keys and symbols. exports: [(name,
    data offset of a TVECT)] or, for another class of symbol, [(name, data
    offset, class)]; their names go after strings. Returns (hash power,
    table + keys + symbols, strings, export count)."""
    power = max(1, (len(exports) // 2).bit_length() - 1) if exports else 0
    keyed = sorted(exports, key=lambda e: hash_index(hash_word(e[0]), power))
    keys, esyms = b"", b""
    for name, value, *symbol_class in keyed:
        keys += struct.pack(">I", hash_word(name))
        esyms += struct.pack(">IIh", ((symbol_class[0] if symbol_class else SYMBOL_TVECT) << 24) | len(strings),
                             value, SECTION_DATA)
        strings += name
    slots = [hash_index(hash_word(e[0]), power) for e in keyed]
    table = b""
    for s in range(1 << power):
        count = slots.count(s)
        table += struct.pack(">I", (count << 18) | (slots.index(s) if count else 0))
    return power, table + keys + esyms, strings, len(keyed)


def loader_section(relocs, imports, exports, main=-1, init=-1, term=-1, names_first=False):
    """The loader section. relocs: relocation words for the data section,
    from its start. main, init and term: data offsets of TVECTs, or -1.
    names_first: see import_tables()."""
    libs, syms, strings, symbol_count = import_tables(imports, names_first)
    power, export_part, strings, export_count = export_tables(exports, strings)
    reloc_hdr = struct.pack(">2H2I", SECTION_DATA, 0, len(relocs) // 2, 0)
    reloc_off = 56 + len(libs) + len(syms) + len(reloc_hdr)
    strings_off = reloc_off + len(pad(relocs, 4))
    hash_off = strings_off + len(pad(strings, 4))

    def where(at):
        return (SECTION_DATA, at) if at >= 0 else (-1, 0)
    header = struct.pack(">iIiIiI8I", *where(main), *where(init), *where(term),
                         len(imports), symbol_count, 1, reloc_off, strings_off, hash_off, power, export_count)
    return header + libs + syms + reloc_hdr + pad(relocs, 4) + pad(strings, 4) + export_part


def container(code, data, data_total, relocs, imports, exports, main=-1, init=-1, term=-1,
              current_version=0, old_def_version=0, names_first=False, file_aligned=False):
    """A PEF container for PowerPC: code (section 0), data (section 1) and
    the loader section. data_total: the data section's size in memory; it is
    zero past the end of data. relocs, imports, exports, main, init, term
    and names_first are loader_section()'s; imports come in the order of
    the data section's import words. current_version, old_def_version: a
    library's versions, which the loader checks an importer's against.
    file_aligned: each section starts on 16 bytes counted from the start of
    the container, instead of from the end of the section headers."""
    loader = loader_section(relocs, imports, exports, main, init, term, names_first)
    sections = [
        # kind, sharing, total, unpacked, contents
        (SECTION_CODE, SHARE_GLOBAL, len(code), len(code), code),
        (SECTION_DATA, SHARE_PROCESS, data_total, len(data), data),
        (SECTION_LOADER, SHARE_GLOBAL, 0, 0, loader),
    ]
    offset = 40 + 28 * len(sections)
    heads, body = b"", b""
    for kind, share, total, unpacked, content in sections:
        body += bytes(-(len(body) + (offset if file_aligned else 0)) % 16)
        heads += struct.pack(">iIIIII4B", -1, 0, total, unpacked, len(content),
                             offset + len(body), kind, share, 4, 0)
        body += content
    return struct.pack(">4s4s4s5I2HI", b"Joy!", b"peff", b"pwpc", 1,
                       0, old_def_version, 0, current_version, len(sections), 2, 0) + heads + body


# ----------------------------------------------------------- resource fork

CFRG_LIBRARY, CFRG_APPLICATION = 0, 1


def cfrg(name, usage, current_version=0, old_def_version=0):
    """A 'cfrg' resource for one PowerPC fragment that is the whole data
    fork. The versions are a library's (see container())."""
    # architecture, reserved, update level, current and oldest compatible
    # versions, two usage words, usage, where (1: the data fork), offset and
    # length (0: the whole fork), two where words, extension count, member
    # size, name
    head = struct.pack(">4sHBBIIIHBBIIIHH", b"pwpc", 0, 0, 0, current_version, old_def_version,
                       0, 0, usage, 1, 0, 0, 0, 0, 0)
    size = len(pad(head + bytes(2) + bytes([len(name)]) + name, 4))
    member = pad(head + struct.pack(">H", size) + bytes([len(name)]) + name, 4)
    return struct.pack(">8I", 0, 0, 1, 0, 0, 0, 0, 1) + member


def size_resource(flags, preferred, minimum):
    """A 'SIZE' resource (its id is -1): flags, and the two partition sizes in bytes"""
    return struct.pack(">HII", flags, preferred, minimum)


def resource_fork(resources):
    """resources: [(type, id, bytes)], at most one of each type."""
    data = b""
    type_list = struct.pack(">H", len(resources) - 1)
    ref_list = b""
    for i, (rtype, rid, body) in enumerate(resources):
        type_list += struct.pack(">4sHH", rtype, 0, 2 + 8 * len(resources) + 12 * i)
        ref_list += struct.pack(">hHI", rid, 0xffff, len(data)) + bytes(4)
        data += struct.pack(">I", len(body)) + body
    map_len = 28 + len(type_list) + len(ref_list)
    head = struct.pack(">4I", 256, 256 + len(data), len(data), map_len)
    rmap = head + bytes(8) + struct.pack(">2H", 28, map_len) + type_list + ref_list
    return head + bytes(240) + data + rmap


# --------------------------------------------------------------- MacBinary

def crc16(b):
    """CRC-16/XMODEM, as MacBinary II's header uses it"""
    crc = 0
    for byte in b:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021 if crc & 0x8000 else crc << 1) & 0xffff
    return crc


def mac_time(t):
    """t (seconds since 1970, as from time.time()) as the Mac counts it: local
    time in seconds since 1904. A Mac's clock and its files' dates are local;
    time.time() + MAC_EPOCH would put a host west of Greenwich in the future."""
    return calendar.timegm(time.localtime(t)) + MAC_EPOCH


def macbinary(name, ftype, creator, data, rsrc, stamp):
    """A MacBinary II file. name: bytes in Mac Roman, at most 63. stamp: the
    creation and modification time in local seconds since 1904 (mac_time())."""
    h = bytearray(128)
    h[1] = len(name); h[2:2 + len(name)] = name
    h[65:69] = ftype; h[69:73] = creator
    struct.pack_into(">II", h, 83, len(data), len(rsrc))
    struct.pack_into(">II", h, 91, stamp & 0xffffffff, stamp & 0xffffffff)
    h[122] = 129; h[123] = 129
    struct.pack_into(">H", h, 124, crc16(bytes(h[:124])))
    return bytes(h) + pad(data, 128) + pad(rsrc, 128)
