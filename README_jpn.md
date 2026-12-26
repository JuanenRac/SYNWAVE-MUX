<!-- =============================================================================
SYNWAVE-MUX
Copyright (C) JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
GPL-3.0-or-later - see LICENSE
============================================================================= -->

<p align="center">
  <img src="images/SYNWAVE_BANNER.svg" alt="SYNWAVE-MUX banner" width="100%">
</p>

# SYNWAVE-MUX

<p align="center">
  <a href="README.md">English</a> |
  <a href="README_spa.md">Español</a> |
  <a href="README_deu.md">Deutsch</a> |
  <a href="README_fra.md">Français</a> |
  <a href="README_ita.md">Italiano</a> |
  <b>日本語</b> |
  <a href="README_zho.md">简体中文</a> |
  <a href="README_por.md">Português</a>
</p>

**放送方式ごとの多重化を担当します。対象は FM と DAB です。**

<p align="center">
  <img src="https://img.shields.io/badge/License-GPL%203.0--or--later-D90429.svg" alt="GPL-3.0-or-later">
  <img src="https://img.shields.io/badge/Language-C%2B%2B20-5E656E.svg" alt="Language: C++20">
  <img src="https://img.shields.io/badge/Version-0.1.2-D90429.svg" alt="Version: 0.1.2">
  <img src="https://img.shields.io/badge/Maturity-functional-0B0B0D.svg" alt="Maturity: functional">
</p>

---

**現状の正直な説明:** このリポジトリは初期段階です。実装されているのは以下に挙げる内容だけで、SYNWAVE の実機で動かしたものもありません。

---

## 📋 概要

| | |
|---|---|
| バージョン | `0.1.2` |
| 成熟度 | 動作する段階 |
| 技術構成 | C++20 |
| 対象 | 演算モジュール上の Linux |
| ライセンス | GPL-3.0-or-later |
| テスト | 38 (`ctest`) |

## 📡 これは何か

放送方式ごとの多重化を担当します。対象は FM と DAB です。

SYNWAVE は、外部増幅器向けの小信号 RF 出力を持つデジタル FM（87-108 MHz）と DAB（174-230 MHz）の送信機・励振器のプロジェクトです。数値は設計目標であり、実測値ではありません。

## 🧩 アーキテクチャ

<p align="center">
  <img src="images/architecture.svg" alt="アーキテクチャ" width="100%">
</p>

SYNWAVE-ENCODER からフレームを受け取ります。FM コンポジットと RDS データは SYNWAVE-MUX が作り、DAB の OFDM は演算モジュールではなく FPGA で生成する予定です。

### 最初の実験段階の範囲

FM のみ、搬送波は 1 つ、電力増幅器なし。FM コンポジット（MPX）と RDS データは SYNWAVE-MUX が作り、SYNWAVE-ENCODER は音声とサービス信号の準備だけを行います。すべてホスト上の合成信号で動作し、SYNWAVE のハードウェア上ではまだ何も動かしていません。

### コンポジットのモデル

`MpxEncoder` は左右のサンプル 1 組につきコンポジットのサンプルを 1 つ作ります。内訳は、モノラル和、38 kHz の差信号、19 kHz のパイロット（約 9 %）、57 kHz の RDS（パイロットの 3 倍で、パイロットに同期）です。コンポジットのサンプル値 1.0 は基準偏移（最大 75 kHz）を表します。`rds.hpp` には RDS のブロック符号化、グループのスケジューラ、テストで使うデコーダーがあります。設定はすべて設定テキストから読み込みます（`docs/examples/mux.conf` を参照）。

### FM 信号エンジン

`synwave-signal-fm` は WAV ファイルを 5 ms の FM コンポジットのブロックに変換します。ソースのクロックに追従する非同期リサンプラー、プリエンファシス、15 kHz の帯域制限、パイロット、RDS を処理します。ブロックは共有メモリ領域を経て仮想クロックで動く**シミュレーション上の** FPGA に渡り、シミュレーションと明記されたファイルになります。SYNWAVE-ENCODER のマルチバンドプロセッサーを経路に組み込めます（`audio_processor`、既定はオフ）。送信は一切行いません。`docs/RUNNING.md` を参照してください。

