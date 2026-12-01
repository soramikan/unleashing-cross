# macOSからOBSへ音を送る

OBS Studioのシーンで音声ソース **Unleashing** を追加すると、Unleashing Crossの「配信の音」が入る。マイク、PC音、アプリのトラック、BGM、効果音をミキサーで調整し、マスターフェーダーとミュートを通った音をOBSへ送る。

## ビルドとインストール

Apple Silicon、Xcode、CMake、Ninjaを使う。OBSアプリを `/Applications/OBS.app` に置く。別の場所にある場合は、プラグインの構成時に `-DUNL_OBS_APP=/path/to/OBS.app` を指定する。本体とプラグインのビルド対象はmacOS 13.0以降。PC音の取り込みにはmacOS 14.2以降が必要。

```sh
cmake -S src/app -B build/macos-app -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build/macos-app --target UnleashingCross

cmake -S src/obs-plugin -B build/macos-obs -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build/macos-obs --target package_obs_macos
```

CMakeはMikanboxチーム `P3V2JS8K3N` のApple Development証明書で本体とプラグインに署名する。プラグインは同梱libobs 32.0.0の公開ヘッダーでビルドする。環境にSIMDeのヘッダーがなければ、CMakeがSHA-256を照合してv0.8.2を取得する。手元のヘッダーを使うには `-DUNL_SIMDE_INCLUDE_DIR=/path/to/simde-root` を指定する。

OBSを終了してから、プラグインをインストールする。ZIPから入れる場合は展開した `unleashing-obs.plugin` をスクリプトへ渡す。今回のZIPはApple Development署名済み。一般配布用のDeveloper ID署名と公証は未実施。

```sh
scripts/install-obs-plugin-macos.sh build/macos-obs/unleashing-obs.plugin
```

