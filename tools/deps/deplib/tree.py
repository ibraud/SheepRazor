# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Walk a source tree and build its include graph.

A file is known by the path it was first reached at, relative to the
tree's root. Two paths to one file (a symbolic link) are one file.
"""

import os
from collections import namedtuple

from . import source

# One resolved include between two files of the tree.
#   hosts        the hosts whose include paths resolve it this way
#   conditions   the #if conditions around the line ('' when there are none)
Edge = namedtuple("Edge", "src dst line conditions hosts")

# An include that names no file of the tree.
#   kind   'system'   not found on any include path
#          'outside'  found, but skipped by the layer map or outside the roots
Loose = namedtuple("Loose", "src name line kind")


class Tree:
    """The files of a tree, their text, modules and includes."""

    def __init__(self, root, layout):
        self.root = os.path.abspath(root)
        self.layout = layout
        self.files = []             # paths, sorted
        self.text = {}              # path -> text
        self.module = {}            # path -> module name
        self.unmapped = []          # files no module's globs match
        self.edges = []             # Edge
        self.loose = []             # Loose
        self._by_real = {}          # real path -> path
        self._walk()
        self._resolve_all()

    # -- files ---------------------------------------------------------

    def _walk(self):
        for top in self.layout.roots:
            start = os.path.join(self.root, top)
            for folder, subfolders, names in os.walk(start, followlinks=True):
                subfolders.sort()
                for name in sorted(names):
                    full = os.path.join(folder, name)
                    path = os.path.relpath(full, self.root).replace(os.sep, "/")
                    if self.layout.is_source(path) and os.path.isfile(full):
                        self._add(path, full)
        self.files.sort()

    def _add(self, path, full):
        if self.layout.is_skipped(path):
            return
        real = os.path.realpath(full)
        if real in self._by_real:
            return
        self._by_real[real] = path
        with open(full, encoding="utf-8", errors="replace") as f:
            self.text[path] = f.read()
        self.files.append(path)
        module = self.layout.module_of(path)
        if module is None:
            self.unmapped.append(path)
        else:
            self.module[path] = module.name

    # -- includes ------------------------------------------------------

    def _find(self, folder, name):
        """The file `name` in `folder`, as ('tree', path), ('outside', None)
        or None when there is no such file."""
        full = os.path.join(self.root, folder, name)
        if not os.path.isfile(full):
            return None
        path = self._by_real.get(os.path.realpath(full))
        return ("tree", path) if path else ("outside", None)

    def _resolve(self, src, include, search):
        """Look as the compiler does: the including file's folder first for
        a quoted name, then the -I folders in order."""
        folders = ([os.path.dirname(src)] if include.quoted else []) + search
        for folder in folders:
            hit = self._find(folder, include.name)
            if hit:
                return hit
        return None

    def _resolve_all(self):
        hosts = self._hosts_of_files()
        for src in self.files:
            for include in source.scan_includes(self.text[src]):
                targets = {}        # dst -> hosts
                kinds = set()
                for host in hosts[src]:
                    hit = self._resolve(src, include, self.layout.hosts[host])
                    if hit and hit[0] == "tree":
                        targets.setdefault(hit[1], []).append(host)
                    else:
                        kinds.add(hit[0] if hit else "system")
                conditions = " && ".join(include.conditions)
                for dst, found_on in sorted(targets.items()):
                    self.edges.append(Edge(src, dst, include.line, conditions,
                                           tuple(found_on)))
                if not targets:
                    kind = "outside" if "outside" in kinds else "system"
                    self.loose.append(Loose(src, include.name, include.line, kind))

    def _hosts_of_files(self):
        """A leaf back end's files are resolved only with the include paths
        of the hosts it is built on; every other file with every host's."""
        every = sorted(self.layout.hosts)
        out = {}
        for path in self.files:
            module = self.layout.by_name.get(self.module.get(path))
            out[path] = list(module.hosts) if module and module.hosts else every
        return out

    # -- views ---------------------------------------------------------

    def file_graph(self, unconditional_only=False):
        """{file: set of files it includes}."""
        graph = {f: set() for f in self.files}
        for e in self.edges:
            if e.src != e.dst and not (unconditional_only and e.conditions):
                graph[e.src].add(e.dst)
        return graph

    def module_graph(self, unconditional_only=False):
        """{module: {module it includes from: number of includes}}."""
        graph = {m.name: {} for m in self.layout.modules}
        for e in self.edges:
            if unconditional_only and e.conditions:
                continue
            a, b = self.module.get(e.src), self.module.get(e.dst)
            if a and b and a != b:
                graph[a][b] = graph[a].get(b, 0) + 1
        return graph

    def layer(self, path):
        module = self.layout.by_name.get(self.module.get(path))
        return module.layer if module else None
