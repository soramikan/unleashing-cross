# 画面の字の言語の表（仕様書 2.145）
#   py -3 -I tools\i18n_extract.py            … 表の抜け・空き・使っていない行と、ja() を通らない日本語を数える（どちらかがあると 1 で終わる）
#   py -3 -I tools\i18n_extract.py -v         … 抜けの文を出す
#   py -3 -I tools\i18n_extract.py --json F   … 訳す文と使われている場所を F に書く
# 集めるのは src\app の中の日本語を含む文字列（隣り合う "..." "..." は 1 つにつなぐ）。
# 注釈・static_assert・下の IGNORE は外す
import io, json, re, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / 'src' / 'app'
TABLE = SRC / 'LangTable.h'
PLACE_SEP = '\x1f'   # jc("文", "場所") の鍵の区切り（Lang.h の kPlaceSeparator と同じ・仕様書 2.146）
JP = re.compile(r'[\u3000-\u30ff\u3400-\u9fff\uff00-\uffef]')   # 「」、。（U+3000〜303F）も入れる

# 画面に出さない文（試験の見出し・字の比べ・前の版の保存の読み替え）
IGNORE_PREFIX = ()   # 読めないスキンの組の名前は知らせに出すので訳す（仕様書 2.146）
IGNORE = {'ー', 'エコー ', 'ジュークボックス', 'Windows の音（WASAPI）', '窓が出たので閉じました', '日本語', '再起動で切り替わります',
          '立体声混音', '立體聲混音'}   # 最後の 2 つは Windows のステレオ ミキサーの名前（見分けに使うだけ）

# 画面に出さないのに juce::String::fromUTF8("…") で日本語を書いてよい文（仕様書 2.146）。設定やセーブデータに残す鍵・機材の名前・
# 字の分け方の記号だけ。画面に出す字は ja() / jc() / ui::tr() を通す（通さないと英語と韓国語の画面に日本語が残る）。
# ここにない fromUTF8 の日本語があると 1 で終わる。鍵なら理由と一緒にここへ足す
KEY_LITERALS = {
    'USB マイクの接続（WASAPI）': 'WASAPI の機材の名前。設定に残す鍵（DriverNames.h）',
    'Windows の音（WASAPI）': '前の版の WASAPI の名前の読み替え（DriverNames.h）',
    'ステレオ ミキサー': 'Windows のステレオ ミキサーの名前の見分け',
    '立体声混音': '同上（中国語）',
    '立體聲混音': '同上（中国語の繁体字）',
    '（': '「文（中身）」を分ける記号（Lang.h）',
    '）': '同上',
    '日本語': '言語のボタンの字（それぞれの言語の字で書く）',
    '再起動で切り替わります': '同上',
    'リバーブ': '最初のセンドの名前。セーブデータに残る',
    'エコー ': '前の版のセンドの名前の読み替え',
    'センド ': '同上',
    'ジュークボックス': '前の版の BGM の名前の読み替え',
    '調べるプロセスを起動できませんでした': 'VST の調べの失敗の理由。一覧のファイルに残し、出すときに ui::tr で訳す',
    'やめました': '同上',
    '時間が掛かりすぎました': '同上',
    '調べている最中に落ちました（': '同上',
    'ー': '縦書きで回す字の見分け',
}
FROM_UTF8 = re.compile(r'juce::String::fromUTF8\(\s*"((?:[^"\\]|\\.)*)"')


def tokens(text):
    """文字列の字句（中身・始まり・終わり）と注釈を除いた位置を返す"""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith('//', i):
            j = text.find('\n', i)
            i = n if j < 0 else j
            continue
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            i = n if j < 0 else j + 2
            continue
        if c == "'":
            j = i + 1
            while j < n and text[j] != "'":
                j += 2 if text[j] == '\\' else 1
            i = j + 1
            continue
        if c == '"':
            # R"( ... )" は使っていない前提。u8 の前置きは字句の前の字で見る
            j = i + 1
            while j < n and text[j] != '"':
                j += 2 if text[j] == '\\' else 1
            out.append((text[i + 1:j], i, j + 1))
            i = j + 1
            continue
        i += 1
    return out


def unescape(s):
    return s.encode('utf-8').decode('unicode_escape').encode('latin-1').decode('utf-8')


def groups(text):
    """隣り合う文字列（間が空白と注釈だけ）を 1 つにつなぐ"""
    toks = tokens(text)
    res = []
    k = 0
    while k < len(toks):
        body, a, b = toks[k]
        parts = [body]
        while k + 1 < len(toks):
            gap = text[b:toks[k + 1][1]]
            gap = re.sub(r'//[^\n]*', '', gap)
            gap = re.sub(r'/\*.*?\*/', '', gap, flags=re.S)
            if gap.strip() == '':
                k += 1
                parts.append(toks[k][0])
                b = toks[k][2]
            else:
                break
        res.append((unescape(''.join(parts)), a, b))
        k += 1
    return res


