# PC/Webビルドの詳細

> `CLAUDE.md`から分けた設計記録(2026-10-20)。何がどこにあるかの地図は`CLAUDE.md`、進み具合は`SUMMARY.md`。
> パスはリポジトリのルートから。「上の「〜」」等の参照先が別のファイルにあるときは、`CLAUDE.md`の「設計記録の索引」で節の名前から探すこと。

## Webビルド (WebAssembly)

**ネイティブとの差はループの回し方(`main_pc.cpp`)とビルド設定だけ**で、`src/` も `compat/` も
共有している(`compat/` 内の分岐は `__EMSCRIPTEN__` で3か所のみ)。

- **ループ**: ブラウザのメインスレッドは止められないので、`Panel_sdl::main()`(別スレッドで
  ユーザコードを回す)は使えない。`Panel_sdl::setup()/loop()/close()` が公開されているので、
  `emscripten_set_main_loop()` から「`loop()` 1回 + `Panel_sdl::loop()` 1回」を刻む。
  **実測60fps**(pico-os側のループ負荷は120フレームで数ms)。
- **SDカード**: `sdcard/` を `--preload-file` で `index.data` へ焼き込み、仮想FS(MEMFS)の
  `/sdcard` に載せる。POSIXのまま読めるので `compat/SdFat.h` は無改造。
  **中身を変えたら再ビルドが必要**で、書き込みはリロードで消える。
- **設定**: ブラウザに環境変数が無いので、`main_pc.cpp` が起動時にURLのクエリを `setenv()` する
  (`?wifi=disconnected&rssi=-85`)。`compat/` 側はいつもどおり `getenv` を読むだけ。
- **描画はソフトウェア(canvas 2D)に固定**。`main_pc.cpp`が起動時に
  `SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software")`を立てる(SDLはヒントで名指しした
  ドライバをACCELERATEDの要求と突き合わせないので、**LovyanGFXは無改造でよい**)。
  理由は速度ではなく**GPU描画だと「フレームは進んでいるのに画面が出ない」状態になりうる**こと:
  LovyanGFXの`sdl_create()`が`ACCELERATED|PRESENTVSYNC`を要求する→SDLのGLES2レンダラが
  `SDL_WINDOW_OPENGL`を足すため**`SDL_RecreateWindow()`でウィンドウを作り直す**→
  emscriptenのSDLはウィンドウを壊すとき**canvasを0x0へ縮める**
  (canvasそのものは壊せないため)。つまり**GPU描画は起動のたびにcanvasが0x0を通り**、
  作り直しに失敗すると0x0のまま残る。**WebGLの有無では判別できない**
  (「WebGLあり・canvas 0x0」の実報告あり)。ソフトウェア描画は`SDL_WINDOW_OPENGL`を
  要求しないので作り直しごと起きない。比較用に`?render=gl`でGPU描画に戻せる。
  速度はどちらも60fps。起動直後にcanvasの大きさをC++側で1回確認し、0x0なら
  `SDL_GetError()`ごとログへ出す。
- **canvasの大きさの判定をまたぐ**。emscriptenのSDLは`Emscripten_CreateWindow()`で
  canvasを1x1にしてCSS上の実測値を測り、**`floor(実測値) != 1`ならその実測値を画面の
  大きさに採用する**(external_size)。CSS無指定でもズームや端数で`0.9999998`が返ることがあり、
  `floor`で0→**canvasもウィンドウも0x0**→ソフトウェア描画が`createImageData(0,0)`で例外→
  **1フレーム目でループが止まる**(実報告あり)。そこで`main_pc.cpp`が**ウィンドウを作る間だけ
  canvasを1.5pxに固定**し(`pinCanvasCssSizeForProbe()`)、判定が必ず1になるようにしてから
  `releaseCanvasCssPin()`で外す。レイアウト前(実測値0)の間はウィンドウを作らせず待つ(最大60フレーム)。
  **external_size側へ倒してはいけない** — 480x640と正しく明示してもモードは同じで、
  SDLがウィンドウの内部サイズとCSSの箱を同期しなくなり、LovyanGFXの拡大率とタッチ換算の
  前提が崩れて**縦横比が崩れタップ位置がずれる**(これも実報告あり)。
  `pc/web/shell.html`側はcanvasに`max-width`等を普通に書いてよい(固定が外れた後に効くだけで、
  SDLがマウス座標をCSS上の大きさで割り戻すためタップはずれない)。詳細は`pc/README.md`。
- **Wi-Fiの疎通判定**: ソケットが無いので `navigator.onLine` を見る(`compat/WiFi.h`)。
- **Markdownブラウザのオンライン機能はWebでは動かない**。`compat/WiFiClient_PC.h` は生のTCP
  ソケットを使うが、ブラウザにはそれが無い(emscriptenはWebSocket経由へ流すので中継サーバが要る)。
  Luaの `pico.socket.*`(TCP/UDP/WebSocket/MQTT。`compat/WiFiUdp_PC.h` も同じ)も同じ理由で繋がらない。
  コンパイルは通り、SDから読む分(`/tmp/doc.md`)は普通に動くが、`browser-home` を設定したり
  「更新」「検索」を押してもサーバへは繋がらない。**Web公開版で試せるのはローカル文書まで。**
  HTTPSも同じ理由で持たない(`compat/WiFiClientSecure.h`が常に失敗するスタブになる)ので、
  カレンダーの取得もWebでは動かない(SDに焼き込んだ`.ics`の表示はできる)。
