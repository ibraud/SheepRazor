# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Is each header self-contained? Compile it alone, syntax only.

The layer map's `header_check` entry gives, for the host that runs the
check: the compiler, its flags (those of the host's own build), `first`
(the header every source file of this tree includes first, sysdeps.h) and
`skip` (globs of headers that cannot be compiled alone by design or that
need generated files). A header of a leaf back end is checked only on the
hosts that back end is built on.

A header is 'ok' when it compiles alone, 'alone' when it compiles only
after `first`, and 'broken' when it does not compile even then.
"""

import os
import subprocess
from concurrent.futures import ThreadPoolExecutor

from . import layout as layouts

_HEADERS = (".h", ".hpp")
_OBJC = ("#import", "@interface", "@class", "@protocol")


def candidates(tree, host, settings):
    skip = [layouts.glob_to_regex(g) for g in settings.get("skip", [])]
    out = []
    for path in tree.files:
        module = tree.layout.by_name.get(tree.module.get(path))
        if not path.endswith(_HEADERS) or module is None:
            continue
        if module.hosts and host not in module.hosts:
            continue
        if any(r.match(path) for r in skip):
            continue
        out.append(path)
    return out


def command(tree, host, settings, path, with_first):
    """The compiler command for one header, as a list."""
    objc = any(mark in tree.text[path] for mark in _OBJC)
    args = [settings.get("compiler", "c++"), "-fsyntax-only", "-w",
            "-x", "objective-c++" if objc else "c++"]
    args += settings.get("flags", [])
    for folder in tree.layout.hosts[host]:
        args.append("-I" + os.path.join(tree.root, folder))
    if with_first and settings.get("first"):
        args += ["-include", settings["first"]]
    args.append(os.path.join(tree.root, path))
    return args


def _first_error(text):
    for line in text.splitlines():
        if "error:" in line:
            return line.split("error:", 1)[1].strip()
    return text.strip().splitlines()[0] if text.strip() else "the compiler failed"


def _check_one(tree, host, settings, path):
    alone = subprocess.run(command(tree, host, settings, path, False),
                           capture_output=True, text=True)
    if alone.returncode == 0:
        return path, ("ok", "")
    after = subprocess.run(command(tree, host, settings, path, True),
                           capture_output=True, text=True)
    if after.returncode == 0:
        return path, ("alone", _first_error(alone.stderr))
    return path, ("broken", _first_error(after.stderr))


def check(tree, host):
    """{header: (state, first error)} for the headers that are checked on
    `host`. Raises KeyError when the layer map has no settings for it."""
    settings = tree.layout.header_check[host]
    paths = candidates(tree, host, settings)
    with ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        return dict(pool.map(lambda p: _check_one(tree, host, settings, p), paths))
