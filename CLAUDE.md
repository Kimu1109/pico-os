# CLAUDE.md — pico-os プロジェクトコンテキスト

> 相談の前提を素早く掴むための**地図**。一次情報源はコードと `SUMMARY.md`(TODOの有無と進捗)で、食い違えばコードを信じる。
> 機能ごとの設計の背景・経緯・調査は `docs/design/`(下の「設計記録の索引」)。**このファイルは毎回読み込まれるので、
> 足すのは地図と決まりだけにし、長い経緯・手順・調査は `docs/design/` 等へ書くこと。**(2026-10-20に整理して短くした)

## プロジェクト概要

Raspberry Pi Pico 2 W (RP2350, `rpipico2w`) 上で動く自作タッチGUI OS。PlatformIO + Arduino の C++。
SerenityOS的な設計を参考に、タッチ操作の組み込みGUIフレームワークを自前実装している。

**組み込み環境(RAM/Flash制約あり)前提で考えること。PC向けC++の常識(動的確保多用・例外多用など)を持ち込まない。**

## ハードウェア構成

| 項目 | 内容 |
|---|---|
| ディスプレイ / タッチ | 240x320 TFT(LovyanGFX、80MHz要求=実際75MHz) / XPT2046(IRQあり) |
| SPI0(TFT+タッチ共有) | SCK=18, MOSI=19, MISO=16 / TFT: CS=17, DC=20, RST=21 / TOUCH: CS=13, IRQ=9 |
| SPI1(SD専用、SdFat) | CS=15, SCK=10, MOSI=11, MISO=12, 10MHz |
| バックライト | TFT_LED=22(PWM調光。`Light_PWM`、スライス3のA) |
| 音声出力(I2S) | MAX98357A: BCLK=2, LRCLK=3, DIN=4 / 検出=5(内部プルアップ) / 休止=6(任意) |
| イヤホン(任意) | PCM5102Aを同じI2Sの3本へ並べる / XSMT=14 / ジャックの差し込み検出=8(内部プルアップ、LOW=差してある) |
| マイク(I2S) | SPH0645: BCLK=26, LRCLK=27, DOUT=28(48kHz・32bitスロット) |
| I2C0 | SDA=0, SCL=1。Wiiクラシックコントローラー(0x52、実物は未確認)・CardKB2・RTC DS3231(0x68、任意) |
| CardKB2のUART(任意) | RX=7(SerialPIO。`/sys/cardkb.cfg` の `mode = uart` のときだけ) |

画面/パレット定数は `src/consts.hpp`(PICO-8風16色、既定 `PICO_BACKGROUND=15` / `PICO_FORECOLOR=0`)。

## ビルド

- 土台は `platformio.ini` の `[env:rpipico2w]`(`extra_scripts` がファームの版を埋め込み、`-t fwpack`/`-t fwpush` を足す)。
  派生の版は `buildcfg/`(部品 `options.ini` の `opt_*` を `variants.ini`=配る版 / `bench.ini`=計測用 で足し合わせる。env の名前は変えない。PCは `cmake -DPICOOS_VARIANT=<env>` で同じ ini を読む。`devtools.md`「ビルドの構成の置き場所」)。
- 画面の大きさと液晶の種類はビルド時に選ぶ(`SCREEN_WIDTH/HEIGHT`・`PICO_PANEL_*`、env `rpipico2w_320x480` が例)。**配置は `Scene::contentRect()` からの相対で書き、240/320を直書きしない**(`docs/design/gui.md`「画面の大きさ」)。
- 液晶・タッチ・SDのピン・速さ・向き等は**内蔵フラッシュの末尾4KB(EEPROMの領域)の値が `consts.hpp` の既定を上書き**する(USBシリアルの `hwcfg`。新しい初期化は `HwConfigFunctions::active` を読む。`devtools.md`)。
- 音声・マイク・電池は `-DPICO_HW_SOUND=0` 等で外せる(`config/Hardware_Config.hpp`、例は env `rpipico2w_minimal`。液晶・タッチ・SDは必須)。
  外すと空の実装(`hal/*_Off.cpp`)が入る。**表示言語はビルド時に1つだけ**(既定は日本語、`-DPICO_LANG_EN=1` で英語。`config/Lang_Config.hpp`、env `rpipico2w_en`、`i18n.md`。実行時の切り替えは無い)。
  **`hal/Sound_Functions.hpp` 等へ関数を足したら空の実装にも足す。`#if PICO_HW_*` を読むファイルはそのヘッダを自分で include する**(`docs/design/devtools.md`)。