- **`delay()`**: 待つとタブが固まるのでWebでは即座に戻る(`src/` は使っていない)。
- **音声デバイスの開き直し**(2026-10-22): emscriptenのSDL2は出力を閉じるとき`ScriptProcessorNode`を
  `disconnect()`するだけで`onaudioprocess`を外さない。周波数の切り替え(ミュージック画面を開くと44100Hzへ)で
  `I2S::end()`→`begin()`すると、積まれていた音声イベントが解放済みのデバイスで`HandleAudioProcess`を呼び
  **`RuntimeError: divide by zero`で止まった**。`compat/I2S.h`の`end()`が閉じる前にハンドラを空の関数へ差し替える。
- **ページの外枠**: `pc/web/shell.html`(emscriptenの `--shell-file`)。canvas・ログ欄・
  Wi-Fi状態の切替・画面のPNG保存ボタンを持つ。デバッグ用の道具を足すならここ。
  見た目はトップのページ(`landing.html`)と揃えてある(2026-10-22。パレット・ボタンの形・フォント・ステータスバー・
  テーマの切り替えと`localStorage`の鍵`picoos-theme`が共通)ので、片方を変えたらもう片方も合わせる。
  canvasそのものには枠線・余白を付けず、外側の箱に引く(canvasのCSS上の大きさはSDLの判定に使われるため)。
- **`src/`へ新しい依存を足すときはWebビルドも通すこと**。ネイティブが通ってもemscriptenで
  落ちる依存(生ソケット/スレッド/ブロッキング待ち)があるため。
- **公開**: `.github/workflows/web-pages.yml` が `main` へのpushで
  https://kimu1109.github.io/pico-os/playground/ へ自動デプロイする(プルリクではビルド確認のみ)。
  トップ `/` は入口のページ(`site/landing.html`。Playground・Lua APIリファレンス・GitHubへのリンク)で、
  Web版本体は `/playground/` へ移した(2026-10-22)。ファームのダウンロードのページ `/download/`(`site/download.html`、
  見た目はトップと同じ。中身は `docs/design/devtools.md`「Webから取る」)を足した(2026-10-30)。
  Lua APIリファレンス(`lua-api-doc/`)は、本文・和文の見出し・コードをドットの字から読みやすいフォント(Noto Sans JP・等幅のシステムフォント)へ替えた
  (2026-10-30、利用者の希望。英字の見出しなどの Press Start 2P はそのまま)。
  入口のページは紹介ページにした(2026-10-22): 見た目はOSの画面に寄せ(白地・黒の2px線・右下に影のボタン・反転タブ・
  ステータスバー)、色はOSのパレット16色をそのまま使い、ダークテーマも`DARK_COLORS`と同じ値。フォントは本文DotGothic16・
  見出しPress Start 2P(英数字のみなので見出しは英語)。画面写真はリポジトリに置かず、ワークフローが公開のたびにネイティブの
  PCビルドで撮る(`script/release/web_shots.sh` → `_site/shots/`)。アプリは `--app 名前` で開き、撮る画面までは `--scene` で
  アプリ自身が進む(2026-10-22。以前はホーム画面の座標を`--tap`で押していて、並びを変えるたびに直す必要があった。
  仕組みは `pc/README.md`「起動時に開くアプリ」)。ホーム画面の座標に頼るのはランチャのページ送り(apps)だけ。手元で写真が無いときは「NO SIGNAL」の枠になる。`shell.html` のLua APIリンクは `../lua-api/`
  (手元の `pc/build-web` ではリンク切れ)。
  **リポジトリの Settings > Pages で Source を「GitHub Actions」にしておくことが前提**
  (ワークフローからの自動有効化は`GITHUB_TOKEN`の権限ではできない)。
  emsdkの版はワークフローの `EMSDK_VERSION` で固定。公開中のコミットはページのログ先頭の
  `[WEB] pico-os build: <hash>` で分かる。
  **公開版の `index.js`/`index.wasm`/`index.data` はリビジョン付きの名前(`index.<hash>.js` 等)で置く**(2026-10-08)。
  同じ名前だとGitHub Pagesの`max-age=600`の間にブラウザが古い`index.js`と新しい`index.data`を組み合わせ、
  SDのファイルの位置がずれて別のファイルの途中を読んだ(公開直後に「ブロック」の`palette.lua:1: unexpected symbol near '<\227>'`として出た)。
  `shell.html`の`<meta name="picoos-asset-rev">`をワークフローが書き換え、`Module.locateFile`がそれを見て名前を差し替える
  (ローカルのビルドは書き換えないので従来の名前のまま)。
