# 画面の字を ID の代わりに使っている所の再現（仕様書 2.146）
#   py -3 -I -X utf8 tools\id_repro_i18n.py
# 1. 同じ英語・韓国語の訳を持つ別々の日本語（lang::sourceOf が日本語の幅を取り違える元）
# 2. 「文#場所」の区切りの # が、文そのものの # とぶつかる行
# 3. ja() / jc() / tr() を通らずに画面へ出る日本語（juce::String::fromUTF8("…") の中の文で、保存の鍵でないもの）
import io, json, re, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import i18n_extract  # noqa: E402

rows = json.load(io.open(ROOT / 'tools' / 'i18n' / 'lang.json', encoding='utf-8'))
SEP = i18n_extract.PLACE_SEP if hasattr(i18n_extract, 'PLACE_SEP') else '#'

print('== 1. 同じ訳を持つ別々の日本語')
for lang in ('en', 'ko'):
    groups = {}
    for r in rows:
        groups.setdefault(r[lang], []).append(r['ja'].split(SEP)[0])
    dup = {k: sorted(set(v)) for k, v in groups.items() if len(set(v)) > 1}
    print('  %s: %d 組' % (lang, len(dup)))
    for k, v in sorted(dup.items()):
        print('    %r <- %s' % (k, ' / '.join(repr(x) for x in v)))

print('== 2. 区切りとぶつかる文')
hits = [r['ja'] for r in rows if SEP in r['ja'] and not re.fullmatch(r'[^%s]+%s[^%s]+' % (re.escape(SEP), re.escape(SEP), re.escape(SEP)), r['ja'])]
hits += [r['ja'] for r in rows if SEP == '#' and r['ja'].count('#') >= 1 and not r['ja'].endswith(('#小さなボタン',))]
print('  %d 行' % len(set(hits)))
for h in sorted(set(hits)):
    print('    %r' % h)

print('== 3. ja() を通らない日本語')
stray = i18n_extract.stray_literals() if hasattr(i18n_extract, 'stray_literals') else None
if stray is None:
    JP = i18n_extract.JP
    stray = []
    for f in sorted((ROOT / 'src' / 'app').rglob('*.h')) + sorted((ROOT / 'src' / 'app').rglob('*.cpp')):
        text = io.open(f, encoding='utf-8').read()
        for m in re.finditer(r'juce::String::fromUTF8\(\s*"((?:[^"\\]|\\.)*)"', text):
            if JP.search(m.group(1)):
                stray.append((str(f.relative_to(ROOT)), text.count('\n', 0, m.start()) + 1, m.group(1)))
print('  %d か所' % len(stray))
for s in stray:
    print('    %s:%d  %r' % s)
