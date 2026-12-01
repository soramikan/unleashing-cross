# Unleashing Cross の移植可能性

この文書は原版取り込み時の調査を記録している。現在のCoreAudio実装と検証手順は [macOS実証版](macos-proof.md) を参照。

Unleashing v1.00は、音声処理とJUCEの画面を土台にmacOS・Linuxへ移植できる見込みがある。既存の音声処理テストはmacOSでの試作で通った。アプリを動かすには、ASIO・WASAPIを前提にしたデバイス入出力、デスクトップ音声の取得、OBSとの時刻同期をOSに合わせて実装する必要がある。通話向けマイクはOSごとに配布方法まで検証が要る。 [原版のビルド手順](../BUILD.txt) · [AppCore](../src/app/AppCore.h)

## 原版取り込み時のビルドと試験

macOS 27.2.1のApple Silicon機で、Xcode 27.2のApple Clang 21.0.0とCMake 4.4.5を使用した。

| 対象 | 結果 |
| --- | --- |
| 取り込み後のCMake · コアテスト | 構成は成功。コンパイルはMSVC専用の `/utf-8` と `/W3` で停止。 [ルートCMake](../CMakeLists.txt) |
| 取り込み後のCMake · アプリ本体 | 同梱JUCEを含む構成は成功。コンパイルは `/utf-8` と `/d1trimfile:…` で停止。`Main.cpp` のコンパイルコマンドからこの2つを外すと、下記のリバーブの宣言と `MediaFoundationFormat.h` の `windows.h` で停止した。 [アプリのCMake](../src/app/CMakeLists.txt) · [MediaFoundationFormat](../src/app/MediaFoundationFormat.h#L8) |
| コアテストの試作 · macOS arm64 | 既存テスト1,138項目が合格、失敗0件。 |
| コアテストの試作 · macOS x86_64（Rosetta） | 既存テスト1,138項目が合格、失敗0件。 |
| パス変更後のツール | 翻訳982件を抽出し、辞書の不足0件。再生成した言語テーブルは同梱物と一致。`snapdiff.py` では旧 `source/` と新 `src/` の指定で原版との比較を確認した。 |

コアテストの試作は別ディレクトリに `src/core/`、`src/shared/`、`tests/test_core.cpp`、`tests/work_temp.h` をコピーし、次の2点だけを変更した。

1. `VoiceReverb::prepare` の入れ子型 `Voicing` に対するデフォルト引数を、`prepare(sampleRate, Voicing{})` を呼ぶ1引数のオーバーロードに置き換えた。Clangが元の宣言を受理しないため。 [VoiceReverb](../src/core/VoiceReverb.h#L21)
2. テストの `<xmmintrin.h>` を `<cfenv>` に置き換え、丸めモードの試験で `std::fegetround()` と `std::fesetround(FE_DOWNWARD)` を使い、試験後に元のモードへ戻した。DSPのリミッター、歯擦音抑制、有限値チェックには既にスカラー経路があり、arm64はその経路を使用した。 [丸めモードの試験](../tests/test_core.cpp#L8492) · [MasterLimiter](../src/core/MasterLimiter.h#L246) · [DeEsserCore](../src/core/strip/DeEsserCore.h#L374) · [Common](../src/core/Common.h#L27)

試作用ディレクトリでCMakeを介さず、次のコマンドで実行した。

```sh
c++ -std=c++20 -O3 -DNDEBUG -ffp-contract=off -arch arm64 tests/test_core.cpp -o test_core-arm64
./test_core-arm64
c++ -std=c++20 -O3 -DNDEBUG -ffp-contract=off -arch x86_64 tests/test_core.cpp -o test_core-x86_64
./test_core-x86_64
```

`--hash` の出力は両アーキテクチャで異なった。44.1 kHzではarm64が `07d4eb8e665ca806`、x86_64が `d16cdd14d428ce70` だった。実機の入出力、OBSへの出力と映像同期、Windowsでのビルド、Linuxでのビルド・実行は未確認。

## 機能別の移植方針

| 機能 | macOS | Linux |
| --- | --- | --- |
| マイク・モニター出力 | 同梱JUCEのCoreAudioデバイスを使う。チャンネル選択とデバイス変更後の復帰を確認する。 | 同梱JUCEのALSA・JACKが候補。通常入出力に使うバックエンドとPipeWire上のルーティングを実機で比較する。 [JUCEのデバイス登録](../external/JUCE/modules/juce_audio_devices/audio_io/juce_AudioDeviceManager.cpp#L336) · [PipeWireのJACK互換](https://docs.pipewire.org/page_man_pw-jack_1.html) |
| システム音・アプリ別の取り込み | Core Audio tapsを第一候補とする。プロセスの包含・除外が可能で、システム音声の許可と `NSAudioCaptureUsageDescription` が必要。APIの導入版はmacOS 14.2。ScreenCaptureKitでも音声を取得できる。 [AppleのCore Audio tapsサンプル](https://developer.apple.com/documentation/coreaudio/capturing-system-audio-with-core-audio-taps) · [ScreenCaptureKit](https://developer.apple.com/documentation/screencapturekit/scstreamconfiguration/capturesaudio) | PipeWireのsink monitorやアプリの出力ノードが候補。ノードの再接続、WirePlumberの接続ポリシー、ミキサー自身の出力除外を確認する。 [PipeWireのLoopback](https://docs.pipewire.org/page_module_loopback.html) · [PipeWire Streams](https://docs.pipewire.org/page_streams.html) · [WirePlumberの接続ポリシー](https://pipewire.pages.freedesktop.org/wireplumber/policies/linking.html) |
| 通話アプリ向けマイク | 最初の検証はBlackHoleなどの既存のループバックデバイスで行える。自前の仮想入力にはAudio Server Driver Plug-inが候補。 [BlackHole](https://github.com/ExistentialAudio/BlackHole) · [Appleの仮想デバイス例](https://developer.apple.com/documentation/coreaudio/creating-an-audio-server-driver-plug-in) | PipeWireに `Audio/Source` を公開し、通話アプリから選べるか確認する。 [PipeWireの仮想ソース例](https://docs.pipewire.org/page_module_loopback.html) |

原版は [PcCapture](../src/app/PcCapture.h) と [PcApps](../src/app/PcApps.h) がWASAPIの再生先やプロセスツリーを扱う。移植時は、実機の抜き差し、アプリ再起動、出力先の切り替え、入出力のクロック差、自己出力の再取り込みを確認する。Windowsの [MicRelay](../src/micrelay/MicRelayApo.cpp#L1) は物理マイクに付けるAPOで、本体から音声が来なくなると元のマイク音を通す。仮想入力で同じ体験を実現するには、本体停止時の音声経路まで設計する必要がある。

### OBSへの出力と時刻同期

`ObsSender` はPCMを共有リングバッファへ書き、世代番号、基準フレーム、QPC時刻と映像同期の補正値を保持する。OBS側はWindowsのファイルマッピングとイベントを開き、基準時刻を `os_gettime_ns()` の時刻系に変換して `obs_source_output_audio()` に渡す。 [ObsSender](../src/core/ObsSender.h) · [共有ヘッダー](../src/shared/unleashing_shared.h) · [SharedMapping](../src/app/SharedMapping.h) · [OBSプラグイン](../src/obs-plugin/unleashing-obs.cpp#L270)

macOS・Linuxでは `shm_open` と `mmap` が候補。書き手が読み手を待たないようにし、共有ヘッダーのレイアウトとatomicのプロセス間動作を各CPUで確認する。同梱libobs 32.0.0の `os_gettime_ns()` は、macOSで `CLOCK_UPTIME_RAW`、Linuxで `CLOCK_MONOTONIC` を使う。デバイスから得たタイムスタンプはOBSが使う時刻系との対応を取る。レート変更、本体やOBSの再起動、複数ソース、読み遅れを実際の録画で確認する。 [libobsのmacOS実装](../external/obs-studio/libobs/util/platform-cocoa.m#L41) · [Linux実装](../external/obs-studio/libobs/util/platform-nix.c#L220) · [C++のlock-free規定](https://eel.is/c++draft/atomics.lockfree)

プラグインはOBSの公式テンプレートを参考に、対象OBSとCPUに合うmacOSの `.plugin` バンドルとLinuxの共有ライブラリをビルドする。LinuxのネイティブパッケージとFlatpakでは、プラグインの配置とIPCの可視性をそれぞれ検証する。 [OBS公式テンプレート](https://github.com/obsproject/obs-plugintemplate) · [OBSのプラグイン配置](https://obsproject.com/kb/plugins-guide)

### プラグイン・メディア・デスクトップ機能

- **VST**。移植先のOS・CPU向けVST3を優先する。原版のVST2判定は `.dll`、VST3の更新検出は `Contents/x86_64-win` に依存する。探索、子プロセスでのスキャン、エディター開閉、プリセット復元を確認する。macOSでは本体の署名・公証と第三者製VST3の読み込みをセットで検証する。 [PluginHost](../src/app/PluginHost.h#L35) · [VST3の更新検出](../src/app/PluginHost.h#L681) · [AppleのLibrary Validation](https://developer.apple.com/documentation/BundleResources/Entitlements/com.apple.security.cs.disable-library-validation)
- **BGM・パッド・録音**。JUCEで読むWAV、AIFF、FLAC、Ogg Vorbis、Opus、MP3を出発点にする。Media Foundationに依存するM4A・AACはmacOSのAudio Toolboxなど、OSごとのデコーダーを検討する。WAV録音と異常終了後の復旧も確認する。 [BgmReader](../src/app/BgmReader.h#L34) · [TapeMachine](../src/app/TapeMachine.h)
- **デスクトップ機能**。Windows固有の設定保存先、タイトルバー、ログイン時起動、グローバルキーをOSごとに実装する。Linuxでは利用するデスクトップ上でトレイ表示とWaylandのショートカットを確認する。 [AppFiles](../src/app/AppFiles.h) · [StartupShortcut](../src/app/StartupShortcut.h) · [KeyHook](../src/app/KeyHook.h) · [GlobalShortcutsポータル](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.GlobalShortcuts.html)

## 実装と検証の順序

1. ルートCMakeのコンパイラ設定と上記2点を整え、macOS・Linuxのコアテストを再現できるようにする。
2. JUCEの画面とDSPを接続し、マイク入力からモニター出力までを実機で通す。バッファサイズとレートを変え、遅延、処理時間、音切れ、デバイスの再接続を測る。
3. OBS出力を移し、長時間録画で映像との同期を測る。システム音・アプリ別キャプチャ、仮想マイク、VST3は個別に実機で検証する。対応OSの下限や配布形態はこの結果をもとに決める。

## 取り込み元

[BOOTH配布物](https://booth.pm/ja/items/9196931) の `Unleashing-1.00-source.zip` を使用した。SHA-256は `6f30aea967b33c44b7c27e9c5b9efedcd3f2f30780a39b07e4bb25e078e82226`。ZIP内の4,197ファイルをすべて配置し、4,177ファイルがバイト単位で一致した。残りの20ファイルは `source/` から `src/` への移動に伴って、スクリプト・テスト・ツールのパス参照を更新した。実行ファイルやDLL、外側の配布ZIPとPDFはソース取り込みの対象外とした。

同梱されたJUCE 9.0.5、FSTおよびlibobsヘッダーは `external/` に収録した。原版通知には本体のAGPLv3、ASIO部分のGPLv3、OBSプラグインのGPLv2以降が記載されている。JUCEのASIOリセットとVST3エディター破棄には原版による変更がある。 [原版の通知](../licenses/NOTICE.txt) · [原版のビルド手順](../BUILD.txt) · [FSTの出所と変更](../external/FST/SOURCE.txt)

原版の `make-dist.ps1` は開発元の配布手順も含み、マニュアルのビルド出力、`docs/zip-root/`、`docs/build-notes.txt` など、ソースZIPに入っていないファイルを参照する。Windowsでの確認には、まず `BUILD.txt` の個別ビルド手順を使う。 [配布スクリプト](../scripts/make-dist.ps1)