### EDI 入力

`include/synwave/edi.hpp` は、外部のエンコーダーまたはマルチプレクサーから EDI で届く DAB+ マルチプレックスのモデルです。音声が別の場所で符号化されたマルチプレックスを SYNWAVE が送信・監視できるようにします。リーダーは厳格で、設定が許す内容と完全に一致しないフレームは、理由名（`Error`）付きで拒否され、修復は一切行いません。

- AF 層：`AF` の同期、ペイロード長、シーケンス番号、バージョンバイト（CRC フラグ、メジャー、マイナー）、ペイロード種別 `T`（TAG パケット）に続き、それ以前すべてに対する CRC-16（多項式 0x1021、初期値 0xFFFF、結果は反転）が付きます。長さは受信バイト数と完全に一致する必要があり、`require_crc` がオンの間は CRC がないフレームは拒否されます。
- TAG 項目：4 文字の名前、ビット単位の長さ（バイトの整数倍）、値からなります。最初の項目はプロトコル項目 `*ptr`（`DETI`）でなければならず、`deti` 項目は多くても 1 つ、サブチャンネル項目 `est<n>`（n は 1 から `max_sub_channels`）は重複不可、`*dmy` パディングは許可され、それ以外の名前は `allow_unknown_tags` がオンでない限り拒否されます。ペイロードサイズと項目数の上限により、フレームが際限なく大きくなることを防ぎます。
- `StreamReader` はシーケンス番号が 65536 を法として連続していることも検査します（`strict_sequence`）。欠番 1 つにつき拒否 1 回になります。
- `include/synwave/edi_synth.hpp` は合成フレーム（少数のパラメーターから作る正常なフレームと、選んだ方法で壊すための部品）と、ファズ型テスト用のシード付き乱数生成器を提供します。
- 上限値はすべて設定テキストから読み込みます（`docs/examples/edi.conf` を参照）。

DETI 項目は ETSI TS 102 693（図 6）に従います。フラグとフレームカウント（FCTH は 20 を法、FCT は 250 を法）、STAT、MID、FP、MNSC の後に、任意のタイムスタンプ（8 バイト）、FIC（96 バイト、MID が示すモード III では 128 バイト）、RFUD（3 バイト）が続きます。任意の項目 `info`、`nasc`、`frpd` は受け付けますが使いません。実際の EDI ソースを見たことはなく、SYNWAVE のハードウェア上でも動かしていません。音声コーデックは関与せず、音声は符号化済みで届きます。

### 高速情報チャンネル（FIC）

`include/synwave/fic.hpp` は、サブチャンネルとサービスの一覧から、伝送モード I～IV の DAB アンサンブルの FIC を作ります（ETSI EN 300 401）。各 FIB は 30 バイトの FIG と CRC で、24 ms ごとに 3 つの FIB です。`Carousel::next` は次の CIF の 96 バイトを返します。FIG 0/0 は 4 回に 1 回先頭に置き、FIG 0/1 と FIG 0/2 の全体は 96 ms ごとに、ラベル（FIG 1/0 と FIG 1/1）は残りの空きに、それぞれ 1 秒に 1 回以上入れます。対応するのはストリームモードの音声（均等誤り保護のセット A と B、DAB 音声では不均等誤り保護も可。`include/synwave/uep.hpp`、表 8 と 15）と 16 ビットのサービス識別子で、32 ビットのサービス識別子を持つパケットコンポーネント、サービスリンク、周波数情報、拡張ラベル（FIG 2）のシグナリングにも対応します（`docs/SIGNALLING.md`）。パケットそのものはここでは作りません。日付と時刻、国、言語、番組タイプ、アナウンス、スライドショーのシグナリングは任意です（`docs/RUNNING.md` を参照）。ホスト上でバイト列を作るものです。

### 多重化と ETI・EDI 出力

