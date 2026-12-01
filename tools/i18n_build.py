# 言語の表（src\app\LangTable.h）を tools\i18n\lang.json から作る（仕様書 2.145）
#   py -3 -I tools\i18n_build.py
# lang.json は [{"ja": ..., "en": ..., "ko": ...}, ...]。訳を直すときは lang.json を直してこれを流す
import io, json
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / 'tools' / 'i18n' / 'lang.json'
OUT = ROOT / 'src' / 'app' / 'LangTable.h'


def lit(s):
    s = s.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n').replace('\t', '\\t')
    # ほかの見えない字（jc の区切りの U+001F など）は 8 進で書く。16 進だと後ろの字を食うことがある
    s = ''.join('\\%03o' % ord(c) if ord(c) < 0x20 else c for c in s)
    return '"' + s + '"'


def main():
    items = json.load(io.open(SRC, encoding='utf-8')) if SRC.exists() else []
    seen = set()
    rows = []
    for x in items:
        if x['ja'] in seen:
            continue
        seen.add(x['ja'])
        rows.append('    {%s, %s, %s},' % (lit(x['ja']), lit(x.get('en', '')), lit(x.get('ko', ''))))
    if not rows:
        rows.append('    {"", "", ""},')
    text = ('#pragma once\n\n'
            '// 言語の表（仕様書 2.145）。tools\\i18n_build.py が tools\\i18n\\lang.json から作る。手で直さない\n'
            '// 左から日本語（引くときの文）・英語・韓国語\n\n'
            'namespace unleashing::lang {\n\n'
            'inline constexpr Entry kTable[] = {\n' + '\n'.join(rows) + '\n};\n\n'
            '}  // namespace unleashing::lang\n')
    io.open(OUT, 'w', encoding='utf-8', newline='\n').write(text)
    print('rows', len(rows), '->', OUT)


if __name__ == '__main__':
    main()
