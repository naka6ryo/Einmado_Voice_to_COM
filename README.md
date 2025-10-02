# Bluetooth to USB Audio Bridge (ESP32 Core2 / ESP32-S3)

このプロジェクトは、Bluetooth マイク付きイヤホンの音声を PC へブリッジするためのシステムです。

- 現在のハード構成: M5Stack Core2（SoC: ESP32）
- 重要: ESP32（初代）は USB デバイス機能を持たないため、TinyUSB による USB Audio Class (UAC) マイクとしての動作はできません。
  - 本プロジェクトの「USB Audio Handler」は、Core2 ではプレースホルダー（動作ログのみ）になっています。
  - UAC マイクとして PC に認識させるには、ESP32-S3（または ESP32-S2/ESP32-P4）のような USB デバイス内蔵 SoC へ移行が必要です。
  - あるいは代替として、Core2→PC へシリアル/ネットワークで PCM を送って、PC 側ヘルパーが仮想マイクへ流す方式も選べます。

## システム概要

```
Bluetoothマイク付きイヤホン → [Bluetooth HFP] → ESP32/ESP32-S3 → [USB/UART/Wi‑Fi] → PC
                                   ↓
                               音声処理・変換
```

## 主な機能

- **Bluetooth HFP (Hands-Free Profile)**: マイク付きイヤホンからの音声受信
- **USB Audio Class Device**: PC に音声入力デバイスとして認識（ESP32-S3 など USB デバイス内蔵 SoC で対応）
- **リアルタイム音声処理**: ノイズリダクション、自動ゲイン制御
- **複数デバイス対応**: 2 台同時に無線マイクとして使用可能
- **ステータス監視**: 接続状態とパフォーマンスの監視

## ハードウェア要件

選択肢 A（推奨: ネイティブ UAC マイク）

- ESP32-S3 搭載デバイス（例: M5Stack CoreS3, ESP32-S3-DevKitC 等）
- Bluetooth マイク付きイヤホン/ヘッドセット
- USB ケーブル（デバイスに応じた規格）

選択肢 B（現行 Core2 のまま: ホストブリッジ方式）

- M5Stack Core2（ESP32）
- Bluetooth マイク付きイヤホン/ヘッドセット
- PC 側に仮想マイク（VB‑CABLE 等）＋ヘルパーアプリ（Core2→PC の PCM をルーティング）

## ソフトウェア要件

- ESP-IDF v5 以降（本リポジトリでは v5.4）
- ESP-ADF (ESP Audio Development Framework)

## セットアップ手順

### 1. 環境準備

```bash
# ESP-IDFのインストール (既存の場合はスキップ)
git clone --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh
source ./export.sh

# ESP-ADFのインストール
git clone --recursive https://github.com/espressif/esp-adf.git
export ADF_PATH=$PWD/esp-adf
```

### 2. プロジェクトビルド

- ESP32-S3 の場合（UAC マイク）

```bash
cd bluetooth_to_usb_bridge
idf.py set-target esp32s3
idf.py menuconfig  # TinyUSB/USB Audio を有効化
idf.py build
```

- M5Stack Core2（ESP32）の場合（ホストブリッジ準備・現在は USB プレースホルダー）

```bash
cd bluetooth_to_usb_bridge
idf.py set-target esp32
idf.py build
```

### 3. フラッシュとモニタリング

```bash
idf.py flash monitor
```

## 使用方法

### 1. デバイス起動

- ESP32-S3 を PC に USB 接続
- デバイスが起動し、Bluetooth 検出可能状態になります

### 2. Bluetooth ペアリング

- Bluetooth マイク付きイヤホンをペアリングモードにする
- ESP32-S3 と自動的にペアリングされます
- デバイス名: "ESP32_BT_Audio_Bridge"

### 3. PC 側設定

- ESP32-S3 の場合: USB で接続されたデバイスが「マイク（UAC）」として認識されます
- Core2（ESP32）の場合: 現状は UAC マイクにはなりません。ホストブリッジ方式を選ぶ場合は、
  - Core2→PC の PCM 受け取りヘルパー（今後提供予定）を使う
  - VB‑CABLE などの仮想マイクへルーティング

### 3.1 Core2（ESP32）向け: UART0 でのPCMストリーム受信

