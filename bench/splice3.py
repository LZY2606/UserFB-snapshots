import sys
p, helper = sys.argv[1], sys.argv[2]
src = open(p, encoding='utf-8').read()
h = open(helper, encoding='utf-8').read()
anchor = 'int stk_subseq(int argc, char *argv[])\n'
i = src.index(anchor)
# replace the old function through its closing brace (the '/* mergefa */' marker)
j = src.index('/* mergefa */', i)
src = src[:i] + h + '\n' + src[j:]
open(p, 'w', encoding='utf-8').write(src)