`include/synwave/multiplex.hpp` は FIC と主サービスチャンネルをまとめます。`Multiplexer::next` は 24 ms ごとに 1 つの論理フレームを返し、96 バイトの FIC と、各サブチャンネルに投入されたデータ（DAB+ では符号化器のスーパーフレーム）の次の「ビットレート × 3」バイトを含みます。1 フレーム分がそろわないサブチャンネルはゼロを送ってアンダーランを数えます。待ち行列には上限があります。`write_eti_ni` はフレームを ETI(NI)（ETSI ETS 300 799）として書きます。同期語、フレーム特性、ストリーム特性、ヘッダー CRC、主ストリームとその CRC からなり、6144 バイトまで詰め物をし、フレームに時刻があればタイムスタンプを付けます。`read_eti_ni` はこれらをすべて検査し、テストで使います。

`include/synwave/edi_out.hpp` は同じフレームを、DETI 項目とストリームごとの `est<n>` 項目を持つ AF パケット（ETSI TS 102 693）として書き、EDI 入力リーダーはこれを受け付けます。4 つの伝送モードすべてを書き出します。タイムスタンプは単一周波数ネットワークでは試していません。

### PFT 層と UDP

`include/synwave/pft.hpp` は AF パケットを、ヘッダー CRC と任意の転送アドレスを持つ PFT フラグメントに分割し（ETSI TS 102 821 の 7 節）、限られたメモリで任意の順序から組み立て直します。FEC を使うと、パケットは Reed-Solomon RS(255,207)（`rs.hpp`、誤りと消失に対応）で保護され、フラグメントにまたがってインターリーブされるため、各パケットで最大 5 個のフラグメントが失われても、あるいは一部のバイトが誤っていても復元できます。パケットは AF の長さと CRC が正しい場合にのみ渡されます。

`include/synwave/udp.hpp` はデータグラムを IPv4 の UDP で送ります。**送信は既定で無効です**（`udp_enabled`）。設定は `docs/examples/edi_out.conf` にあります。ループバックアドレスでしか動かしておらず、他の EDI 機器との間では何もやり取りしていません。

### ネットワーク入出力

`synwave-muxd` は、ODR-AudioEnc のように **ZeroMQ** で配信するエンコーダー（DAB+ と DAB）から、または TCP か UDP の EDI でサブチャンネルを受け取ります。同じ EDI をさらに **最大 16 の宛先**（独自の PFT とリード・ソロモン保護を持つ UDP、または TCP）へ送ることができ、宛先ごとに切り替えられます。`watch_multiplex` を使うと、ラベルとサービス情報の変更は **停止せずに** 反映され、構成の変更は拒否されます。チェーンサービスはこれらの設定とマルチプレックスを同じ適用ファイルから受け取り、試して、動かなければ元に戻します。出荷時はすべてオフで、入力には認証も暗号化もありません。

### ストリーミング局

`synwave_stations.py` はインターネットラジオのストリームから 1 つの DAB+ マルチプレックスを作り、ETI と EDI を出力します。符号化は ODR-AudioEnc か独自のコマンドが行います。各局はチャンネルモード（DAB+ はステレオ、モノラル、パラメトリックステレオ、DAB はステレオ、ジョイントステレオ、デュアルモノ、モノラル）を選ぶか、外部エンコーダーから入力します。パラメトリックステレオは選んだときだけ使います。コンピューター上のソフトウェアであり、何も送信せず、受信機では試していません。`docs/STATIONS.md` を参照してください。

## 🔧 現時点の内容

計画周波数を FM と DAB の目標帯域と照合する検査、FM コンポジットモデルと基本的な RDS 生成器、EDI 入力リーダー、DAB の FIC 生成器、ETI と EDI を出力するマルチプレクサー、PFT 層、マルチプレックス設定テキスト、チャンネル符号化と OFDM の参照モデルを C++ で備え、ホストでテストします。サービスがマルチプレクサーをファイルやネットワークの入力元につなぎ、タイムスタンプと任意のサービス情報を付けます。マルチプレクサーはパケットコンポーネント、サービスリンク、周波数情報をシグナリングしますが、パケットそのものは作りません。他の機器とのやり取りは行っていません。EDI は 2 つのネットワーク経路に流して入力側で結合することもでき、損失の統計とテスト用の障害注入があります。ホストとループバックアドレスでのみ試しています。単一周波数ネットワークと時刻基準の喪失も、ホスト上でのみシミュレーションします。何も送信しません。DAB サービスでは不均等誤り保護や均等誤り保護のセット B も使えます。転送プログラム（`synwave-ediforward`）は受信した EDI ストリームを UDP と TCP で再送し、FM 信号エンジンはシミュレーションの FPGA 向けにコンポジットのブロックを書き出します。ネットワーク出力はすべて既定で無効です。チェーンサービスは、SYNWAVE-ENCODER のエンコーダーで実際の音声（ファイル、Web ストリーム、サウンドカード、AES67、RTP）を符号化することもでき、Debian 向けのインストーラーがあります。記述しない限りどのソースも有効になりません。送信は行いません。

