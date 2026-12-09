#!/usr/bin/env python3
"""Synthetic repository snapshot in the shape our service sees: mostly small
config files, scripts and modules, plus sources with license headers, doc
comments and string literals, and HTML/Vue/Markdown with embedded code.

usage: gen_snapshot.py <seed> <files> > snapshot.pack
Pack format: repeated `<byte length> <path>\\n<bytes>` records."""
import random, sys

WORDS = ("buffer index count value state result config handle request response node edge key token "
         "offset length span frame cache entry queue worker shard batch record field parser writer reader").split()
LICENSE = ["Copyright (c) 2019-2024 The Contributors", "",
           "Licensed under the Apache License, Version 2.0 (the \"License\");",
           "you may not use this file except in compliance with the License.",
           "You may obtain a copy of the License at", "", "    http://www.apache.org/licenses/LICENSE-2.0", "",
           "Unless required by applicable law or agreed to in writing, software",
           "distributed under the License is distributed on an \"AS IS\" BASIS,",
           "WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.",
           "See the License for the specific language governing permissions and",
           "limitations under the License."]


class G:
    def __init__(self, rnd):
        self.r = rnd

    def ident(self):
        r = self.r
        return "_".join(r.choice(WORDS) for _ in range(r.randint(1, 3)))

    def text(self, lo=3, hi=14):
        return " ".join(self.r.choice(WORDS) for _ in range(self.r.randint(lo, hi)))

    def strlit(self, q='"', long=False):
        r = self.r
        n = r.randint(60, 400) if long else r.randint(0, 6)
        parts = []
        for _ in range(n):
            x = r.random()
            if x < 0.06:
                parts.append("\\" + q)
            elif x < 0.10:
                parts.append("\\\\")
            elif x < 0.13:
                parts.append("\\n")
            elif x < 0.15:
                parts.append("/*" if r.random() < .5 else "//")
            else:
                parts.append(r.choice(WORDS))
        return q + " ".join(parts) + q

    def indent(self, d):
        return "    " * d


def c_like(g, lang):
    r = g.r
    L = []
    if r.random() < 0.8:
        L.append("/*")
        L += [" * " + x if x else " *" for x in LICENSE]
        L.append(" */")
    L.append("")
    nfun = r.randint(1, 8)
    for _ in range(nfun):
        if r.random() < 0.6:
            if lang == "rs":
                L += ["/// " + g.text() for _ in range(r.randint(1, 6))]
                if r.random() < 0.3:
                    L += ["///", "/// ```", "/// let x = " + g.strlit() + ";", "/// ```"]
            elif r.random() < 0.5:
                L.append("/**")
                L += [" * " + g.text() for _ in range(r.randint(1, 6))]
                L.append(" */")
            else:
                L += ["// " + g.text() for _ in range(r.randint(1, 4))]
        head = {"rs": "pub fn %s(x: usize) -> usize {", "c": "static int %s(int x) {", "cpp": "int %s(int x) {",
                "go": "func %s(x int) int {", "java": "    public int %s(int x) {", "js": "function %s(x) {",
                "ts": "export function %s(x: number): number {"}[lang]
        L.append(head % g.ident())
        for _ in range(r.randint(3, 18)):
            d = r.randint(1, 3)
            x = r.random()
            if x < 0.12:
                L.append("")
            elif x < 0.30:
                L.append(g.indent(d) + "let %s = %s;" % (g.ident(), g.strlit(long=r.random() < 0.02)))
            elif x < 0.40:
                L.append(g.indent(d) + "// " + g.text())
            elif x < 0.45:
                L.append(g.indent(d) + "x = f(x); /* " + g.text() + " */")
            elif x < 0.50:
                L.append(g.indent(d) + "/* " + g.text())
                L += [g.indent(d) + "   " + g.text() for _ in range(r.randint(0, 4))]
                L.append(g.indent(d) + "   */ x += 1;")
            elif x < 0.54 and lang == "rs":
                L.append(g.indent(d) + 'let raw = r#"' + g.text() + ' "quoted" \\ ' + g.text() + '"#;')
            elif x < 0.56:
                L.append(g.indent(d) + 'path = "C:\\\\dir\\\\" + name; // win')
            else:
                L.append(g.indent(d) + "%s = %s(%s, %d);" % (g.ident(), g.ident(), g.ident(), r.randint(0, 999)))
        L.append("}" if lang != "java" else "    }")
        L.append("")
    return L


def python(g):
    r = g.r
    L = ["# " + x for x in LICENSE] if r.random() < 0.5 else []
    L += ['"""' + g.text(), g.text(), '"""', "import os", ""]
    for _ in range(r.randint(2, 12)):
        L.append("def %s(x):" % g.ident())
        if r.random() < 0.6:
            L += ['    """' + g.text()] + ["    " + g.text() for _ in range(r.randint(0, 5))] + ['    """']
        for _ in range(r.randint(2, 20)):
            x = r.random()
            if x < 0.1:
                L.append("")
            elif x < 0.35:
                L.append("    %s = %s" % (g.ident(), g.strlit(q=r.choice("\"'"), long=r.random() < 0.02)))
            elif x < 0.45:
                L.append("    # " + g.text())
            else:
                L.append("    %s = %s(%s)  # %s" % (g.ident(), g.ident(), g.ident(), g.text(1, 4)))
        L.append("")
    return L