既定のインストール先は `~/Library/Application Support/obs-studio/plugins/unleashing-obs.plugin`。ほかのプラグインと既存のシーン設定は更新対象に含めない。 [OBSのプラグイン配置](https://obsproject.com/kb/plugins-guide)

## シーンに音声ソースを追加する

1. Unleashing Crossを起動し、マイク入力とステレオ出力があるCoreAudioデバイスを選ぶ。
2. OBSを起動し、使うシーンの **ソース** から **Unleashing** を追加する。別のシーンでも使うときは既存ソースを追加する。
3. Unleashing Crossの「配信の音」が **OBS 接続中** になり、OBSの音声ミキサーに信号が入ることを確認する。ヘッドホンのモニターは必要な場合にオンにする。
4. OBSで同じマイクやデスクトップ音も取り込んでいる場合は、重複する方をミュートする。Unleashing CrossでPC音を取り込んでいる間は、同じ出力へのOBSの音声モニタリングで音が戻る場合がある。

ミキサーもOBSもどちらを先に起動してもよい。送信側の停止中やソースが使われていないシーンでは無音になり、再開後は最新の位置から受信する。書き込みは同時に1インスタンス。複数のミキサーを起動した場合、先に共有メモリを開いたインスタンスが送信を担当する。

別の設定フォルダで起動する `--data` の確認用インスタンスから送信する場合は `--obs` も指定する。ヘッドホン出力を「なし」に設定しても、選択済みのCoreAudioデバイスでミックスを続け、OBS送信と録音を使える。

## 時刻と接続診断

CoreAudioの出力タイムスタンプからドライバー報告の出力遅延を引き、コールバック時刻の見積もりを作る。送信側は既存の `ObsSender` で機材クロックとホストクロックの差を吸収する。OBS側は同じ `CLOCK_UPTIME_RAW` の時刻系で、マイク入力とDSPの遅延に相当する分をPCMの時刻から引く。カメラ側の固有遅延はOBSの設定や実機測定で調整する。

OBSの固定バッファや小さい音声バッファで補正しきれない場合は、ミキサーに残る遅れを表示する。設定の **詳しい情報** ではOBS接続状態、同期補正、読み遅れを確認できる。 `--audio-report` では `obsConnected`、`obsSyncMs`、`obsGeneration`、`obsFrames`、`obsOverruns` を出力する。

IPCは同じmacOSユーザーが開ける一時ディレクトリにあり、音声は最大2秒分のPCMリングを循環する。一時領域にリングの直近データが残ることがある。受信側は稼働中の送信側を確認してから読み、接続し直した後に古い音を流さない。試験で別の接続を使う場合は、両プロセスに同じ `UNLEASHING_OBS_IPC_DIR` を設定し、本人だけがアクセスできる既存ディレクトリを指定する。

## 録画試験を再現する

試験プログラムはインストール済みOBSのlibobsとエンコーダーを使う。実音声の代わりに、共通のホスト時刻から点滅映像と短いトーンを生成する。録画中に48 kHzから44.1 kHzへ送信を入れ替え、ソースがあるシーンとないシーンを切り替える。既存のOBSプロファイルとプラグインには書き込まない。

```sh
cmake -S src/obs-plugin -B build/macos-obs -DUNL_MACOS_OBS_TESTS=ON
cmake --build build/macos-obs --target test_macos_recording unleashing-obs
run_dir=$(mktemp -d "${TMPDIR:-/tmp}/unleashing-obs-test.XXXXXX")
build/macos-obs/test_macos_recording /Applications/OBS.app \
  "$PWD/build/macos-obs/unleashing-obs.plugin" "$run_dir/recording" 14
python3 tests/obs/analyze_macos_recording.py "$run_dir/recording/proof.mkv"
```

解析にはFFmpegとffprobeが必要。末尾の録画秒数を `610` にすると長時間試験になる。固定バッファの検証は `UNL_OBS_PROOF_FIXED_BUFFER=1`、共有ファイルを作り直したときの再マップ検証は `UNL_OBS_PROOF_REPLACE_MAPPING=1` を付けて実行する。

マスター処理の遅延を95 msにする場合は `UNL_OBS_PROOF_LATENCY_MS=95` を付ける。固定バッファと組み合わせた試験では補正上限が0になるため、解析に `--max-offset-ms 125 --min-median-ms 65` を指定して、遅れが残ることを確認する。

## 検証結果

Mac mini上のMikanbox署名版を、隔離した設定で実際のOBS Studioに読み込ませた。OBSを先に起動し、選択したアプリのテスト音を録画した。ミキサーを先に再起動した場合と、OBSを先に再起動した場合の両方で音が復帰した。録画を停止した後、ミキサーが送信を続けていてもOBSは終了コード0で終了した。

| 対象 | 確認結果 |
| --- | --- |
| OBS Studio 32.0.0、UR-22C（48 kHz・128フレーム） | 録画から713、989、1201 Hzの各テスト音を検出。録画停止と再起動を確認。 |
| OBS Studio 33.0.1、BlackHole 2ch | 同じ3つのテスト音、双方向の再起動、録画停止後の正常終了を確認。 |
| libobs 32.0.0と33.0.1の録画試験 | 48 kHzから44.1 kHzへの再接続、シーン切り替え、停止中の無音、共有ファイル再作成後の再接続を確認。 |
| libobs 33.0.1で95 msのDSP遅延を加えた比較 | 動的バッファでは録画内の音声と映像の差の絶対値が最大6.15 ms。固定バッファでは補正上限が0になり、音声は中央値で90.02 ms遅れた。60 fpsの合成映像で測定。 |
| libobs 33.0.1での610.111秒録画 | 再起動とシーン切り替えによる無音を除き、606個の音声マーカーを検出。リングの読み取り超過は0。音声と映像の差の絶対値は95パーセンタイル12.21 ms、最大61.88 ms。 |
| 回帰試験 | コア1,138項目、`test_mic_monitor`、VST2・VST3・AUv2を含むmacOS統合89項目が合格。 |

長時間録画と並行して別の録画試験やビルドを実行した。約152秒で映像マーカーが50 ms後ろへずれ、45 msの判定を1回超えた。約200秒で音声マーカーの位置が21.33 ms後ろへ移った。長時間ランで使った旧試験プログラムは、録画確定後の試験用シーン解放で異常終了した。現行の試験プログラムはシーンを先に解放し、両バージョンの短時間録画で終了コード0を確認した。

実カメラ固有の遅延測定、配信先サービスへの送信、Windowsの実機ビルドは未検証。
