# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Global variables defined in one module and used in another.

This is a pass with regular expressions, not a parser, so it is
approximate:
  - a declaration is a line `extern TYPE NAME;` (arrays too) with no
    parenthesis: functions and function pointers are not counted;
  - a definition is a statement outside every brace, not static, extern
    or a typedef, that ends in NAME; or NAME = ...; (a definition inside
    a namespace or behind a macro is missed);
  - a use is the name as a word in a file of another module that declares
    it extern itself or includes, directly or through other files, a file
    that does. A local variable of the same name in such a file counts as
    a use, wrongly.
"""

import re
from collections import namedtuple

from . import graph as graphs
from . import source

# A global reached from another module.
#   via   'header' when the user sees the declaration through an include,
#         'local' when the using file declares it extern itself
Reach = namedtuple("Reach", "name owner user via definition users")

_EXTERN = re.compile(
    r"^[ \t]*extern[ \t]+(?!\"C\")([^;()=]*?[\s*&])(\w+)[ \t]*(?:\[[^\]]*\][ \t]*)*;",
    re.M)
_DEFINITION = re.compile(
    r"^(?!extern\b|static\b|typedef\b|using\b|return\b|friend\b|class\b|struct\b"
    r"|union\b|enum\b|namespace\b|goto\b|break\b|continue\b)"
    r"[A-Za-z_][\w:<>,*& \t]*?[\s*&](\w+)[ \t]*(?:\[[^\]]*\][ \t]*)*"
    r"(?:=[^;]*)?;", re.M | re.S)
_WORD = re.compile(r"[A-Za-z_]\w*")
_IMPLEMENTATION = (".c", ".cpp", ".cc", ".m", ".mm")


def top_level(text):
    """`text` with everything inside braces blanked, newlines kept.

    Braces opened in both branches of an #if and closed once would leave
    the count wrong for the rest of the file. A brace in the first column
    sets it right again: there, `{` opens and `}` closes a top-level block,
    as this tree's style has it."""
    out = []
    depth = 0
    at_line_start = True
    for c in text:
        if c == "{":
            depth = 1 if at_line_start else depth + 1
            out.append("{" if depth == 1 else "")
        elif c == "}":
            depth = 0 if at_line_start else max(0, depth - 1)
            out.append("}" if depth == 0 else "")
        elif depth == 0 or c == "\n":
            out.append(c)
        at_line_start = c == "\n"
    return "".join(out)


def declared(text):
    """Names declared `extern` in a text that has no comments."""
    return {m.group(2) for m in _EXTERN.finditer(text)}


def defined(text):
    """Names of the variables a text defines outside every brace."""
    flat = re.sub(r"\{\s*\}", ";", top_level(text))    # `int x[] = {...};`
    flat = re.sub(r"^[ \t]*#.*$", "", flat, flags=re.M)
    names = set()
    for statement in flat.split(";"):
        m = _DEFINITION.match(statement.strip() + ";")
        if m and "(" not in statement.split("=")[0]:
            names.add(m.group(1))
    return names


def find_reaches(tree):
    """Every (global, using module) pair, as Reach tuples, sorted."""
    clean = {f: source.strip_comments(tree.text[f], strings=True)
             for f in tree.files}
    declares = {f: declared(clean[f]) for f in tree.files}
    owners = _owners(tree, clean, set().union(*declares.values()))
    file_graph = tree.file_graph()

    users = {}      # (name, user module) -> {'via': ..., 'files': [...]}
    for f in tree.files:
        module = tree.module.get(f)
        if not module:
            continue
        visible = set(declares[f])
        for seen in graphs.reachable(file_graph, f):
            visible |= declares[seen]
        words = set(_WORD.findall(_EXTERN.sub("", clean[f])))
        for name in visible & owners.keys() & words:
            if module in {tree.module[d] for d in owners[name]}:
                continue
            entry = users.setdefault((name, module), {"via": "header", "files": []})
            entry["files"].append(f)
            if name in declares[f] and not f.endswith((".h", ".hpp")):
                entry["via"] = "local"
    return sorted(
        Reach(name, owner_label(tree, owners[name]), user, entry["via"],
              owners[name][0], tuple(entry["files"]))
        for (name, user), entry in users.items())


def owner_label(tree, files):
    """The modules that define a global: one name, or several joined with
    `|` when each host's back end has its own definition."""
    return "|".join(sorted({tree.module[f] for f in files}))


def _owners(tree, clean, names):
    """{name: the mapped implementation files that define it}."""
    owners = {}
    for f in tree.files:
        if f.endswith(_IMPLEMENTATION) and f in tree.module:
            for name in defined(clean[f]) & names:
                owners.setdefault(name, []).append(f)
    return owners


# -- functions declared where they are used --------------------------------

# A function that an implementation file declares for itself (`extern T
# f(...);`, at file scope or inside a function) and another module defines:
# a dependency that no include shows.
#   upward   True when the defining module is in a higher layer
LocalDecl = namedtuple("LocalDecl", "name file user owner upward definition")

_EXTERN_FUNCTION = re.compile(
    r"^[ \t]*extern[ \t]+(?!\"C\")[^;{}=()]*?\b(\w+)[ \t]*\([^;{}]*\)[ \t]*;", re.M)
_FUNCTION_BODY = re.compile(r"\b(\w+)[ \t]*\([^(){};]*\)\s*(?:const\s*)?\{\s*\}")


def declared_functions(text):
    """Names of the functions a text (with no comments) declares extern."""
    return {m.group(1) for m in _EXTERN_FUNCTION.finditer(text)}


def defined_functions(text):
    """Names of the functions a text defines outside every brace. A
    function with a parenthesis inside its parameter list is missed."""
    return {m.group(1) for m in _FUNCTION_BODY.finditer(top_level(text))}


def find_local_decls(tree):
    clean = {f: source.strip_comments(tree.text[f], strings=True)
             for f in tree.files if f.endswith(_IMPLEMENTATION) and f in tree.module}
    wanted = {f: declared_functions(text) for f, text in clean.items()}
    every = set().union(*wanted.values()) if wanted else set()
    owners = {}
    for f, text in clean.items():
        for name in defined_functions(text) & every:
            owners.setdefault(name, []).append(f)
    out = []
    for f in sorted(wanted):
        user = tree.module[f]
        for name in sorted(wanted[f] & owners.keys()):
            # A definition in the declaring file itself is a stand-in for
            # builds without the real one, and does not make the name local.
            elsewhere = [d for d in owners[name] if d != f]
            modules = {tree.module[d] for d in elsewhere}
            if not elsewhere or user in modules:
                continue
            upward = all(tree.layout.by_name[m].layer > tree.layer(f) for m in modules)
            out.append(LocalDecl(name, f, user, owner_label(tree, elsewhere),
                                 upward, elsewhere[0]))
    return out