def collect():
    found = {}
    for f in sorted(p for p in SRC.rglob('*') if p.suffix in ('.h', '.cpp', '.mm') and p.name != 'LangTable.h'):
        text = io.open(f, encoding='utf-8').read()
        line_starts = [0] + [m.end() for m in re.finditer('\n', text)]
        # jc("文", "場所") は「文#場所」で引く（場所で訳を分ける）。場所の字は訳さない
        places = set()
        for m in re.finditer(r'\bjc\(\s*"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*\)', text):
            key = unescape(m.group(1)) + PLACE_SEP + unescape(m.group(2))
            ln = text.count('\n', 0, m.start()) + 1
            found.setdefault(key, []).append((str(f.relative_to(ROOT)), ln, text.split('\n')[ln - 1].strip()[:240]))
            places.add(m.start(2) - 1)
        for s, a, b in groups(text):
            if a in places:
                continue
            if not JP.search(s) or s in IGNORE or s.startswith(IGNORE_PREFIX):
                continue
            before = text[max(0, a - 40):a]
            if 'static_assert' in text[max(0, a - 300):a].split('\n')[-1] or 'static_assert(' in before:
                continue
            ln = next(i for i in range(len(line_starts) - 1, -1, -1) if line_starts[i] <= a) + 1
            line = text.split('\n')[ln - 1].strip()
            found.setdefault(s, []).append((str(f.relative_to(ROOT)), ln, line[:240]))
    return found


LIT = r'"(?:[^"\\]|\\.)*"'


def stray_literals():
    """ja() を通らずに fromUTF8 で書いた日本語のうち、KEY_LITERALS にないもの（仕様書 2.146）"""
    out = []
    for f in sorted(p for p in SRC.rglob('*') if p.suffix in ('.h', '.cpp', '.mm')):
        if f.name == 'LangTable.h':
            continue
        text = io.open(f, encoding='utf-8').read()
        for m in FROM_UTF8.finditer(text):
            line_start = text.rfind('\n', 0, m.start()) + 1
            if '//' in text[line_start:m.start()]:
                continue
            s = unescape(m.group(1))
            if JP.search(s) and s not in KEY_LITERALS:
                out.append((str(f.relative_to(ROOT)), text.count('\n', 0, m.start()) + 1, s))
    return out


def same_translations(keys):
    """別々の日本語に同じ訳が付いている組（lang::sourceOf はそのうち表の先の方の日本語の幅で測る）"""
    groups = ({}, {})
    for ja, (en, ko) in keys.items():
        base = ja.split(PLACE_SEP)[0]
        for g, t in zip(groups, (en, ko)):
            g.setdefault(t, set()).add(base)
    return [{t: sorted(v) for t, v in g.items() if len(v) > 1} for g in groups]


def table():
    if not TABLE.exists():
        return {}
    t = io.open(TABLE, encoding='utf-8').read()
    keys = {}
    for m in re.finditer(r'\{\s*(' + LIT + r')\s*,\s*(' + LIT + r')\s*,\s*(' + LIT + r')\s*\}', t):
        keys[unescape(m.group(1)[1:-1])] = (unescape(m.group(2)[1:-1]), unescape(m.group(3)[1:-1]))
    return keys


if __name__ == '__main__':
    found = collect()
    keys = table()
    if '--json' in sys.argv:
        out = sys.argv[sys.argv.index('--json') + 1]
        items = sorted(found.items(), key=lambda kv: (kv[1][0][0], kv[1][0][1]))
        io.open(out, 'w', encoding='utf-8').write(json.dumps(
            [{'id': i, 'ja': k, 'uses': [{'file': u[0], 'line': u[1], 'code': u[2]} for u in v[:3]], 'count': len(v)} for i, (k, v) in enumerate(items)],
            ensure_ascii=False, indent=1))
    missing = [k for k in found if k not in keys]
    empty = [k for k, v in keys.items() if not v[0] or not v[1]]
    unused = [k for k in keys if k not in found]
    stray = stray_literals()
    dup_en, dup_ko = same_translations(keys)
    print('strings %d  in table %d  missing %d  empty %d  unused %d' % (len(found), len(keys), len(missing), len(empty), len(unused)))
    print('japanese outside ja() %d  same translation en %d ko %d (only a note: -v lists them)' % (len(stray), len(dup_en), len(dup_ko)))
    for f, ln, s in stray:
        print('NOT THROUGH ja() %s:%d %r  (wrap it in ja(), or add it to KEY_LITERALS with the reason if it is a saved key)' % (f, ln, s))
    if '-v' in sys.argv:
        for name, dup in (('en', dup_en), ('ko', dup_ko)):
            for t, v in sorted(dup.items()):
                print('SAME %s %r <- %s' % (name, t, ' / '.join(repr(x) for x in v)))
        for k in missing[:100]:
            print('MISSING', repr(k), found[k][0][:2])
        for k in empty[:40]:
            print('EMPTY', repr(k))
        for k in unused[:40]:
            print('UNUSED', repr(k))
    sys.exit(1 if missing or empty or stray else 0)
