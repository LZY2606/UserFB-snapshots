#!/usr/bin/env python3
"""Generate a corpus of small valid/malformed documents into a directory,
with newlines placed around syntax boundaries so error line/char handling
is exercised.  Files are named NNN_*.xml."""
import os
import sys

out = sys.argv[1]
os.makedirs(out, exist_ok=True)

docs = [
    "<a/>",
    "<a></a>",
    "<a>x</a>",
    "<a>\nx\n</a>",
    "<a\n/>",
    "<a b=\"1\"\n/>",
    "<a b='1'\n/>",
    "<a>unterminated &amp",
    "<a>&bad;</a>",
    "<a>&#x;</a>",
    "<a>&#99999999999;</a>",
    "<a>&;</a>",
    "<a>text",
    "<a><b></a></b>",
    "<a></b>",
    "<",
    "<a",
    "<a b",
    "<a b=",
    "<a b='x",
    "<1bad/>",
    "<a b@c='1'/>",
    "<!-- never closed",
    "<r>\xff bad</r>",
    "<a>stray < char</a>",
    "<![CDATA[ never ]>",
    "   ",
    "",
    "\n\n<a/>\n",
    "<a>\n<b>\n<c>x</c>\n</b>\n</a>",
    "<a>line1\r\nline2\rline3</a>",
    "<r>café\n中文</r>",
    "<?xml version='1.0'?>\n<r/>",
    "<!-- c > d --><r/>",
    "<!DOCTYPE r [<!ENTITY x 'y'>]><r>&x;</r>",
    "<a b='&#x1f;'/>",
    "<a b='multi&#10;line'/>",
    "<ns:r xmlns:ns='u'><ns:c/></ns:r>",
    "<r a='1' a='2'/>",
    "<r " + " ".join("a%d='%d'" % (i, i) for i in range(50)) + "/>",
    "<r>text with\r\rcarriage\r\rreturns</r>",
]

for i, d in enumerate(docs):
    with open(os.path.join(out, "%03d.xml" % i), "wb") as fh:
        fh.write(d.encode("utf-8", "surrogateescape") if isinstance(d, str) else d)
print("wrote", len(docs), "documents to", out)