- **LovyanGFXの版は `lib_deps` の完全固定の1行が唯一の情報源**(`pc/CMakeLists.txt` がこれを読む。範囲指定に戻すとPCビルドのconfigureが止まる)。
- PC/Web実行は `pc/`(詳細・`--tap`/`--shot`・Wi-Fiの偽装・SPI待ち・`src/`側の決まりは `pc/README.md`、Webは `docs/design/pc-web.md`):
  ```sh
  cmake -S pc -B pc/build && cmake --build pc/build -j
  SDL_VIDEODRIVER=offscreen ./pc/build/picoos_pc --tap 61,65@30:5 --shot md.ppm 250   # FRAMEで(X,Y)をHOLDフレーム押して撮る
  python3 script/tools/ppm2png.py md.ppm md.png 2
  ```
  `src/` は実機と同一。実機ライブラリだけ `pc/compat/` で差し替える(例外は `board/LGFX_Config.hpp` と `hal/Touch_Functions.hpp` の `#if defined(PICOOS_PC)`)。
  **`src/` へ実機依存を足すときは `pc/compat/` にも代替を足す。** GUIの確認は実機の前にPCビルドで。

## ディレクトリ(要点)

```
src/
  main.cpp / OS_Data.hpp(グローバル状態) / consts.hpp
  config/    ビルド時に -D で選ぶ物の既定値だけ(Hardware/App/Lang_Config・Ram_Func)
  board/     液晶の組み立て(LGFX_Config。PCは pc/compat/board/)と配線の値の型(HwConfig)
  system/    土台の Xxx_Functions(ログ・設定・時刻・メモリ・入力の列KeyInput/Pad・通知の中身・バックグラウンドの登録簿・クリップボード)
  hal/       ハードの窓口(タッチ・SD・電池・音声・マイク・Wi-Fi・I2C)
  services/  OSの機能(アプリ登録簿・アラーム・タイマー・電源・ロック・明るさ・スクショ・ファーム更新・USBドライブ・Wi-Fi転送・端末の鍵・スマホからのWi-Fi設定)
  devtools/  プロファイラ・クラッシュダンプ・debug.cfg・自己診断
  boot/      つなぎ(App_List / Background_List / KeyInput_Dispatch / Notification_Sources)
  gui/core/  GFX(合成と転送)・Font(常用外の漢字はSDの追加フォントから。ExtGlyphStore)・Widget・Focus・Scene・Keyboard・Error
  gui/fonts/ 日本語フォントの生成物(常用漢字まで。script/codegen/font/split_font.py)
  gui/widgets/  汎用部品と基底。apps/ dialogs/ keyboards/ interfaces/ systems/ は下の「ウィジェットの置き場所」
  gui/scenes/   機能の中身を持たない画面(設定・時計・ファイル・Lua等)
  apps/<機能>/  1フォルダ=1機能(browser calculator calendar chat dict firmware gb home mail music notes reader recorder ssh store texteditor todo video)。
                直下=中身、ui/=その機能専用の部品、*Scene=画面
  lua/       Lua<->C++バインディング(LuaEngine*、builtin/*.lua、LuaAppScanner、デバッガ)
  iso/ sound/ net/ crypto/ ime/ storage/ task/ util/   機能のライブラリ(util/ は機能を持たない部品だけ)
lib/         vendor: lua(5.4.7) / monocypher / peanut_gb / qrcodegen / minimp3(各 README-pico-os.md)
buildcfg/    PlatformIOの部品(options.ini)と派生の版(variants.ini / bench.ini)。土台は platformio.ini
site/        GitHub Pages のページ(トップ・ダウンロード・ストアの雛形。web-pages.yml が _site/ へ写す。PlaygroundのWeb版は pc/)
sdcard/      SDカードの中身(PC/Webビルドが読む。lua/apps/<名前>/main.lua が自動登録される。標準Luaアプリは置かず build_app_repo.py fetch でストアから取る)
pc/          PC/Webビルド(動かしたときの状態は pc/run/)
script/      開発補助(cli-tool/picoos が名前で呼び分ける。script/README.md)。pio/(PlatformIOが読む)・codegen/(src/の生成物。アイコン・フォント・i18n)・
             check/(CIの検査)・release/(配る)・tools/(変換と開発中の道具)・assets/・dict/・host_test/・lua_test/。直下に置かない
hardware/carrier/  キャリアボード(KiCad 8。README.md に部品の表、tools/check_pins.py で consts.hpp と結線を照合)
docs/        spec/(外とやり取りする形式: PROTOCOL / CHAT_PROTOCOL / APP_REPO / MUSIC_FORMAT / VIDEO_FORMAT)・guide/(手順: FIRMWARE_UPDATE / HARDWARE_CHECKLIST)・design/(設計記録)。docs/README.md
lua-api-doc/ Lua APIの利用者向けの説明。server/chat/ 自前チャットサーバ。server/docs/ ドキュメントサーバをApacheの後ろに置く設定とHugoのサイトから.mdを作るテーマ部品(hugo/)
(別リポジトリ) kimu1109/pico-os-apps が標準Luaアプリの正本・テスト・絵の道具とアプリストアの配布元(lua-apps.md「標準Luaアプリの置き場所」「アプリストアの投稿」)
```