def html(g, vue=False):
    r = g.r
    L = ["<template>"] if vue else ["<!DOCTYPE html>", "<html>", "<head>", '<meta charset="utf-8">']
    if not vue:
        L += ["<style>", ".a { color: red; } /* " + g.text() + " */", "</style>", "</head>", "<body>"]
    for _ in range(r.randint(10, 80)):
        x = r.random()
        if x < 0.1:
            L.append("<!-- " + g.text() + " -->")
        elif x < 0.15:
            L.append("")
        else:
            L.append('  <div class="%s" data-id=\'%d\'>%s</div>' % (g.ident(), r.randint(0, 99), g.text()))
    L.append("</template>" if vue else "<script>")
    if vue:
        L.append('<script lang="ts">')
    L += c_like(g, "js")[-12:]
    L.append("</script>")
    if vue:
        L += ['<style lang="css">', ".x { margin: 0; }", "</style>"]
    else:
        L += ["</body>", "</html>"]
    return L


def markdown(g):
    r = g.r
    L = ["# " + g.text(2, 5), ""]
    for _ in range(r.randint(3, 15)):
        x = r.random()
        if x < 0.25:
            lang = r.choice(["rust", "python", "sh", "json", "c"])
            L += ["```" + lang] + [g.text() for _ in range(r.randint(1, 8))] + ["```", ""]
        else:
            L += [g.text(8, 40) + " `" + g.ident() + "` " + g.text(), ""]
    return L


def small(g, k):
    r = g.r
    L = []
    if k == "yaml":
        L.append("version: %d" % r.randint(1, 3))
        for _ in range(r.randint(4, 30)):
            x = r.random()
            if x < 0.2:
                L.append("# " + g.text())
            elif x < 0.3:
                L.append("")
            else:
                L.append("%s%s: %s" % ("  " * r.randint(0, 2), g.ident(), g.strlit(q=r.choice("\"'")) if r.random() < 0.5 else r.randint(0, 9999)))
    elif k == "toml":
        L.append("[package]")
        for _ in range(r.randint(4, 24)):
            x = r.random()
            if x < 0.15:
                L.append("# " + g.text())
            elif x < 0.25:
                L += ["", "[%s]" % g.ident()]
            else:
                L.append("%s = %s" % (g.ident(), g.strlit() if r.random() < 0.6 else str(r.randint(0, 99))))
    elif k == "sh":
        L.append("#!/bin/sh")
        L.append("set -eu")
        for _ in range(r.randint(3, 25)):
            x = r.random()
            if x < 0.2:
                L.append("# " + g.text())
            elif x < 0.6:
                L.append('%s="%s"' % (g.ident().upper(), g.text(1, 4)))
            else:
                L.append("%s %s ${%s}" % (r.choice(["echo", "cp", "mkdir -p", "test -f"]), g.ident(), g.ident().upper()))
    elif k == "rsmod":
        L += ["mod %s;" % g.ident() for _ in range(r.randint(1, 8))]
        L += ["pub use %s::%s;" % (g.ident(), g.ident()) for _ in range(r.randint(0, 6))]
        L += ["", "pub const NAME: &str = %s;" % g.strlit()]
    else:  # pymod
        L += ["from .%s import %s" % (g.ident(), g.ident()) for _ in range(r.randint(1, 8))]
        L += ["", "__all__ = [%s]" % ", ".join(g.strlit(q="'") for _ in range(r.randint(1, 5)))]
    return L


def gen(seed, n):
    rnd = random.Random(seed)
    g = G(rnd)
    kinds = [("rs", 26), ("c", 12), ("cpp", 8), ("go", 8), ("java", 8), ("js", 8), ("ts", 6),
             ("py", 12), ("html", 4), ("vue", 3), ("md", 5),
             ("yaml", 14), ("toml", 8), ("sh", 8), ("rsmod", 12), ("pymod", 12)]
    tot = sum(w for _, w in kinds)
    out = sys.stdout.buffer
    for i in range(n):
        x = rnd.random() * tot
        for k, w in kinds:
            x -= w
            if x < 0:
                break
        if k == "py":
            L = python(g)
        elif k in ("html", "vue"):
            L = html(g, vue=(k == "vue"))
        elif k == "md":
            L = markdown(g)
        elif k in ("yaml", "toml", "sh", "rsmod", "pymod"):
            L = small(g, k)
        else:
            L = c_like(g, k)
        nl = "\r\n" if rnd.random() < 0.05 else "\n"
        body = nl.join(L)
        if rnd.random() < 0.9:
            body += nl
        b = body.encode()
        ext = {"rsmod": "rs", "pymod": "py"}.get(k, k)
        out.write(b"%d src/m%03d/%s_%d.%s\n" % (len(b), i % 97, g.ident().encode(), i, ext.encode()))
        out.write(b)


if __name__ == "__main__":
    gen(int(sys.argv[1]), int(sys.argv[2]))
