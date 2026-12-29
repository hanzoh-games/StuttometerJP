# 言語ファイルの名前の検査: プログラムが使う名前が全部あるか・どこからも使われない名前が無いか・英語と日本語で名前と印がそろっているか。
# 使い方(作品のフォルダで): py -I -X utf8 tools/check_lang.py
import glob, json, os, re, sys
sys.stdout.reconfigure(encoding='utf-8')
root = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'source')
def load(name):
    pairs = json.load(open(os.path.join(root, 'lang', name), encoding='utf-8'), object_pairs_hook=list)
    keys = [k for k, _ in pairs]
    for k in sorted({k for k in keys if keys.count(k) > 1}): print(f'{name}: 同じ名前が2つあります: {k}')
    return dict(pairs)
en, ja = load('en.json'), load('ja.json')
texts = {k for k in en if not k.startswith('_')}
errors = 0
def bad(message):
    global errors
    errors += 1
    print(message)
for k in sorted(texts - set(ja)): bad(f'ja.json に無い: {k}')
for k in sorted({k for k in ja if not k.startswith('_')} - texts): bad(f'en.json に無い: {k}')
marks = lambda s: sorted(set(re.findall(r'\{([a-z0-9_]+)\}', s)))  # プログラムの is_placeholder_name と同じ
odd_marks = lambda s: [m for m in re.findall(r'\{([^{}]*)\}', s) if not re.fullmatch(r'[a-z0-9_]+| ', m)]
for k in sorted(texts & set(ja)):
    if marks(en[k]) != marks(ja[k]) and not k.startswith('short.'): bad(f'印が違う: {k} {marks(en[k])} / {marks(ja[k])}')
for name, table in (('en.json', en), ('ja.json', ja)):
    for k in sorted(texts & set(table)):
        if odd_marks(table[k]): bad(f'{name}: 印の書き間違いかもしれない: {k} {odd_marks(table[k])}')
sources = [f for d in ('src', 'include') for f in glob.glob(os.path.join(root, d, '**', '*.*pp'), recursive=True)]
code = '\n'.join(re.sub(r'//[^\n]*', '', open(f, encoding='utf-8').read()) for f in sources)
literals = set(re.findall(r'"([a-z0-9_]+\.[A-Za-z0-9_.]*)"', code))
# 名前の後ろをプログラムが付け足す物(「.」か「_」で終わる): 型の照合・組み立てで使うグループ
generated = {p for p in literals if p.endswith(('.', '_')) and any(k.startswith(p) for k in texts)}
groups = {k.split('.')[0] for k in texts}
used = {l for l in literals if l in texts}
for l in sorted(l for l in literals - generated if l.split('.')[0] in groups and l not in texts): bad(f'プログラムが使うのに、言語ファイルに無い: {l}')
for k in sorted(texts - used):
    if not any(k.startswith(p) for p in generated): bad(f'どこからも使われない: {k}')
print(f'文 {len(texts)}、名前で使う物 {len(used)}、型の照合で使うグループ {sorted(generated)}、誤り {errors}')
sys.exit(1 if errors else 0)
