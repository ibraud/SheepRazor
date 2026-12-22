# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Reading C, C++ and Objective-C source text: comments, includes, conditionals.

Nothing here touches the file system; every function takes text.
"""

import re
from collections import namedtuple

# One #include (or #import) line.
#   name         the text between the quotes or angle brackets
#   quoted       True for "x", False for <x>
#   line         1-based line number
#   conditions   the #if conditions the line sits inside, outermost first
#                (the file's own include guard is left out)
Include = namedtuple("Include", "name quoted line conditions")

_DIRECTIVE = re.compile(r"^[ \t]*#[ \t]*(\w+)[ \t]*(.*)$")
_INCLUDE_ARG = re.compile(r'^(?:"([^"]+)"|<([^>]+)>)')


def strip_comments(text, strings=False):
    """Blank out comments (and string and character literals when `strings`
    is true), keeping every newline so that line numbers stay right."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            # A backslash at the end of the line continues the comment.
            while j < n and text[j - 1] == "\\":
                out.append("\n")
                k = text.find("\n", j + 1)
                j = n if k < 0 else k
            i = j
        elif c == "/" and text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(" ")
            out.append("\n" * text.count("\n", i, j))
            i = j
        elif c in "\"'":
            j = _literal_end(text, i)
            out.append(c + c if strings else text[i:j])
            if strings:
                out.append("\n" * text.count("\n", i, j))
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def _literal_end(text, start):
    """The index after the string or character literal that opens at `start`.
    A literal never runs past its line, so an apostrophe in an #error line
    cannot swallow the rest of the file."""
    quote = text[start]
    i, n = start + 1, len(text)
    while i < n:
        c = text[i]
        if c == "\\":
            i += 2
        elif c == quote:
            return i + 1
        elif c == "\n":
            return i
        else:
            i += 1
    return n


def _include_guard(directives):
    """The index of the directive that opens the file's include guard, or
    None: an #ifndef X (or #if !defined(X)) that comes first and is followed
    at once by #define X."""
    if len(directives) < 2:
        return None
    (word, arg, _), (word2, arg2, _) = directives[0], directives[1]
    if word == "ifndef":
        name = arg.split()[0] if arg.split() else ""
    elif word == "if":
        m = re.match(r"!\s*defined\s*\(?\s*(\w+)\s*\)?\s*$", arg)
        name = m.group(1) if m else ""
    else:
        return None
    if name and word2 == "define" and arg2.split()[:1] == [name]:
        return 0
    return None


def scan_includes(text):
    """Every include of a source text, as Include tuples.

    Includes inside `#if 0` are dropped. Each include carries the
    conditions around it; an #else or #elif branch shows as `!(...)`."""
    lines = strip_comments(text).split("\n")
    directives = []
    for number, line in enumerate(lines, 1):
        m = _DIRECTIVE.match(line)
        if m:
            directives.append((m.group(1), m.group(2).strip(), number))
    guard = _include_guard(directives)

    found = []
    stack = []          # one entry per open #if: [condition text, is the guard]
    for index, (word, arg, number) in enumerate(directives):
        if word in ("if", "ifdef", "ifndef"):
            text_ = {"if": arg, "ifdef": "defined(%s)" % arg,
                     "ifndef": "!defined(%s)" % arg}[word]
            stack.append([text_, index == guard])
        elif word in ("elif", "else"):
            if stack:
                first = stack[-1][0]
                stack[-1][0] = ("!(%s)" % first if word == "else"
                                else "!(%s) && %s" % (first, arg))
        elif word == "endif":
            if stack:
                stack.pop()
        elif word in ("include", "import", "include_next"):
            m = _INCLUDE_ARG.match(arg)
            if not m:
                continue        # a computed include: #include MACRO
            conditions = tuple(c for c, is_guard in stack if not is_guard)
            if any(_is_never(c) for c in conditions):
                continue
            found.append(Include(m.group(1) or m.group(2), bool(m.group(1)),
                                 number, conditions))
    return found


def _is_never(condition):
    return condition.strip() in ("0", "(0)")


def count_lines(text):
    return text.count("\n") + (1 if text and not text.endswith("\n") else 0)