ストリーミング局の音量は、本プロジェクト独自の軽量なレベラーで整えます（ffmpeg の loudnorm も選べます）。ETI と EDI のファイル書き出しは出荷時オフで、TCP と UDP のライブ出力はそのままです。

## 📊 プロジェクトの状況

| 項目 | 状態 |
|---|---|
| 構成、テスト、CI | 🟡 |
| 機能 | 🟡 |
| 実機での検証 | 🔴 |

🟡 着手済み、💡 予定、🔴 未実施。

## 📂 リポジトリ構成

```text
SYNWAVE-MUX/
├── .github/
│       # ワークフローとテンプレート
├── docs/
│       # ドキュメントと図の元データ
├── images/
│       # バナー、アイコン、図
├── include/
│       # 公開ヘッダー
├── tests/
│       # テスト
├── tools/
│       # ツールと検証スクリプト
├── README.md, README_deu.md, README_fra.md, README_ita.md
│   README_jpn.md, README_por.md, README_spa.md, README_zho.md
│       # この文書の 8 言語版
├── CODE_OF_CONDUCT.md, CONTRIBUTING.md, SECURITY.md
│   SUPPORT.md
│       # 貢献、行動規範、セキュリティ、サポート
├── .gitattributes, .gitignore
│       # Git の設定
├── CMakeLists.txt
│       # ビルド設定
├── build-test.bat, build-test.sh, build.bat, build.sh
│   test.bat, test.sh
│       # ビルド・テスト・実行用スクリプト
├── CHANGELOG.md
│       # 変更履歴
├── LICENSE
│       # ライセンス本文
└── synwave.project.json
        # プロジェクトマニフェスト
```

<p align="center">
  <img src="images/repository-structure.svg" alt="リポジトリ構成" width="100%">
</p>

## 🚀 はじめに

リポジトリを検査してから、ビルドとテストを行います。ビルドは GitHub Actions でも実行されます。