Core2 構成では、USB‑UART 経由の COM ポートに 16 kHz/16-bit/モノラル PCM をストリーミングします（デフォルトは COM7/COM4 など環境依存）。

- デフォルト UART/ピン: UART0 TX=GPIO1（オンボード USB‑UART に配線済み）
- 既定ボーレート: 921600 bps（`main.c` の `UART_STREAM_BAUD` で変更可）
- コンソールログ: バイナリ混入を避けるため、起動直後に全ログ出力を無効化しています
  - `esp_log_level_set("*", ESP_LOG_NONE);`
- フレーミング形式（1フレーム = ヘッダー4バイト + ペイロードNバイト）
  1. 固定ヘッダー: 0xAA 0x55
  2. 長さ: N のリトルエンディアン 16-bit（下位→上位）
  3. ペイロード: PCM リトルエンディアン 16-bit サンプル列（モノラル）

例: 長さ 0x0040 (=64) のフレーム先頭は `AA 55 40 00 ...` となり、続く 64 バイトが PCM データです。

受信側（PC）では、次のロジックで復元できます。

1) 入力ストリームから `0xAA 0x55` を探索（同期）
2) 続く 2 バイトを LE16 として N を取得
3) N バイトを読み出して 16-bit PCM（LE）として扱う（16 kHz, mono）
4) 繰り返し

補足:

- フレームは時間スタンプを含みません。リアルタイム再生の場合はサンプル数で駆動してください。
- 受信側が取りこぼした場合でも、次の `0xAA 0x55` を再探索すれば再同期可能です。
- 送信は TX のみ（RX 未使用）で、UART ドライバは送信専用に最小構成で初期化しています（`main/pcm_uart_stream.c`）。

### 4. 音声ブリッジ開始

- Bluetooth イヤホンのマイクが接続されると自動的に音声転送が開始
- PC のアプリケーションでマイク入力として使用可能

### 5. デュアルチップ（ESP32→ESP32-S3）I2S 連携について

本プロジェクトでは、Core2（ESP32）側で受け取った音声を I2S TX で外部へミラー出力できます。これにより、ESP32-S3 側で I2S IN を受け、USB UAC マイクとして PC に提示する構成（推奨: ESP32-S3 が USB デバイス）を実現できます。

- デフォルトのオーディオ形式: 16 kHz / 16-bit / モノラル（HFP WBS mSBC の実効 PCM）
- デフォルト I2S ピン（Core2 側; 変更可能）:
  - BCK: GPIO 26
  - WS/LRCK: GPIO 25
  - DATA OUT: GPIO 22
- 有効化方法（main.c の簡易パス）:
  - `#define ENABLE_I2S_MIRROR 1`
  - 必要に応じて `I2S_BCK_IO`/`I2S_WS_IO`/`I2S_DOUT_IO` を配線に合わせて変更
- 代替（audio_bridge パス）:
  - `audio_bridge_config_t` の `mirror_to_i2s = true` を指定して `audio_bridge_init()` を使用

注意:

- ログに `AUDIO_CONNECTED_MSBC` が表示され、統計で `rate≈32000 B/s (~16000 Hz)` と出ている場合、コールバックで既に PCM 16 kHz/16-bit が届いています（追加デコード不要）。
- ヘッドセットが CVSD（8 kHz）になる場合があります。その際は 8 kHz PCM になります。S3 側で 8 kHz をそのまま UAC に出すか、必要であればサンプリングレート変換をご検討ください。

## ステータス表示

LCD/LED と（S3 構成時の）シリアルモニターで以下の情報を確認できます：

- **接続状態**: Bluetooth, USB, ブリッジの状態
- **音声統計**: 処理されたサンプル数、バッファエラー
- **システム情報**: メモリ使用量、動作時間

## 設定オプション

`main.c`で以下の設定を変更可能：

```c
#define AUDIO_SAMPLE_RATE         16000  // サンプルレート (8000, 16000, 48000)
#define AUDIO_CHANNELS           1       // チャンネル数 (1: モノラル, 2: ステレオ)
#define AUDIO_BITS_PER_SAMPLE    16      // ビット深度 (16, 24)
```

`audio_bridge.c`で音声処理設定：

