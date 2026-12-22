# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""The layer map: which file belongs to which module, and each module's layer.

The map is a JSON file (tools/deps/layers.json for the real tree):

  roots        folders to walk, relative to the tree's root; symbolic links
               are followed, and a file reached twice counts once
  extensions   the file name endings that are source files
  skip         globs of files left out (vendored, generated, other ports)
  hosts        for each host, the folders its build gives with -I, in order
  layers       the layers' names, bottom first; layer numbers start at 1
  modules      a list, first match wins: name, layer, files (globs), and
               optionally hosts (the hosts a leaf back end is built on)
  header_check optional; for each host, how to compile a header alone
               (see headers.py)
  host_api     optional: headers (globs of system header names that belong
               to one host or host library) and from_layer (the lowest layer
               that may include them)

Globs are matched against the path relative to the tree's root. `*` and `?`
do not cross a `/`; `**` does.
"""

import json
import re
from collections import namedtuple

Module = namedtuple("Module", "name layer patterns hosts")


class LayoutError(Exception):
    pass


def glob_to_regex(glob):
    out = []
    i = 0
    while i < len(glob):
        if glob.startswith("**/", i):
            out.append("(?:.*/)?")
            i += 3
        elif glob.startswith("**", i):
            out.append(".*")
            i += 2
        elif glob[i] == "*":
            out.append("[^/]*")
            i += 1
        elif glob[i] == "?":
            out.append("[^/]")
            i += 1
        else:
            out.append(re.escape(glob[i]))
            i += 1
    return re.compile("".join(out) + r"\Z")


class Layout:
    def __init__(self, data):
        try:
            self.roots = list(data["roots"])
            self.extensions = tuple(data["extensions"])
            self.skip = [glob_to_regex(g) for g in data.get("skip", [])]
            self.hosts = {h: list(p) for h, p in data["hosts"].items()}
            self.layers = list(data["layers"])
            self.header_check = dict(data.get("header_check", {}))
            self.host_api = dict(data.get("host_api", {}))
            if self.host_api:
                self.host_api["from_layer"] = int(self.host_api["from_layer"])
                self.host_api["headers"] = list(self.host_api["headers"])
            self.modules = [
                Module(m["name"], int(m["layer"]),
                       [glob_to_regex(g) for g in m["files"]],
                       tuple(m.get("hosts", ())))
                for m in data["modules"]]
        except (KeyError, TypeError, ValueError) as e:
            raise LayoutError("layer map: bad or missing entry: %r" % (e,))
        self._check()
        self.by_name = {m.name: m for m in self.modules}

    def _check(self):
        seen = set()
        for m in self.modules:
            if m.name in seen:
                raise LayoutError("layer map: module %s is given twice" % m.name)
            seen.add(m.name)
            if not 1 <= m.layer <= len(self.layers):
                raise LayoutError("layer map: module %s has layer %d of %d"
                                  % (m.name, m.layer, len(self.layers)))
            for h in m.hosts:
                if h not in self.hosts:
                    raise LayoutError("layer map: module %s names host %s"
                                      % (m.name, h))

    @classmethod
    def load(cls, path):
        with open(path, encoding="utf-8") as f:
            try:
                return cls(json.load(f))
            except json.JSONDecodeError as e:
                raise LayoutError("%s: %s" % (path, e))

    def is_source(self, path):
        return path.endswith(self.extensions)

    def is_skipped(self, path):
        return any(r.match(path) for r in self.skip)

    def module_of(self, path):
        """The first module whose globs match, or None."""
        for m in self.modules:
            if any(r.match(path) for r in m.patterns):
                return m
        return None

    def layer_name(self, number):
        return self.layers[number - 1]