- **Lua APIリファレンスも同じPagesに置く**(2026-10-20): `lua-api-doc/`(Hugo)をワークフローがビルドし、
  https://kimu1109.github.io/pico-os/lua-api/ に出す。Pagesは1リポジトリ1サイトなので別ワークフローにはせず、
  `_site/lua-api/` として同じ成果物へ入れる(アプリストアの配布物と同じ扱い)。
  Hugoの版はワークフローの `HUGO_VERSION` で固定。`hugo.toml` の `baseURL` は手元確認用の `"/"` のままで、
  公開ビルドだけ `--baseURL` で上書きする(リンクは `relURL`/`RelPermalink` なので崩れない)。
  プルリクでもビルドして文書の壊れを止める。見た目はトップのページ・Playgroundと揃えてある(2026-10-22。`static/css/style.css`。
  コードの色は`hugo.toml`で`noClasses = false`にしてクラスで出させ、CSSでOSのパレットに塗る。テーマの鍵`picoos-theme`も共通)。Webビルドの外枠(`shell.html`)に「Lua API リファレンス」へのリンクを置いた
  (手元の `pc/build-web` には `lua-api/` が無いのでリンク切れになる)。
  手元で見るなら `hugo server --source lua-api-doc`。
- **Lua APIリファレンスを本体のMarkdownブラウザでも読める**(2026-12-02): テーマ部品 `server/docs/hugo/picoos-md` を入れ、
  各ページの隣に `index.md`(長いページは `index-2.md` …)を作る。`/lua-api/index.md` を本体のアドレス欄へ入れれば読める。
  Pagesは静的なので検索は無く、ホストの頭(`kimu1109.github.io`)は別のサイトなので `/.well-known/pico-os` も置けない。
  ワークフローは `picoos_md.py --built _site/lua-api` で上限を調べる。HTMLの足元にそのページの `.md` のURLを出す。
  作り方は `docs/design/browser-net.md`「Hugoのサイトから文書を作る」
- **Lua APIリファレンスの構成**(2026-10-23): 読者は**Luaでアプリを書く人だけ**とし、C++の型名・内部の関数名・`/sys/*.cfg`
  の中身・実装の経緯は載せない(それはこの `docs/design/` に書く)。ガイドとAPIは機能ごとの小分け
  (`guide/{ui,graphics,data,app}/`・`api/{ui,graphics,game,data,media,system}/`)にし、サイドバーは小分けを `<details>` で畳んで
  今のページを含むものだけ開く(`layouts/partials/sidebar.html`)。移したページは front matter の `aliases` で旧URLから飛ばす。
  定数(`reference/constants.md`)はアイコンを番号ではなく名前だけで載せる(`pico.ICON_<名前>` で引けば番号の変化に追従するため)。

## サイトのページの置き場所 (`site/`) (2026-11-06)

- 入口(`landing.html`)・ダウンロード(`download.html`)・ストアの雛形(`store.html`)は PC/Webビルドとは関係ないので、`pc/web/` からトップの `site/` へ移した。
  `pc/web/` には Playground の外枠(`shell.html`。Emscripten のビルドが使う)だけが残る。
- ページの中のリンクは公開後のURLが基準なので、置き場所を変えても中身は変わらない。写すのは `web-pages.yml`、雛形を読むのは `build_app_repo.py site`。

## SDの中身の置き場所 (`sdcard/`) (2026-11-06)

- SDの中身は PC専用ではない(同梱Luaアプリの正本でストアの公開元・SD用フォントの書き出し先・ホストテスト・文書の例)ので、`pc/sdcard/` からリポジトリの根の `sdcard/` へ上げた。
- 前は「SDの隣」に作っていた `otp_emu.bin`・`ota_emu/` は、そのままだとリポジトリの根にできるので、`pc/run/` にまとめた(`main_pc.cpp` の `runDir()`。
  `PICOOS_SD_ROOT` を指定したときは今までどおりそのSDの隣で、テスト・`web_shots.sh` が一時ディレクトリで分けられる)。Webは仮想FSなので変わらない。
- 手元に前の `pc/sdcard/` が残っていても(git の管理外の設定・ログ)、うっかりコミットしないよう `.gitignore` で無視したままにした。要る設定は `sdcard/sys/` へ移す。
- 投稿用リポジトリ(`pico-os-apps`)で公式アプリを写すときの `--src` も `../pico-os/sdcard/lua/apps` になる(lua-apps.md)。
- **2026-11-07 に標準のLuaアプリは `sdcard/` から外した**(正本は pico-os-apps。lua-apps.md「標準Luaアプリの置き場所」)。
  PC/Webビルドは `build_app_repo.py fetch` で公開中のストアから取って `sdcard/lua/apps/` へ置く(.gitignore)。Webは `web-pages.yml` がビルドの前に取る。
- 動かしても正本(配る中身)が汚れないよう書き込みを別の層に分ける案は、ホットリロードとSDへの書き込みのテストの前提が変わるので見送った。
