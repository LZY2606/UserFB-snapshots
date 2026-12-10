import sys
p, helpers, body = sys.argv[1], sys.argv[2], sys.argv[3]
src = open(p, encoding='utf-8').read()
h = open(helpers, encoding='utf-8').read()
b = open(body, encoding='utf-8').read()
start = src.index('/* subseq */')
end = src.index('/* mergefa */')
src = src[:start] + '/* subseq */\n\n' + h + '\n' + b + '\n' + src[end:]
open(p, 'w', encoding='utf-8').write(src)