## コアアーキテクチャ

### 層 (`script/check/check_layers.py`、CIでも回る)

**ファイルは自分と同じ段か下の段のヘッダだけを `#include` してよい。** 段の割り当てと理由付きの例外はスクリプトの中。

| 段 | 置き場所 |
|---|---|
| 0 base | `consts.hpp` `OS_Data.hpp` `config/` `board/` `util/`(+少数の個別ファイル) |
| 1 system | `system/` |
| 2 lib | `hal/` `storage` `net` `crypto` `task` `sound` `iso` `ime`、`apps/<機能>/` 直下 |
| 3 ui | `gui/`(`core/` `icons/` `widgets/`)、`apps/*/ui/` |
| 4 service | `services/` `devtools/` `gui/widgets/systems/` `apps/home/`(+`apps/todo/Todo_Watch`) |
| 5 app | `gui/scenes/` `lua/` `apps/store/`、`apps/*/*Scene.*`・`*Scene_*.cpp` |
| 6 boot | `boot/` `main.cpp` |

- 下の段から上を呼びたいときは、下に関数ポインタの差し込み口を置いて `boot/` で差す(`KeyInputFunctions::intercept` 等)か、
  下で宣言した関数を `boot/` で定義する(`AppFunctions::Setup()` → `boot/App_List.cpp` 等)。中身とつなぎを分けるので中身だけでホストテストできる。
- `OS_Data.hpp` は `Widget` を前方宣言で持つだけ。中身が要るファイルは自分で `gui/widgets/Widget.hpp` を読む。
- 例外を足すときは理由を書く。段の割り当てを変えてもホストテストのCMakeは `--sources` を読むので直さなくてよい。
- **新しいアプリの中身(.cpp)は `apps/<機能>/` に作る。**

### Xxx_Functions とグローバル状態

- 機能単位は「`XxxFunctions` 名前空間 + `inline` 変数/関数」(クラス化しないシングルトン的パターン)。役割はファイル名と各 `docs/design/` で引く。
- `OSData`(`OS_Data.hpp`)はタッチ・`lcd`/`frame`・`SD`・キーボード3種などのハブ。**`lcd` と `SD` だけ `extern` で `OS_Data.cpp` に定義**
  (作る処理の要る `inline` 変数は、読む `.cpp` ごとに初期化コードが数百バイトずつフラッシュへ入るため。同種の変数を増やすときも同じ注意)。
