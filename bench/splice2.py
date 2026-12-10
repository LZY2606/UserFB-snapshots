import sys
p, helper = sys.argv[1], sys.argv[2]
src = open(p, encoding='utf-8').read()
h = open(helper, encoding='utf-8').read()
marker = '/*@HELPERS@*/\n'
assert marker in src
src = src.replace(marker, h, 1)
open(p, 'w', encoding='utf-8').write(src)
