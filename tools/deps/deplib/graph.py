# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Graph work on plain dictionaries: {node: iterable of nodes}."""


def strong_components(graph):
    """Tarjan's strongly connected components, without recursion.
    Returns the components of more than one node, each sorted, the list
    sorted too. A node that points at itself is not a cycle here."""
    index = {}
    low = {}
    on_stack = set()
    stack = []
    found = []
    counter = 0
    for start in sorted(graph):
        if start in index:
            continue
        work = [(start, iter(sorted(graph.get(start, ()))))]
        index[start] = low[start] = counter
        counter += 1
        stack.append(start)
        on_stack.add(start)
        while work:
            node, successors = work[-1]
            advanced = False
            for nxt in successors:
                if nxt not in index:
                    index[nxt] = low[nxt] = counter
                    counter += 1
                    stack.append(nxt)
                    on_stack.add(nxt)
                    work.append((nxt, iter(sorted(graph.get(nxt, ())))))
                    advanced = True
                    break
                if nxt in on_stack:
                    low[node] = min(low[node], index[nxt])
            if advanced:
                continue
            work.pop()
            if work:
                parent = work[-1][0]
                low[parent] = min(low[parent], low[node])
            if low[node] == index[node]:
                component = []
                while True:
                    member = stack.pop()
                    on_stack.discard(member)
                    component.append(member)
                    if member == node:
                        break
                if len(component) > 1:
                    found.append(sorted(component))
    return sorted(found)


def shortest_cycle(graph, members):
    """One shortest cycle through the first of `members`, staying inside
    them: a list of nodes, the first repeated at the end."""
    inside = set(members)
    start = members[0]
    previous = {}
    queue = [start]
    while queue:
        nxt_queue = []
        for node in queue:
            for nxt in sorted(graph.get(node, ())):
                if nxt == start:
                    path = [start]
                    while node != start:
                        path.append(node)
                        node = previous[node]
                    path.append(start)
                    return path[::-1]
                if nxt in inside and nxt not in previous:
                    previous[nxt] = node
                    nxt_queue.append(nxt)
        queue = nxt_queue
    return []


def reachable(graph, start):
    """Every node that can be reached from `start`, itself left out."""
    seen = set()
    todo = list(graph.get(start, ()))
    while todo:
        node = todo.pop()
        if node not in seen:
            seen.add(node)
            todo.extend(graph.get(node, ()))
    seen.discard(start)
    return seen


def fan_counts(module_graph):
    """For each module: (fan-in, fan-out, instability). Fan-in is the
    number of other modules that include from it, fan-out the number it
    includes from, instability out / (in + out), 0 for a module alone."""
    fan_in = {m: 0 for m in module_graph}
    for m, targets in module_graph.items():
        for t in targets:
            if t != m:
                fan_in[t] = fan_in.get(t, 0) + 1
    out = {}
    for m, targets in module_graph.items():
        fan_out = len([t for t in targets if t != m])
        total = fan_in[m] + fan_out
        out[m] = (fan_in[m], fan_out, fan_out / total if total else 0.0)
    return out