- よく使う共通口: 失敗をユーザーへ見せる `ErrorFunctions::ShowFatal()` / 設定の1キー書き換え `PICO_Config::SetValue()` /
  シーン遷移 `SceneFunctions` の Change/Push/Pop(フレーム境界まで保留) / ウィジェットの遅延削除 `WidgetFunctions::DestroyLater()`。

### ループと2コア

- `setup()` で各 `Setup()` を呼び、Statusbar と最初のシーンだけ `new`。画面ごとのウィジェットは各 `Scene::onEnter()` が作る。
- `loop()` は単純なポーリング: タッチ → I2C/Pad → 明るさ/電源 → `SceneFunctions::Update()` → `KeyInputFunctions::Update()` →
  `WidgetFunctions::UpdateAll()` → `GFX::FlushDirty()` → 各サービスの更新。区間ごとの `ProfilerFunctions::Mark()` はプロファイラとクラッシュダンプのパンくず。
- **2コア目(`loop1()`)は音声専用**(音源・マイク)。1コア目とは `std::atomic` とロック無しの列だけでやり取りする。
  **2コア目からログ・ウィジェット・SD・`OSData` に触らないこと。**

## Widgetシステム

- 基底 `src/gui/widgets/Widget.hpp`: `l_rect`、親は生ポインタ+仮想 `getChildren()`、`visitAll()`、`needsRender()`/`markdirty()`、
  `causeOnPress{Start,Move,End,Out}`。詳細とカタログは `docs/design/gui.md`。
- `disable_markdirty`: 親が描画を一括保証する場合の子のmarkdirty無効化(**乱用厳禁**)。
- `hit_transparent`: `WidgetFunctions::Add()` は子孫も全部積むので、**表示用に置いただけの子が親のタップを奪う**。表示専用の子にはこれを立てる。
- 格子状・多ボタンのUIは部品ごとに `Button` を `new` せず、`render()` で直接描いてタップ位置から逆算する(`AppGrid`/`KeyboardNum`/`TabBar` 等)。
- 新しい画面は `Scene` を継承して `onEnter()` で生成。常駐ウィジェットは `AddOverlay()`。新規ダイアログは既存の骨格
  (`children_` 保持、`setOnClose`、`setVisible(false)` で終了)に合わせる。ファイル選択/保存/色選択のダイアログは既存のものを拡張する。

### ウィジェットの置き場所

| 置き場所 | 中身 |
|---|---|
| `gui/widgets/` 直下 | どのアプリからでも使える汎用部品と基底(`Widget`/`WidgetID`/`WidgetRegistry`) |
| `gui/widgets/apps/` | 用途は決まっているが複数のアプリ・Luaから使う部品(`MarkdownView`/`FileExplorer`/`SeekBar` 等) |
| `src/apps/<機能>/ui/` | **1つのアプリ専用**の部品・ダイアログ。**迷ったらここ** |
| `gui/widgets/systems/` | OSのシェル部品(`Statusbar`/`PerfOverlay`/`NotificationToast`/`LockScreen`) |
| `gui/widgets/dialogs/` `keyboards/` `interfaces/` | モーダルダイアログ / キー盤3種と基底 / ミックスイン |

- 汎用の基準は「役割が特定の画面に紐付いていないこと」(使う箇所の数ではない)。
- **include は常に `src/` 起点の絶対パス。** PlatformIO・PCビルド・ホストテストは `src/**.cpp` を拾うので移動してもビルド定義は不要。
  **`run_net.sh`/`run_mem.sh` だけはソースを1本ずつ並べている**ので、そこに載るファイルを移したら直す。移したら `check_layers.py` を回す。

### メモリ管理(相談時の大前提)

