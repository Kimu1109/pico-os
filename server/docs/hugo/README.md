# picoos-md — Hugo のサイトから Markdown ブラウザ向けの文書を作って置く

Hugo のサイト(例: `lua-api-doc/`)をビルドするときに、pico-os の Markdown ブラウザ(`MarkdownScene`)で読める
`.md` も一緒に作るテーマ部品と、それをドキュメントサーバの文書のフォルダへ置く道具。

| ファイル | 中身 |
|---|---|
| `picoos-md/` | Hugo のテーマ部品。出力形式 `picoos`(`text/markdown`)と、その `.md` を作るテンプレート |
| `picoos_md.py` | ビルド → 画像の用意 → 上限の検査 → 置き先へ写す(前に置いて要らなくなった物は消す)。標準ライブラリだけ |

```
Hugo のサイト ──hugo──> public/api/graphics/canvas/index.html   (今までどおり)
                        public/api/graphics/canvas/index.md     (picoos-md が足す。長いと index-2.md …)
                                  │
                                  └─picoos_md.py──> /srv/pico-docs/lua-api/ (ドキュメントサーバ。server/docs/README.md)
                                                   または GitHub Pages 等へ HTML と一緒に出す
```

## サイトへ入れる

サイトの `hugo.toml` に3つ足す(`lua-api-doc/hugo.toml` が例)。

```toml
themesDir = "../server/docs/hugo"   # このフォルダ(サイトからの相対)
theme = ["picoos-md"]               # 他のテーマを使っているなら並べる(["my-theme", "picoos-md"])

[outputs]                           # Hugo はテーマの [outputs] をサイトへ混ぜないので、サイトに書く
  home = ["HTML", "picoos"]
  section = ["HTML", "picoos"]
  page = ["HTML", "picoos"]
```

`hugo` でも `hugo server` でも、各ページの HTML の隣に `index.md` ができる
(`hugo server --source lua-api-doc` なら http://localhost:1313/index.md)。

## 何をするか

Markdown ブラウザの読める範囲と上限は `docs/spec/PROTOCOL.md`(「2. 文書の取得」「制限値の一覧」)。
テーマはページの Markdown のソース(`.RawContent`)を次のように直して書く。

- **頭に `# 題名` と説明**(front matter の `title`・`description`)、**末尾に「上へ」「トップ」へのリンク**。
  セクションとトップには**中の文書の一覧**を付ける(Hugo の `.Pages` から作るので、HTML のカードの一覧と同じ並び)
- **大きいページは分ける**(本文 7000 バイト・110 ブロックまで。クライアントは 8192 バイト・128 ブロックを超えた分を捨てる)。
  `index.md` / `index-2.md` / … に分け、題名に「(2/3)」、末尾に「次へ」「前へ」を付ける。
  `##` の節が今の文書に入り切らなければ節の頭で送り、見出しだけが文書の最後に残らないようにする。
  1つの段落・コードブロックが上限を超えるときは分けられない
- **リンクを `.md` へ**: サイトのページを指すリンク(`../drawing/` や `/api/`)は、そのページの `index.md` への相対パスにする。
  `#節` は落とす(クライアントは `#` を扱わない)。`#節` だけのリンクは字だけ残す。サイトの外とコードの中は触らない
- **HTML を外す**: `<div>`・`<span>`・`<br>` はタグを外す。`codeClasses` に挙げた class の `<div>` はコードブロックにする
  (`lua-api-doc` の関数の形 `<div class="sig">`)
- **5列以上の表は箇条書きに**(クライアントは5列目から捨てる): `- **1列目**: 見出し2: 値 / 見出し3: 値 …`
- shortcode は展開しない(`{{</* … */>}}` はそのまま字として出る)

設定はサイトの `[params.picoos]` で変えられる(既定は `picoos-md/hugo.toml`)。

| キー | 既定 | 意味 |
|---|---|---|
| `maxBytes` / `maxBlocks` | 7000 / 110 | 1つの文書の本文の上限(題名・前後のリンクの分を残してある) |
| `codeClasses` | `[]` | 中身をコードブロックにする `<div>` の class |
| `maxTableCols` | 4 | これより列の多い表は箇条書きにする |
| `pimg` | `false` | 画像(.png .jpg .gif)へのリンクを `.pimg` へ書き換える。本体は .png .jpg .bmp も描けるが1枚 24KB までに縮めて持つ。`.pimg` は SD から流して描くので縮まない。GIF は描けない |
| `discovery` | `false` | `/.well-known/pico-os`(`name` と `home` だけ)を出す。**サイトがホストの頭にあるときだけ**意味がある。参照実装のサーバで配るなら要らない(サーバが自分で返し、検索も付く) |
| `labelNext` 等 | 日本語 | 前後・上へ・トップ・中の文書の一覧の文言 |

## 置く

```sh
# ビルドして、ドキュメントサーバ(server/docs/README.md)の文書のフォルダの中へ置く
python3 server/docs/hugo/picoos_md.py --source lua-api-doc --dest /srv/pico-docs/lua-api
```

- 置き先の `.picoos-md-files` に置いたファイルの一覧を残し、**次に置くとき、前に置いて今は無いファイルだけを消す**
  (ページが短くなって要らなくなった `index-3.md` 等)。この道具が置いていないファイルには触らない
- 中身が同じファイルは写さない。写すときは隣に書いてから置き換える(参照実装は要求ごとに更新時刻を見るので再起動は要らない)
- 文書が参照する画像(サイトの中の .pimg .png .jpg .bmp .gif)も一緒に置く。`pimg = true` のときは
  `script/tools/generate_pimg.py`(Pillow が要る)で元の .png 等から .pimg を作る(`--transparent` で透過を残す)
- `script/tools/reference_server.py --check` で上限を調べて指摘を出す。本体では問題にならない指摘
  (空行で区切っただけの概算による「512B の段落」・.png 等の画像)は畳む(`--verbose` で全部)。`--strict` なら指摘があれば置かない
- `--dry-run` で写す物・消す物を出すだけ。`--base-url` は Hugo の baseURL(リンクは相対なので置き先と合わせなくてよい)。
  hugo の場所は `--hugo` か環境変数 `HUGO`
- 別の機械のサーバへは、そこでこの道具を動かすか、手元の置き先を `rsync -a --delete` で丸ごと写す

ビルド済みの出力に対して画像の用意と検査だけをするなら `--built <出力のフォルダ>`(`--dest` を省く)。
GitHub Pages へ出す `lua-api-doc` はこれを使い、`.md` は HTML と同じ場所に置かれる(`.github/workflows/web-pages.yml`)。

## 読む

pico-os の Markdown ブラウザのアドレスに**文書のURL**を入れる(ディレクトリのURLは開けない)。

- GitHub Pages の Lua API リファレンス: `https://kimu1109.github.io/pico-os/lua-api/index.md`
  (静的なサイトなので検索は無い。ホストの頭は Pages の別のサイトなので `/.well-known/pico-os` も置けず、[ホーム]は `network.cfg` の `browser-home`)
- 参照実装のサーバに置いたもの: `https://<ホスト>/docs/lua-api/index.md`(検索もできる)
