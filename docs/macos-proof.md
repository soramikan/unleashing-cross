# macOS実証版

既存のミキサー画面とDSPを使い、CoreAudio経由でマイクからヘッドホンに音を返す。Bundle IDは `io.github.soramikan.unleashing-cross`。起動時とデバイスを開き直した直後は、モニターをミュートする。

## ビルドとコアテスト

リポジトリのルートで実行する。Apple Silicon Mac、Xcode、CMake、Ninjaを使用する。

```sh
cmake -S src/app -B build/macos-app -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build/macos-app --target UnleashingCross
cmake -S . -B build/macos-core -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/macos-core
ctest --test-dir build/macos-core --output-on-failure
```

アプリは `build/macos-app/macos/UnleashingCross_artefacts/Release/Unleashing Cross.app` に生成される。Ninjaで作ったローカル検証用のアプリには、ビルド時にアドホック署名が付く。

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

## 実機検証結果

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