- 基本は各ウィジェットが子を `new`、デストラクタで `delete`。**子の解放は親のデストラクタの責任**
  (`ClearSceneWidgets()` はルートしか消さないので、デストラクタが無いと丸ごとリークする。過去に複数回発生)。
- **`MarkdownView` はオブジェクトプール方式**(起動時に固定長配列を確保し、スロットを使い回す)。
  **開発者は断片化回避のため固定長バッファ/プールを志向している。安易な `new`/`delete` 追加よりこのパターンに寄せた提案を優先する。**
- `Widget::operator new/delete`(`Widget.cpp`)が全ウィジェットの確保の唯一の入口。シーンの物はシーンアリーナ(`gui/widgets/WidgetArena.hpp`、4KiBの塊を借りて返す)へ置く。
- **ウィジェットのコールバックは `InplaceFunction`(キャプチャはポインタ3つまで、超えるとコンパイルエラー。大きな値はシーンのメンバへ)、子の一覧は `WidgetList`(`SmallVector`)。`std::function`/`std::vector` を足さない**(`performance.md`「シーンアリーナ」)。
- ウィジェットIDはLua等の外部向け。OS内部の参照は生ポインタ。

### 文字列

- **Arduino `String` はどこでも使っていない。復活させないこと。** 文字列は `util/FixedString.hpp` の `FixedString<N>`(ヒープ非使用)。
- `assign`/`append` は切り詰めを `bool` で返す(無視しない)。`buf_` を変えるメソッドは必ず `len_` を追従更新する(不変条件)。
- UTF-8の文字単位APIは FixedString 側(`charCount()`/`insertAtChar()` 等)。`system/UTF8_Functions.hpp` はエンコード/デコードだけ。
  **`FixedString.hpp` から `UTF8_Functions.hpp` を include しない**(循環回避。`util/Utf8Byte.hpp` だけ使う)。
- 長さは `consts.hpp` のプリセット(`PICO_STR_S/M/L/LL`、`256B`〜`32KiB`、`PICO_PATH_LEN=255`)から選ぶ。
- パスは `storage/SD_IO.hpp` の `join()`/`parent()`/`filename()`/`normalize()`/`resolve()`(ルートを超える `..` は捨てる)。

## コーディング上の慣習

- **コメント・ログは日本語、識別子は英語。**
- 定数は「クラス内 `constexpr static`」と「`consts.hpp` の `#define`」が混在。
- アイコンは `script/codegen/generate_icons.py` が `tabler_icons/` と `custom_icons/` から `gui/icons/icons_data.h` を生成。
  **tablerは16pxで細い線が消えることがあるので生成後に目視**し、破綻したら `custom_icons/` へ描き起こす(基準は `script/codegen/custom_icons/README.md`)。
- 「状態の否定」は専用アイコンを作らず、基底アイコンに `IconID::X` を `PICO_RED` で重ねる(SD無し・Wi-Fi圏外)。
- ライセンスは MIT(`LICENSE`、著作権者 Kimu1109)。**他者のコード・データ・素材を同梱したら `THIRD_PARTY_LICENSES.md` に1行足す**(GPL等の継承型はファームに組み込まずSDのデータに留める)。
- **画面の文字に使う漢字は常用漢字まで**(`script/codegen/font/base_kanji.txt`。外の字はSDの追加フォントにしか無く、SDが無いと □。`script/codegen/font/check_ui_chars.py` がCIで見る。`performance.md`「漢字の一部をSDへ」)。
- **画面に出す日本語の文字列は `TR("…")` で包み、`python3 script/codegen/i18n.py update` で `i18n/en.po` へ訳を書く**(静的な表は `TR_NOOP()` + 使う所で `I18nFunctions::Tr()`。アプリの登録名は訳さず見せる所で訳す。`docs/design/i18n.md`)。
- 物理キーボードを扱う画面は `Scene::onKey()` を実装する。外部コントローラーの入力元は `PadFunctions` に `Source` を足す(`docs/design/input.md`)。

