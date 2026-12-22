# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Numbers per module, and the tables and graph that show them."""

from collections import namedtuple

from . import graph as graphs
from . import source

Row = namedtuple("Row", "module layer files lines fan_in fan_out instability "
                        "upward cycles host_api include_cpp externs_used "
                        "externs_owned local_decls")


def _count(items, key):
    out = {}
    for item in items:
        for k in key(item):
            out[k] = out.get(k, 0) + 1
    return out


def module_rows(tree, found, reaches, decls):
    """One Row per module that has files, in the layer map's order.
    `found` is the list of violations; each file-level one is charged to
    the module of the file that includes."""
    fans = graphs.fan_counts(tree.module_graph())
    module = tree.module
    files = _count(tree.files, lambda f: [module[f]] if f in module else [])
    lines = {}
    for f in tree.files:
        if f in module:
            lines[module[f]] = lines.get(module[f], 0) + source.count_lines(tree.text[f])

    def by_source(kind):
        return _count((v for v in found if v.kind == kind),
                      lambda v: [module[v.key.split(" -> ")[0]]])
    upward, host_api, include_cpp = (by_source(k) for k in
                                     ("upward", "host-api", "include-cpp"))
    cycles = _count((v for v in found if v.kind == "file-cycle"),
                    lambda v: {module[f] for f in v.key.split()})
    used = _count(reaches, lambda r: [r.user])
    owned = _count(reaches, lambda r: r.owner.split("|"))
    local = _count(decls, lambda d: [d.user])
    rows = []
    for m in tree.layout.modules:
        if m.name not in files:
            continue
        n = m.name
        rows.append(Row(n, m.layer, files[n], lines[n], *fans[n],
                        upward.get(n, 0), cycles.get(n, 0), host_api.get(n, 0),
                        include_cpp.get(n, 0), used.get(n, 0), owned.get(n, 0),
                        local.get(n, 0)))
    return rows


def table(header, rows):
    """A Markdown table; numbers are right-aligned."""
    def cell(v):
        return "%.2f" % v if isinstance(v, float) else str(v)
    body = [[cell(v) for v in row] for row in rows]
    numeric = [all(_is_number(r[i]) for r in body) for i in range(len(header))]
    out = ["| " + " | ".join(header) + " |",
           "|" + "|".join("--:" if n else "---" for n in numeric) + "|"]
    out += ["| " + " | ".join(r) + " |" for r in body]
    return "\n".join(out)


def _is_number(text):
    try:
        float(text)
        return True
    except ValueError:
        return False


def module_table(rows):
    header = ("module", "layer", "files", "lines", "fan-in", "fan-out",
              "instability", "upward", "file cycles", "host API", "incl. cpp",
              "globals used", "globals owned", "local decls")
    return table(header, rows)


def module_arrows(tree):
    """The module graph as text: one line per module, its targets with the
    number of includes; `^` marks a target in a higher layer."""
    graph = tree.module_graph()
    by_name = tree.layout.by_name
    out = []
    for m in tree.layout.modules:
        targets = graph.get(m.name)
        if not targets:
            continue
        parts = []
        for t in sorted(targets, key=lambda t: (-by_name[t].layer, t)):
            mark = "^" if by_name[t].layer > m.layer else ""
            parts.append("%s%s(%d)" % (mark, t, targets[t]))
        out.append("%d %-12s -> %s" % (m.layer, m.name, " ".join(parts)))
    return "\n".join(out)


def dot(tree):
    """The module graph for Graphviz; upward arrows are red."""
    graph = tree.module_graph()
    by_name = tree.layout.by_name
    out = ["digraph modules {", "  rankdir=BT;", "  node [shape=box];"]
    for number, name in enumerate(tree.layout.layers, 1):
        members = [m.name for m in tree.layout.modules
                   if m.layer == number and (graph[m.name] or
                                             any(m.name in t for t in graph.values()))]
        if members:
            out.append('  { rank=same; /* %d %s */ %s }' % (
                number, name, " ".join('"%s";' % m for m in members)))
    for a in sorted(graph):
        for b in sorted(graph[a]):
            red = ' color=red' if by_name[b].layer > by_name[a].layer else ''
            out.append('  "%s" -> "%s" [label=%d%s];' % (a, b, graph[a][b], red))
    out.append("}")
    return "\n".join(out)
