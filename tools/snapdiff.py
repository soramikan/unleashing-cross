# 控えと今のソースの差分を出す（最終チェック）
#   py -3 -I -X utf8 tools\snapdiff.py <控えのフォルダー> [今のフォルダー] [--diff] [--only=src,tests]
# 変わったファイル・足したファイル・消したファイルを、足した行と消した行の数つきで並べる。--diff を付けると差分の中身も出す。
# 控えには src（旧版は source）と tests がある。
import difflib
import os
import sys

EXTS = ('.h', '.cpp', '.c', '.py', '.ps1', '.cmd', '.txt', '.json', '.def', '.rc', '.in')


def files_under(root, parts):
    found = {}
    source_dir = 'src' if os.path.isdir(os.path.join(root, 'src')) else 'source'
    for part in parts:
        top, *children = os.path.normpath(part).split(os.sep)
        if top in ('src', 'source'):
            part = os.path.join('src', *children)
            base = os.path.join(root, source_dir, *children)
        else:
            base = os.path.join(root, part)
        if os.path.isfile(base):
            found[part] = base
            continue
        for folder, _, names in os.walk(base):
            for name in names:
                if name.lower().endswith(EXTS):
                    full = os.path.join(folder, name)
                    found[os.path.join(part, os.path.relpath(full, base))] = full
    return found


def read_lines(path):
    with open(path, 'rb') as f:
        data = f.read()
    return data.decode('utf-8', errors='replace').splitlines()


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    show = '--diff' in sys.argv
    parts = ['src', 'tests', 'scripts', 'tools', 'CMakeLists.txt']
    for a in sys.argv[1:]:
        if a.startswith('--only'):
            parts = a.split('=', 1)[1].split(',') if '=' in a else parts
    if not args:
        print(__doc__ or 'usage: snapdiff.py <snapshot> [current] [--diff] [--only=src,tests]')
        return 2
    old_root = args[0]
    new_root = args[1] if len(args) > 1 else os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    old = files_under(old_root, parts)
    new = files_under(new_root, parts)
    added = sorted(set(new) - set(old))
    removed = sorted(set(old) - set(new))
    changed = []
    total_plus = total_minus = 0
    for rel in sorted(set(old) & set(new)):
        a = read_lines(old[rel])
        b = read_lines(new[rel])
        if a == b:
            continue
        diff = list(difflib.unified_diff(a, b, 'old/' + rel, 'new/' + rel, lineterm='', n=3))
        plus = sum(1 for d in diff if d.startswith('+') and not d.startswith('+++'))
        minus = sum(1 for d in diff if d.startswith('-') and not d.startswith('---'))
        total_plus += plus
        total_minus += minus
        changed.append((rel, plus, minus, diff))
    print(f'old {old_root}')
    print(f'new {new_root}')
    print(f'changed {len(changed)}  added {len(added)}  removed {len(removed)}  lines +{total_plus} -{total_minus}')
    for rel, plus, minus, _ in changed:
        print(f'  M {rel}  +{plus} -{minus}')
    for rel in added:
        print(f'  A {rel}  +{len(read_lines(new[rel]))}')
    for rel in removed:
        print(f'  D {rel}')
    if show:
        for _, _, _, diff in changed:
            print()
            print('\n'.join(diff))
    return 0


if __name__ == '__main__':
    sys.exit(main())