## テストとCI

- `sh script/host_test/run.sh`(CMake + CTest、ASan、約80本。`run.sh core lua-engine` でグループ指定、`--list`、`-j N`)。
  テストを足すときは `script/host_test/CMakeLists.txt` の一覧に `host_test(<名前> GROUP <グループ>)` を1行。説明と落とし穴は `script/host_test/README.md`。
- 生成物(アイコン・訳・JISの表・TLSの一覧・同梱Luaモジュール等)が材料と合っているかは `picoos check`(`script/check/check_generated.py`。CIでも回る)。
- 標準Luaアプリのテストは pico-os-apps の `tests/host/`(`lua-apps` グループ。隣に clone すれば `run.sh lua-apps` で回る)。
- `run_net.sh`(実通信)/ `run_mem.sh`(確保回数)/ PCビルドはCIに無いので、**変更のたびに自分で回す**。
- PR時のCI: ホストテスト(`host-tests.yml`。**グループを足したらmatrixにも足す**、ずれると `groups-in-sync` が落ちる)・層の決まり・
  実機ファームのビルド(`firmware-build.yml`。派生版は `rpipico2w_minimal` だけ、残りはナイトリー)。他にWebビルドとWebからのファーム更新の一覧の公開(`web-pages.yml`)と、毎晩mainの実機ファームを署名してリリースへ載せるナイトリー(`nightly.yml`、50本まで)・
  安定版を出す手動のワークフロー(`firmware-stable.yml`)。
- シェルで終了コードを取るときは `rc=0; cmd || rc=$?` の形にする(`if ! cmd; then rc=$?` 等は値が化ける)。

## 設計記録の索引 (`docs/design/`)

ここで足りない話は該当ファイルを開く。コードや文書中の「CLAUDE.md「節の名前」」「下記「…」」という参照は、
`grep -rn '^#.*節の名前' docs/design/` で引ける(節の名前は移したときのまま。大きいものはフォルダに分けてある)。

| ファイル | 中身 |
|---|---|
| `gui.md` | ウィジェットカタログ・ウィジェットID・アプリの枠組み・シーン・ダイアログ・オンスクリーンキーボード |
| `input.md` | 外部コントローラー・物理キーボード・フォーカス・かな漢字変換・CardKB2・USBドライブ |
| `power-display.md` | 画面の明るさと自動調光・スリープ・時刻の手動設定・電源メニュー・電源を切っても時刻を保つ(RTC) |
| `os-services.md` | アラーム・通知・ホーム画面のウィジェット・バックグラウンド実行・スクリーンショット・タイマー・ダークテーマ・画面ロック |
| `battery-touch.md` | バッテリー残量・音割れ対策・タッチの補正とノイズ抑制 |
| `security-wifi.md` | 認証情報の暗号化・端末ごとの鍵(OTP)・保存済みWi-Fi・新規接続・固定IP/DNS・mDNS・キャプティブポータル・AP設定モード |
| `file-share.md` | Wi-Fi転送(ブラウザ・curlからSDのファイルを読み書きする。キー・/sys・Hostの守り) |
| `browser-net.md` | MarkdownView・文書キャッシュ・HTTP/HTTPS・取得〜表示・サーバ情報・検索・マニフェスト・ソケット(TCP/UDP/WebSocket/MQTT) |
| `apps-online.md` | カレンダー(iCalendar)・チャット・TODO(Todoist)・メール(IMAP)・Spotify・ニュース(XML) |
| `apps-local.md` | テキストエディタ・メモ(タグ・全文検索・最近開いたファイル)・SSH・ファイルビューワー・読書(青空文庫)・電卓・時計 |
| `sound/`(`README.md` が目次) | 音声出力・マイク・録音の文字起こし・ステレオ・曲データ(MML)・チップチューン・ゲームボーイの音・WAV・出力周波数・ミュージック・動画(.pvid) |
| `gameboy.md` | ゲームボーイ |
| `lua.md` | Luaバインディングの土台(ライフサイクル・権限・コールバック中継・LuaScene・メモリ・暴走防止・自動登録) |
| `lua-api/`(`README.md` が目次) | `pico.*` APIの設計記録(描画・SD・画像・キャンバス・ダイアログ・ネットワーク・イベント等) |
| `lua-apps.md` | Luaアプリと `pico.game`(ペイント・テトリス等・アプリストア・動作確認アプリ) |
| `iso.md` | 2.5Dエンジン(`pico.iso`)・ブロック・ゾンビTD |
| `zombie-td.md` | ゾンビTD(タワーディフェンス)のゲームの設計(流れ・マップ・釣り合い) |
| `devtools.md` | プロファイラ・Luaデバッガ・クラッシュダンプ・サンドボックス・実機確認の道具・ファームの更新・ビルド時に選ぶハードウェア機能・ナイトリービルド |
| `performance.md` | 最適化とメモリ計測の記録(解決済みの不具合は `performance-resolved.md`) |
| `pc-web.md` | Webビルド(WebAssembly) |
| `i18n.md` | 表示言語の切り替え(`TR()`・`i18n/en.po`・`script/codegen/i18n.py`・言語の選び方) |
| `carrier-board.md` | キャリアボード(`hardware/carrier/`。モジュールを載せる2層基板の決めたことと寸法の出典) |
| `roadmap-ideas.md` | ロードマップと未実装の設計アイデア |

