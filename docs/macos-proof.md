# macOS実証版

既存のミキサー画面と DSP を使い、CoreAudio 経由でマイクからヘッドホンに音を返す。Bundle ID は `io.github.soramikan.unleashing-cross`。起動時とデバイスを開き直した直後はモニターをミュートする。現在の機能は [原版との比較](macos-feature-audit.md) を参照。OBSソースの導入と録画試験は [macOSのOBS連携](macos-obs.md) を参照。

## ビルドとコアテスト

リポジトリのルートで実行する。Apple Silicon Mac、Xcode、CMake、Ninjaを使用する。

```sh
cmake -S src/app -B build/macos-app -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build/macos-app --target UnleashingCross
cmake -S . -B build/macos-core -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/macos-core
ctest --test-dir build/macos-core --output-on-failure
```

アプリは `build/macos-app/macos/UnleashingCross_artefacts/Release/Unleashing Cross.app` に生成される。CMake はキーチェーンから Mikanbox（Team ID `P3V2JS8K3N`）の有効な Apple Development 署名 ID を選び、リソースを含むバンドルに署名する。同じチームの有効な証明書が複数ある場合は `-DUNL_MACOS_SIGN_IDENTITY=<SHA-1>` で選ぶ。チーム証明書を持たない環境での検証には `-DUNL_MACOS_SIGN_IDENTITY=-` でアドホック署名を選べる。

