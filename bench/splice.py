import sys
p = sys.argv[1]
src = open(p, encoding='utf-8').read()
start = src.index('/* Streaming FASTA/Q reader used by subseq.')
end = src.index('int stk_subseq(int argc, char *argv[])')
open(p, 'w', encoding='utf-8').write(src[:start] + '/*@HELPERS@*/\n\n' + src[end:])
