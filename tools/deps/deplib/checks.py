# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""The rules, and the list of violations that are known and allowed.

Kinds of violation, with the key each is known by:
  unmapped        FILE           a source file no module of the layer map takes
  upward          FILE -> FILE   a file includes a file of a higher layer
  include-cpp     FILE -> FILE   a file includes an implementation file
  file-cycle      FILE FILE ...  files that include each other in a ring
  module-cycle    MODULE ...     modules that include from each other in a ring
  header-alone    FILE           a header that compiles only after sysdeps.h
  header-broken   FILE           a header that does not compile after it either
  extern          NAME OWNER -> USER   a global of one module used in another
  local-decl      NAME FILE -> OWNER   a function of another module that an
                                       implementation file declares for itself
  host-api        FILE -> <NAME>       a file below the host layer includes a
                                       host's own header (SDL, Win32, Mach ...)

An allow file is text. `reason: ...` gives the reason for the entries
after it, up to the next one; every entry needs one. An entry is a kind
and a key, as printed. A cycle entry allows any cycle made only of the
members it names, so a cycle may shrink but not grow.
"""

from collections import namedtuple

from . import graph as graphs
from . import layout as layouts

Violation = namedtuple("Violation", "kind key detail")

KINDS = ("unmapped", "upward", "include-cpp", "file-cycle", "module-cycle",
         "header-alone", "header-broken", "host-api", "extern", "local-decl")
_CYCLES = ("file-cycle", "module-cycle")
_IMPLEMENTATION = (".c", ".cpp", ".cc", ".m", ".mm")


class AllowError(Exception):
    pass


# -- finding ------------------------------------------------------------

def find_unmapped(tree):
    return [Violation("unmapped", f, "add it to a module in the layer map")
            for f in tree.unmapped]


def find_upward(tree, unconditional_only=False):
    out = {}
    for e in tree.edges:
        if unconditional_only and e.conditions:
            continue
        a, b = tree.layer(e.src), tree.layer(e.dst)
        if a is not None and b is not None and a < b:
            key = "%s -> %s" % (e.src, e.dst)
            detail = "%s (layer %d) includes %s (layer %d) at line %d" % (
                tree.module[e.src], a, tree.module[e.dst], b, e.line)
            out.setdefault(key, Violation("upward", key, detail))
    return sorted(out.values())


def find_include_cpp(tree):
    out = {}
    for e in tree.edges:
        if e.dst.endswith(_IMPLEMENTATION):
            key = "%s -> %s" % (e.src, e.dst)
            out.setdefault(key, Violation("include-cpp", key, "line %d" % e.line))
    return sorted(out.values())


def find_cycles(tree, unconditional_only=False):
    out = []
    for kind, graph in (("file-cycle", tree.file_graph(unconditional_only)),
                        ("module-cycle", tree.module_graph(unconditional_only))):
        for members in graphs.strong_components(graph):
            ring = graphs.shortest_cycle(graph, members)
            pairs = ["%s<->%s" % (a, b) for a in members for b in members
                     if a < b and b in graph[a] and a in graph[b]]
            out.append(Violation(kind, " ".join(members),
                                 "%d members; shortest ring: %s; pairs that "
                                 "include each other: %s"
                                 % (len(members), " -> ".join(ring),
                                    " ".join(pairs) or "none")))
    return out


def find_externs(reaches):
    return [Violation("extern", "%s %s -> %s" % (r.name, r.owner, r.user),
                      "defined in %s; %s in %s" % (
                          r.definition,
                          "declared extern" if r.via == "local" else "used",
                          ", ".join(r.users[:3]) + (" ..." if len(r.users) > 3 else "")))
            for r in reaches]


def find_local_decls(decls):
    return [Violation("local-decl", "%s %s -> %s" % (d.name, d.file, d.owner),
                      "defined in %s%s" % (
                          d.definition,
                          "; a higher layer: an upward call" if d.upward else ""))
            for d in decls]


def find_host_api(tree):
    """System headers of a host, included from a layer below the layer map's
    `host_api.from_layer`."""
    settings = tree.layout.host_api
    if not settings:
        return []
    patterns = [layouts.glob_to_regex(g) for g in settings["headers"]]
    out = {}
    for loose in tree.loose:
        layer = tree.layer(loose.src)
        if (loose.kind == "system" and layer is not None
                and layer < settings["from_layer"]
                and any(r.match(loose.name) for r in patterns)):
            key = "%s -> <%s>" % (loose.src, loose.name)
            out.setdefault(key, Violation(
                "host-api", key, "%s (layer %d), line %d"
                % (tree.module[loose.src], layer, loose.line)))
    return sorted(out.values())


def find_headers(results):
    """`results` is headers.check's {path: (state, message)}."""
    kinds = {"alone": "header-alone", "broken": "header-broken"}
    return sorted(Violation(kinds[state], path, message)
                  for path, (state, message) in results.items() if state in kinds)


# -- allowing -----------------------------------------------------------

class Allowed:
    """The entries of one or more allow files."""

    def __init__(self):
        self.entries = {}       # (kind, key) -> reason
        self._used = set()

    def read(self, path):
        reason = None
        with open(path, encoding="utf-8") as f:
            for number, line in enumerate(f, 1):
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                if line.startswith("reason:"):
                    reason = line[len("reason:"):].strip()
                    continue
                kind, _, key = line.partition(" ")
                key = " ".join(key.split())
                if kind not in KINDS or not key:
                    raise AllowError("%s:%d: not a kind and a key: %s"
                                     % (path, number, line))
                if not reason:
                    raise AllowError("%s:%d: an entry before any `reason:` line"
                                     % (path, number))
                self.entries[(kind, key)] = reason
        return self

    def allows(self, violation):
        if violation.kind in _CYCLES:
            members = set(violation.key.split())
            for (kind, key) in self.entries:
                if kind == violation.kind and members <= set(key.split()):
                    self._used.add((kind, key))
                    return True
            return False
        entry = (violation.kind, violation.key)
        if entry in self.entries:
            self._used.add(entry)
            return True
        return False

    def unused(self, kinds):
        """Entries of the kinds that were checked which allowed nothing."""
        return sorted(e for e in self.entries
                      if e not in self._used and e[0] in kinds)


def split(violations, allowed):
    """(new, known): the violations no entry allows, and the rest."""
    new, known = [], []
    for v in violations:
        (known if allowed.allows(v) else new).append(v)
    return new, known


def write_allow_file(path, reason, violations, header=""):
    with open(path, "w", encoding="utf-8") as f:
        if header:
            f.write(header.rstrip("\n") + "\n\n")
        f.write("reason: %s\n" % reason)
        for v in sorted(violations):
            f.write("%s %s\n" % (v.kind, v.key))