macOS はアプリの指定要件（Designated Requirement）でマイク許可を引き継ぐ。Mini ではコードハッシュの異なる 2 ビルドで Bundle ID と指定要件が一致し、再ビルド後に追加の許可操作なしでマイク入力を開けた。 [Apple の署名要件の解説](https://developer.apple.com/documentation/technotes/tn3127-inside-code-signing-requirements/)

## UR-22Cでの操作

1. UR-22Cにマイクとヘッドホンを接続する。本体の `MIX` を `DAW` 側いっぱいに回すと、ヘッドホンはアプリからの返り音を再生する。 [Steinbergの取扱説明書](https://download.steinberg.net/downloads_hardware/UR-C/Manuals/UR22C_Operation_Manual_Japanese.pdf#page=4)
2. アプリ上段で `Steinberg UR22C DAW` を選ぶ。macOSのダイアログが出たらマイクへのアクセスを許可する。対応する機材では128フレームを優先する。
3. 左のマイク欄で、実際につないだ入力チャンネルを選ぶ。入力メーターが動くことを確認する。
4. 右の「モニター」欄で「配信の音」の「VST 後」をオンにする。マイクのフェーダーとミュートの効果をヘッドホンで確認する。

## 計測

`test_mic_monitor` はアプリと同じ `MicMonitor` に、48 kHzの1 kHzトーンと単発インパルスを入力する。トーンで起動時とデバイス再準備後の無音、フェーダー半減、ミュートと解除を検証する。インパルスでは、128フレームの設定でも残響や重複した出力が生じないことを確認する。

連続運転の確認では、アプリを終了した状態から `--audio-report` を指定して起動できる。1秒ごとに選択した機材とチャンネル、フレーム数、CoreAudioのオーバーロード回数、入出力ピークなどの診断値をJSON Linesで指定ファイルに追記する。コールバックに渡される出力タイムスタンプも照合し、前のブロックの長さから半ブロックを超えて外れた場合や逆行した場合を数える。

```sh
app="$PWD/build/macos-app/macos/UnleashingCross_artefacts/Release/Unleashing Cross.app"
open "$app" --args --audio-report "$PWD/build/ur22c-audio.jsonl"
```

## 初期の実証結果

Apple M4のMac mini（macOS 27.2.1）で、`Steinberg UR22C DAW` の `UR22C Input 1` からマイクを取り込み、配信の音のモニターをUR-22Cのヘッドホンへ返した。画面のマイクとマスターのメーターに信号が出ることを確認した。

512フレームの試作では、ヘッドホンの返り音に硬い響きがあるとの報告があった。`MIX` を `DAW` 側いっぱいにした状態でアプリのモニターを切ると、返り音は消えた。同じDSP設定での単発インパルスには、1 ms後の単一のピークが出た。128フレームに切り替えると、ドライバー報告の入出力遅延の合計は25.1 msから9.1 msに減り、聴感でも改善を確認した。

| 項目 | 128フレームでの結果 |
| --- | --- |
| サンプルレート | 48,000 Hz |
| 連続モニター | 600.641秒 |
| 処理フレーム / タイムスタンプ付きコールバック | 28,830,720 / 225,240 |
| 出力タイムスタンプの不連続 / デバイスエラー / 無効ブロック | 0 / 0 / 0 |
| CoreAudioオーバーロード回数 | 同梱JUCEが取得不可（`-1`）を返した |

連続性は10分間の診断値で、音色は試聴で確認した。入力ピークがフルスケールに達した計測区間が2回あった。Windows版のビルド、OBSとの同期、Linuxでの動作は未検証。

コアの既存テスト1,138項目と `test_mic_monitor` が合格した。合成トーンのフェーダー半減は −6.021 dB、起動時・ミュート時・再準備直後のモニター出力はゼロ。128フレームのインパルス応答は左右とも単一のピークだった。


## OBS 対応前の追加検証

コアの既存 1,138 項目と `test_mic_monitor` を再実行し、全件合格した。アプリと同じ CoreAudio コールバックに合成信号を渡す統合試験は、実機の入出力を開かずに実行できる。

```sh
cmake -S src/app -B build/macos-app -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 -DUNL_MACOS_TESTS=ON
cmake --build build/macos-app --target UnleashingCross test_macos_mixer
ctest --test-dir build/macos-app --output-on-failure
# 製品版の arm64 アプリで子プロセス検索と VST3 のロードを試す場合
UNL_TEST_VST3="$HOME/Library/Audio/Plug-Ins/VST3/Cepstrix.vst3" \
  ctest --test-dir build/macos-app --output-on-failure
```

初回の統合試験では、Mini で Cepstrix を含む 48 項目が合格した。

| 対応項目 | 検証と結果 |
| --- | --- |
| マイク・マスターのフェーダー、ミュート、モニター | `test_mic_monitor` でマイク半減 −6.021 dB、起動・ミュート・再準備直後の無音、インパルス応答の単一ピーク。統合試験でもマスターロック解除と半減 −6.021 dB |
| 追加トラックと入出力 | 合成入力で 4 種類の追加、BGM 1 列制限、別入力の接続・切断、VST 処理チェーンなし／ありのセンド、左右別モードを確認。仮想の 4 出力バッファでマスター／声だけの追加出力とポート無効時の無音を確認 |
| 内蔵エフェクト | マイクのリバーブ、マイクとマスターのリミッターを画面部品のクリックで切り替え、DSP のパラメーターが変化。PC 音 EQ は無効表示でクリック後も OFF。アプリ音声の追加も無効。DSP 自体はコア試験で確認 |
| BGM、効果音、メディア | 生成 WAV を BGM と効果音に入れ、マスターのモニターに信号が到達。CoreAudio で M4A と ADTS の AAC-LC を開き、PCM を読み出せた |
| 録音 | 合成入力で開始・停止・シーク・モニター再生。書き出したステレオ WAV は 48 kHz、14,464 フレームで、マスターの信号を含む |
| 設定、セーブ、スキン | 設定画面を開き、名前付き保存・切替・改名・削除、バックアップの書き出し・取り込み、同梱スキンの取り込みと削除を確認。再起動で言語・倍率・スキン・トラック・マスターロックが復元された |
| VST3 | arm64 アプリの子プロセスで Cepstrix を検出。ミキサーへ追加、処理コールバックの実行、バイパス、セッション再読み込みを確認。Mini の検索結果は 22 エフェクト |
| arm64 ビルド | Apple Clang／Ninja の Release ビルドに成功。`file` で arm64、`codesign --verify --strict` で署名を確認。署名チームは Mikanbox、バンドルにライセンス 13 ファイルを収録 |
| Windows | Windows 側の CMake、ライブラリ定義と配布スクリプトの経路は維持。共有コードの Windows 分岐を差分で確認。Windows 実機でのビルドは未実施 |

### UR-22C と合成試験の範囲

最終版を隔離データフォルダーで起動し、`Steinberg UR22C DAW` の `UR22C Input 1` を 48 kHz・128 フレームで開いた。モニターをオンにする前に入力信号と出力ゼロを確認した。最初の Mikanbox 署名ビルドから再ビルドした際に、マイク許可は引き継がれた。

開き直した最終版の診断ログでは、97.137 秒の観測で 36,745 回のコールバックを記録した。モニター開始前の出力ピークは 0、開始後は入力ピーク 0.9093、出力ピーク 0.4417。タイムスタンプの不連続、デバイスエラー、無効ブロックは各 0。JUCE のオーバーロードカウンターは取得不可（`-1`）。利用者からマイクの返りとマスターミュートの確認報告があった。最終版のプロセスを特定できたログでは返り音までを計測し、マスターミュートの切替は合成試験で確認した。

別入力・ステレオ・左右別の機器上の切り替え、追加出力の物理端子、レート変更、抜き差し、各種メディアの試聴、マイクからの録音と再生の実機確認は対象ごとに未検証。UR-22C の `DAW` デバイスはステレオ 1 組で、追加出力を検証するにはステレオ 2 組以上を公開するデバイスが必要。サードパーティー製 VST3 のエディターと互換性は製品ごとに確認が必要。


### VST2、VST3、Audio Unit v2

各トラックの **＋ VST / AU** からエフェクトを追加する。形式は一覧の右側に表示する。**設定 → VST / AU** で VST の検索フォルダを追加したり、プラグインを調べ直したりできる。VST2 は arm64 対応の `.vst` バンドルを読み込む。Audio Unit v2 は macOS に登録されたエフェクトを検索する。 [JUCE のプラグイン検索](https://docs.juce.com/master/classjuce_1_1AudioPluginFormat.html)

Mini の Mikanbox 署名版で、Cepstrix の VST3、試験用の VST2、Apple の AULowpass を含む統合試験 64 項目が合格した。VST2 と AUv2 は製品版の子プロセス検索、ミキサーへの追加、合成信号へのエフェクト適用、バイパス、バックアップの取り込み、再起動後の設定復元を確認した。通常起動では VST2 が 1 件、VST3 が 22 件、AUv2 が 45 件登録された。件数はインストールされているプラグインと検索フォルダで変わる。

```sh
cmake -S tests/vst -B build/macos-vst2-fixture -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build/macos-vst2-fixture --target UnlTestLegacy_VST
UNL_TEST_VST2="$PWD/build/macos-vst2-fixture/UnlTestLegacy_artefacts/Release/VST/UnlTestLegacy.vst" \
UNL_TEST_VST3="$HOME/Library/Audio/Plug-Ins/VST3/Cepstrix.vst3" \
  ctest --test-dir build/macos-app --output-on-failure
```

他製品のエディターや副入力バスの動作はプラグインごとに確認が必要。AUv3 と他の OS や CPU 向け VST2 の扱いは [見送り記録](deferred-features.md) を参照。

### プラグイン探索とDock

macOS版はVST2・VST3・AUv2を、アプリ内の署名済み `Unleashing Plugin Scanner.app` で探索する。探索用ヘルパーは `LSUIElement` を設定してDockから外し、本体は通常どおり表示する。 [AppleのLSUIElement仕様](https://developer.apple.com/documentation/bundleresources/information-property-list/lsuielement)

署名済み本体のコールド起動で観測した探索子プロセス9件と、UnlTestLegacy、Cepstrix、AULowpassの個別探索をAppKitから確認した。いずれの探索プロセスも `accessory`、本体は `regular` だった。

### PC 音の取り込みとアプリ別ミキサー

macOS 14.2 以降で、マイクとステレオ出力を持つ CoreAudio デバイスを開いて使う。

1. 「PC の音」の取り込み方法で「デスクトップ音声を直接」を選ぶ。macOS の許可ダイアログが表示されたら、システムオーディオの録音を許可する。
2. 「音を入れるアプリを選択」を開く。アプリが一覧に出ていなければ、そのアプリで音を再生する。「全部の音を入れる」を外すと、チェックしたアプリだけが PC 音に入る。スライダーは Unleashing Cross 内の音量を変える。
3. アプリに個別のミュートやエフェクトを使うには、トラック追加から「アプリ」を選び、取り込み元を指定する。指定したアプリは PC 音から外れる。PC 音を「取り込まない」に切り替えても、アプリのトラックは動作する。

全体取り込みは、識別できた音声プロセスを対象にする。ミキサー自身と専用トラックへ振り分けたアプリは対象から外れる。新しいプロセスは認識後に取り込む。各アプリは元の出力先でも鳴るため、同じヘッドホンにモニターを返すと二重に聞こえる場合がある。取り込み設定、アプリの選択と音量、アプリのトラック割り当てはセーブに保持する。 [Apple の Core Audio taps](https://developer.apple.com/documentation/coreaudio/capturing-system-audio-with-core-audio-taps)

Mac mini の Mikanbox 署名版で UR-22C を 48 kHz・128 フレームで開き、440 Hz と 880 Hz の合成トーンを別々のプロセスから BlackHole 2ch へ再生した。OS の既定出力は変更せず、ヘッドホンのモニターはオフ。ピークは `--audio-report` の `pcPeak` と `appTrackPeak` で、DSP 処理前の入力を測った。

| 取り込み条件 | PC 音ピーク | アプリトラック入力ピーク |
| --- | ---: | ---: |
| 440 Hz のアプリだけ選択 | 0.100000 | 0 |
| 同じアプリのフェーダーを半分に設定 | 0.050000（−6.02 dB） | 0 |
| 両アプリを選択し、880 Hz を専用トラックに割り当て | 0.050000 | 0.200000 |
| PC 音の取り込みをオフにして、880 Hz のトラックを維持 | 0 | 0.200000 |

全体取り込みでも PC 音に信号が入った。アプリの起動と音源の再生を続けて行った試行では、計測時間内に専用トラックへ音が入らない回があった。先に UR-22C が開いたことを確認し、その後で音源を再生した再試行では、上表の専用トラック経路を確認できた。

コアの 1,138 項目、`test_mic_monitor`、VST2・VST3・AUv2 を含む macOS 統合試験 75 項目が合格した。追加した試験は、自身の除外、音量を変えたアプリの分離、アプリの選択と専用トラック、設定復元、画面の有効・無効と EQ の切り替えを確認する。Windows 実機ビルド、PC 音のヘッドホン試聴、実アプリでの長時間取り込みは未実施。残りの機能は [見送り記録](deferred-features.md) を参照。