```bash
python tools/synwave_ci_validate.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

## 🛡️ 安全

既定では何も送信しません。アームは設定とは別の操作で、独立したハードウェアの RF 禁止が最終決定権を持ちます。古い値や欠けた値は不明であり、正常とは扱いません。多くの国で送信には免許が必要です。

## 🔗 関連リポジトリ

**SYNWAVE** は独立したリポジトリで構成されています。それぞれに固有のバージョン、テスト、README があります。全体は次のとおりです。

* **[SYNWAVE-CORE](https://github.com/JuanenRac/SYNWAVE-CORE)** - SYNWAVE の共通モデル。他のリポジトリが土台にする契約と定義です。
* **[SYNWAVE-DOCS](https://github.com/JuanenRac/SYNWAVE-DOCS)** - SYNWAVE の公開ドキュメントと、ブランド画像と全リポジトリの README を生成するツールです。
* **[SYNWAVE-SERVER](https://github.com/JuanenRac/SYNWAVE-SERVER)** - SYNWAVE のサーバー。API、状態、オーケストレーションについてクライアントが接続する唯一の窓口です。
* **[SYNWAVE-STUDIO](https://github.com/JuanenRac/SYNWAVE-STUDIO)** - コンピューターから SYNWAVE を設定・操作する Web アプリケーションです。
* **[SYNWAVE-HMI](https://github.com/JuanenRac/SYNWAVE-HMI)** - ESP32-P4 タッチディスプレイ上の、装置のローカル操作卓です。
* **[SYNWAVE-ANDROID](https://github.com/JuanenRac/SYNWAVE-ANDROID)** - スマートフォンやタブレットから SYNWAVE を監視・操作する Android アプリです。
* **[SYNWAVE-IOS](https://github.com/JuanenRac/SYNWAVE-IOS)** - SYNWAVE を監視・操作する iPhone アプリです。Android 版を移植したものです。
* **[SYNWAVE-WATCH-ANDROID](https://github.com/JuanenRac/SYNWAVE-WATCH-ANDROID)** - 手首でアラートと簡単な状態を確認する Wear OS アプリです。
* **[SYNWAVE-MEDIA](https://github.com/JuanenRac/SYNWAVE-MEDIA)** - メディアの取り込み。符号化の前段となる入力、バッファ、リサンプリング、メタデータを担当します。
* **[SYNWAVE-ENCODER](https://github.com/JuanenRac/SYNWAVE-ENCODER)** - プロジェクトで独自開発する SYNWAVE の符号化エンジンです。
* **SYNWAVE-MUX** (このリポジトリ) - 放送方式ごとの多重化を担当します。対象は FM と DAB です。
* **[SYNWAVE-BROADCAST](https://github.com/JuanenRac/SYNWAVE-BROADCAST)** - 放送サービスの編成と調整。プロファイル、継続性、切り替えを扱います。
* **[SYNWAVE-CONTROL](https://github.com/JuanenRac/SYNWAVE-CONTROL)** - サービスとハードウェアの境界。抽象化、ドライバー、監視を担当します。
* **[SYNWAVE-FPGA](https://github.com/JuanenRac/SYNWAVE-FPGA)** - FPGA 設計。信号経路のリアルタイム部分とハードウェア保護を担当します。
* **[SYNWAVE-RF](https://github.com/JuanenRac/SYNWAVE-RF)** - RF 制御。プロファイル、送信許可、校正データ、テレメトリを扱います。
* **[SYNWAVE-RF-ANALYZER](https://github.com/JuanenRac/SYNWAVE-RF-ANALYZER)** - 出力信号から結合して取り出したサンプルの取得と測定を担当します。
* **[SYNWAVE-HARDWARE](https://github.com/JuanenRac/SYNWAVE-HARDWARE)** - キャリア基板の設計ファイル。変換器、クロック、小信号 RF、インターロックを含みます。
* **[SYNWAVE-PA](https://github.com/JuanenRac/SYNWAVE-PA)** - FM と DAB を分けた電力増幅段と、そのフィルター・冷却の設計です。
* **[SYNWAVE-POWER](https://github.com/JuanenRac/SYNWAVE-POWER)** - 電源、直流配電、保護、電源投入順序の設計です。
* **[SYNWAVE-FIRMWARE](https://github.com/JuanenRac/SYNWAVE-FIRMWARE)** - モジュール内のコントローラー用ファームウェアです。増幅段、電源、補助監視を対象とします。
* **[SYNWAVE-OS](https://github.com/JuanenRac/SYNWAVE-OS)** - 演算モジュール用の Linux イメージ。サービス、更新、復旧を含みます。
* **[SYNWAVE-INFRA](https://github.com/JuanenRac/SYNWAVE-INFRA)** - 配布まわり。パッケージ化、署名、構成部品一覧、展開、切り戻しを担当します。
* **[SYNWAVE-TOOLS](https://github.com/JuanenRac/SYNWAVE-TOOLS)** - 開発ツール。検証、診断、ログ解析、実験室向けの補助を提供します。
* **[SYNWAVE-TEST](https://github.com/JuanenRac/SYNWAVE-TEST)** - エコシステム全体向けのシミュレーター、適合性テストベクトル、試験ベンチです。
* **[SYNWAVE-SDK](https://github.com/JuanenRac/SYNWAVE-SDK)** - SYNWAVE の公開 API を使うプログラム向けのクライアントライブラリです。
* **[SYNWAVE-UPDATER](https://github.com/JuanenRac/SYNWAVE-UPDATER)** - コンピューター上の SYNWAVE リポジトリを、コマンドラインまたは 8 言語のウィンドウから、1 プロジェクトずつ検出・インストール・更新します。

## 👤 作者

**JuanenRac (Electro Hobby 3D)** · electrohobby3d@gmail.com

## 📄 ライセンス

詳細は [LICENSE](LICENSE) (GPL-3.0-or-later).