```c
audio_bridge_config_t bridge_config = {
    .enable_noise_reduction = true,      // ノイズリダクション
    .enable_echo_cancellation = false,   // エコーキャンセレーション
};
```

## トラブルシューティング

### Bluetooth デバイスが見つからない

- イヤホンがペアリングモードになっているか確認
- ESP32-S3 を再起動してみる
- PIN コード: `0000` (デフォルト)

### PC でマイクデバイスが認識されない

- USB ケーブルの接続を確認
- PC のデバイスマネージャーで「オーディオ入力」を確認
- ESP32-S3 を再起動してみる

### 音声が聞こえない/途切れる

- Bluetooth の接続距離を短くする
- PC の音声レベルを調整
- シリアルモニターでバッファエラーを確認

### メモリ不足エラー

- `menuconfig`で SPIRAM 設定を確認
- 不要な機能を無効化

## ファイル構成

```
bluetooth_to_usb_bridge/
├── CMakeLists.txt              # プロジェクト設定
├── sdkconfig.defaults          # ESP32-S3設定
├── README.md                   # このファイル
└── main/
    ├── CMakeLists.txt          # メインコンポーネント設定
    ├── main.c                  # メイン制御ロジック
    ├── bluetooth_hfp_handler.h # Bluetooth HFPヘッダー
    ├── bluetooth_hfp_handler.c # Bluetooth HFP実装
    ├── usb_audio_handler.h     # USB Audioヘッダー
    ├── usb_audio_handler.c     # USB Audio実装（ESP32-S3で使用）
    ├── usb_audio_handler_simple.c # Core2(ESP32)向けプレースホルダー実装
    ├── audio_bridge.h          # 音声ブリッジヘッダー
    ├── audio_bridge.c          # 音声ブリッジ実装
    └── tusb_config.h           # TinyUSB設定
```

## API 仕様

### Bluetooth HFP Handler

- `hfp_handler_init()`: HFP ハンドラー初期化
- `hfp_handler_start()`: Bluetooth 検出開始
- `hfp_handler_get_state()`: 接続状態取得

### USB Audio Handler

- `usb_audio_init()`: USB Audio デバイス初期化
- `usb_audio_write()`: 音声データ送信
- `usb_audio_get_state()`: USB 状態取得

### Audio Bridge

- `audio_bridge_init()`: 音声ブリッジ初期化
- `audio_bridge_start()`: ブリッジ開始
- `audio_bridge_get_stats()`: 統計情報取得

## 技術仕様

- **サンプルレート**: 16 kHz (変更可能)
- **チャンネル**: モノラル (変更可能)
- **ビット深度**: 16-bit (変更可能)
- **遅延**: 約 20-50ms (Bluetooth + 処理 + USB)
- **対応コーデック**: CVSD, mSBC (Wide Band Speech)
  - 本構成ではコールバックに到達する時点で PCM（特に WBS では 16 kHz/16-bit/mono）になっているため、I2S/USB にそのまま出力可能です。

### UART PCM ストリーム詳細（Core2 構成）

- ポート: UART0（TX=GPIO1 → USB‑UART → COM ポート）
- 既定ボーレート: 921600 bps（変更可）
- 形式: 0xAA 0x55 + N(LE16) + PCM[N]
- PCM: 16 kHz / 16-bit / mono / Little‑Endian
- ログ出力: 送出ラインとの混在を避けるため原則無効（必要時は `ESP_LOG_*` を限定的に有効化）

## 重要な注意

- M5Stack Core2（ESP32）では、USB デバイス機能がないため、本プロジェクトの USB マイク動作はプレースホルダーです。
- ネイティブな USB マイクとして PC に認識させたい場合は、ESP32-S3 系デバイスへ移行してください。

## ライセンス

このプロジェクトは Apache License 2.0 の下で公開されています。

## 貢献

バグ報告や機能改善の提案は、GitHub の Issue または Pull Request でお願いします。

## 参考資料

- [ESP-IDF Programming Guide](https://docs.espressif.com/projects/esp-idf/en/latest/)
- [ESP-ADF Programming Guide](https://docs.espressif.com/projects/esp-adf/en/latest/)
- [TinyUSB Documentation](https://docs.tinyusb.org/)
- [Bluetooth HFP Specification](https://www.bluetooth.com/specifications/specs/hands-free-profile-1-8/)
