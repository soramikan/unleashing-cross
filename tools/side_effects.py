# PC に跡を残す処理を全部並べる（最終チェック）
#   py -3 -I -X utf8 tools\side_effects.py [--count]
# ファイルを消す・書く・動かす、フォルダーを作る、レジストリに書く・消す、ほかのプロセスを開く・起動する、
# 共有メモリとイベントを作る、Windows の設定を変える所を src の中から探して、種類ごとに場所を出す。
# --count は種類ごとの数だけを出す（前と比べて増えた所だけを見るとき）
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KINDS = [
    ('消す', r'\b(deleteFile|deleteRecursively|moveToTrash|DeleteFileW?|RemoveDirectoryW?|SHFileOperationW?|std::filesystem::remove(_all)?)\s*\('),
    ('書く', r'\b(replaceWithText|replaceWithData|appendText|appendData|FileOutputStream|CreateFileW?|writeTextAtomically|replaceFileWith|copyFileTo|copyDirectoryTo|CopyFileW?|MoveFileExW?|moveFileTo|createDirectory|CreateDirectoryW?)\b'),
    ('レジストリ', r'\b(RegSetValueExW?|RegSetKeyValueW?|RegCreateKeyExW?|RegDeleteKeyW?|RegDeleteKeyExW?|RegDeleteValueW?|RegDeleteTreeW?|RegOpenKeyExW?|WindowsRegistry::)\b'),
    ('プロセス', r'\b(CreateProcessW?|ShellExecuteW?|ShellExecuteExW?|startAsProcess|ChildProcess|OpenProcess|TerminateProcess|WinExec)\b'),
    ('共有の物', r'\b(CreateFileMappingW?|OpenFileMappingW?|CreateEventW?|OpenEventW?|CreateMutexW?|CreateNamedPipeW?|SetSecurityInfo|ConvertStringSecurityDescriptorToSecurityDescriptorW?)\b'),
    ('Windows の設定', r'\b(SetWindowsHookExW?|IPolicyConfig|SetDefaultEndpoint|IPropertyStore::SetValue|SetValue\(|SHGetKnownFolderPath|IShellLinkW?|SystemParametersInfoW?)\b'),
]


def main():
    count_only = '--count' in sys.argv
    hits = {k: [] for k, _ in KINDS}
    for part in ('src',):
        for folder, _, names in os.walk(os.path.join(ROOT, part)):
            for name in names:
                if not name.lower().endswith(('.h', '.cpp', '.c')) or name == 'LangTable.h':
                    continue
                full = os.path.join(folder, name)
                rel = os.path.relpath(full, ROOT)
                with open(full, encoding='utf-8', errors='replace') as f:
                    for no, line in enumerate(f, 1):
                        code = line.split('//', 1)[0]
                        for kind, pattern in KINDS:
                            m = re.search(pattern, code)
                            if m:
                                hits[kind].append((rel, no, m.group(1), line.strip()))
    for kind, _ in KINDS:
        print(f'{kind} {len(hits[kind])}')
        if count_only:
            continue
        for rel, no, what, text in hits[kind]:
            print(f'  {rel}:{no}  {what}  {text[:140]}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