## Claude Codeへの申し送り

### 人にしかできない確認はTodoistで管理する(2026-10-19に利用者と決めた運用)

実機・実物のハードを人が操作しないと確かめられない確認が生じたら、**確認を取らずに** Todoist の MCP(`mcp__Todoist__*`)で登録する。
**未完了かどうかの唯一の情報源はTodoist**。`docs/guide/HARDWARE_CHECKLIST.md` は手順・見方・結果の記録用(進捗の印は付けない)。
コネクタが無ければ、チェックリストへ手順を足し、報告で項目名を挙げる。

- **対象**: 実機ビルド、I2S/PWM/OTP/USB、Wii・CardKB2・マイクの実物、実機の速さ・メモリ・消費電流、本物のサーバ/証明書への接続。
  ホストテストやPCビルドの `--tap`/`--shot` で自分が確かめられるものは入れない。
- **置き先**: プロジェクト「pico-os 実機確認」(ID `6hp9GRmfPXH65cqM`。無ければ `find-projects` で探し、無ければ作る)。
  入れる前に `find-tasks`(`projectId`+`searchText`)で重複を調べ、関連があれば `update-tasks` で説明に追記。
- **形**: 題名は確認内容を短く(例: `マイク(SPH0645)録音確認`)。説明に ①手順と期待結果 ②出典(チェックリストの章や `docs/design/` の節)
  ③関連PRのURL ④クラウドセッションなら `セッション: https://claude.ai/code/<session_id>`(`get_session` で取る。ローカルなら省く)。
  ラベルは分野(ビルド/クラッシュダンプ/画面・電源/入力/ネットワーク/音/計測/見た目・その他)。優先度は先に通す必要があるものだけp2、期限なし。
- 設計記録には「実機では未確認(短く)(Todoist参照)」と書いてよい。長い確認項目はTodoistとチェックリストにだけ置く。
- **完了**: 利用者が確認できたと言ったときだけ、①タスクを完了 ②チェックリストの `→` 欄へ日付つきで結果 ③`docs/design/` の該当を「実機で確認済み(日付)」へ。

### 文書の書き方

- **新しい機能の設計記録は `docs/design/` の該当ファイルへ**(合うものが無ければ足して上の索引へ1行)。このファイルには地図と決まりだけ。
  外とやり取りする形式は `docs/spec/`、人が手を動かす手順は `docs/guide/`(`docs/README.md`)。
- **`SUMMARY.md` は項目名だけの一覧(説明は `docs/design/` へ)。新しい大項目を足したら冒頭の「全体の進捗」表にも1行。**
