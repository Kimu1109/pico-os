#!/usr/bin/env python3
"""
reference_server.py
-------------------
docs/spec/PROTOCOL.md (pico-os ドキュメントサーバ プロトコル v1) の参照実装。

「文章だけの仕様は必ず解釈が割れる」ので、動く実装を仕様と一緒に置いておくためのもの。
pico-os 側の開発相手(PCビルドから叩く先)も兼ねる。

標準ライブラリのみで動く。外部依存なし。

    python3 script/tools/reference_server.py                      # examples/ を配る
    python3 script/tools/reference_server.py --root ~/docs --port 8080
    python3 script/tools/reference_server.py --check              # 文書がクライアントの上限に
                                                            # 収まっているか検査して終了
    python3 script/tools/reference_server.py --no-search          # 検索非対応サーバの再現
    python3 script/tools/reference_server.py --no-discovery       # 素の静的サーバの再現

    # 手元(127.0.0.1)で立て、Apache の後ろから https://example.com/docs/ として公開する
    # (手順は server/docs/README.md)
    python3 script/tools/reference_server.py --root ~/docs --host 127.0.0.1 --port 8090 \
        --base-path /docs --home /index.md --trust-proxy

実装しているエンドポイント:
    GET /.well-known/pico-os   サーバ情報(TSV)
    GET /<path>                文書・画像などの配信(条件付きGET対応)
    GET /v1/search?q=...       全文検索(TSV)
    GET /v1/manifest           全文書の検証子一覧(TSV, パス昇順)

プロトコル上の約束のうち、実装で落としやすいもの:
    - 応答本文は必ず Content-Length を付けて送る(chunked は禁止)
    - 圧縮しない(クライアントは Accept-Encoding を送らない)
    - TSVの各フィールドからタブ・CR・LFを除去する(エスケープの仕組みが無いため)
    - manifest は path の昇順(UTF-8バイト列の辞書順)で返す
    - 検索結果の version 列は ETag と同じ値にする
    - --base-path のときは、返すパス(home・search・manifest・検索結果・マニフェストの path・
      / の転送先)を全部ベースパス付きにする(クライアントはそのまま GET するため)。
      要求のパスの頭にベースパスが付いていれば外し、付いていなければ(Apache が外したとき)そのまま扱う
"""

import argparse
import hashlib
import http.server
import mimetypes
import os
import posixpath
import re
import socketserver
import sys
import unicodedata
import urllib.parse
from email.utils import formatdate, parsedate_to_datetime

PROTOCOL_VERSION = 1

# docs/spec/PROTOCOL.md 「制限値の一覧」より。クライアント側の実装上の上限。
LIMIT_DOC_BYTES = 8192
LIMIT_BLOCK_BYTES = 512
LIMIT_BLOCKS = 128
LIMIT_TABLE_COLS = 4
LIMIT_PATH_BYTES = 255
LIMIT_SEARCH_RESULTS = 50  # サーバ側の上限。クライアントは20以下しか要求しない

DOC_SUFFIXES = (".md", ".markdown")
DISCOVERY_PATH = "/.well-known/pico-os"


def normalize_base_path(s):
    """ベースパスを「/docs」の形(頭に /、末尾に / なし。ルートは空文字)へ揃える。不正なら ValueError。"""
    s = (s or "").strip().strip("/")
    if not s:
        return ""
    parts = s.split("/")
    for part in parts:
        if part in (".", "..") or not re.fullmatch(r"[A-Za-z0-9._~-]+", part):
            raise ValueError("ベースパスに使えない文字があります: %r" % s)
    return "/" + "/".join(parts)


# ---------------------------------------------------------------- ユーティリティ

def tsv_field(value):
    """TSVの1フィールドとして安全な文字列にする。

    プロトコルはエスケープの仕組みを持たない(クライアントのパーサを単純に保つため)ので、
    区切りに使う文字はサーバ側で潰しておく必要がある。
    """
    if value is None:
        return ""
    return re.sub(r"[\t\r\n]+", " ", str(value)).strip()


def tsv_line(*fields):
    return "\t".join(tsv_field(f) for f in fields) + "\n"


def compute_etag(data: bytes) -> str:
    """内容が同じなら同じ値、変われば別の値になりさえすればよい(docs/spec/PROTOCOL.md)。"""
    return hashlib.sha1(data).hexdigest()[:16]


def strip_front_matter(text: str):
    """先頭のYAMLフロントマターを取り除き、(本文, メタ辞書) を返す。

    クライアントは skipFrontMatter() で読み飛ばすので、サーバ側でも
    タイトル抽出や検索の対象から外して挙動を揃える。
    """
    lines = text.split("\n")
    if not lines or lines[0].strip() != "---":
        return text, {}

    meta = {}
    for i in range(1, len(lines)):
        stripped = lines[i].strip()
        if stripped in ("---", "..."):
            for raw in lines[1:i]:
                if ":" not in raw:
                    continue
                key, _, value = raw.partition(":")
                meta[key.strip().lower()] = value.strip().strip("\"'")
            return "\n".join(lines[i + 1:]), meta

    # 終端フェンスが無い場合は何も取り除かない(クライアントも同じ安全側の判断をする)
    return text, {}


def extract_title(text: str, fallback: str) -> str:
    """フロントマターの title、無ければ最初の見出し、それも無ければファイル名。"""
    body, meta = strip_front_matter(text)
    if meta.get("title"):
        return meta["title"]
    for line in body.split("\n"):
        stripped = line.strip()
        if stripped.startswith("#"):
            title = stripped.lstrip("#").strip()
            if title:
                return title
    return fallback


def fold(text: str) -> str:
    """検索用の正規化。全角/半角と大文字/小文字の違いを吸収する。

    日本語は単語分割せず部分一致で引く(形態素解析を入れると標準ライブラリで
    収まらなくなるうえ、クライアントが求めているのは素朴な一致で足りる)。
    """
    return unicodedata.normalize("NFKC", text).casefold()


def make_snippet(body: str, needle_folded: str, width: int = 80) -> str:
    """一致箇所の周辺を切り出す。列4(任意)用。"""
    folded = fold(body)
    pos = folded.find(needle_folded)
    if pos < 0:
        return tsv_field(body[:width])

    start = max(0, pos - width // 3)
    end = min(len(body), pos + width)
    snippet = body[start:end]
    snippet = re.sub(r"\s+", " ", snippet).strip()
    if start > 0:
        snippet = "…" + snippet
    if end < len(body):
        snippet = snippet + "…"
    return snippet


# ---------------------------------------------------------------- 文書の索引

class Document:
    __slots__ = ("url_path", "fs_path", "mtime", "size", "etag", "title", "body", "raw")

    def __init__(self, url_path, fs_path, mtime, size, etag, title, body, raw):
        self.url_path = url_path   # 必ず "/" 始まりのサーバ絶対パス
        self.fs_path = fs_path
        self.mtime = mtime
        self.size = size
        self.etag = etag
        self.title = title
        self.body = body           # フロントマターを除いた本文(検索対象)
        self.raw = raw             # 配信する生バイト列


class DocIndex:
    """doc root 以下の Markdown を索引する。

    ファイルの (mtime, size) が変わったものだけ読み直す。参照実装なので
    inotify のような凝ったことはせず、リクエストのたびにディレクトリを歩く。
    """

    def __init__(self, root):
        self.root = os.path.abspath(root)
        self._docs = {}   # url_path -> Document
        self._stamp = {}  # url_path -> (mtime, size)

    def refresh(self):
        seen = set()
        for dirpath, dirnames, filenames in os.walk(self.root):
            dirnames[:] = [d for d in dirnames if not d.startswith(".")]
            for name in sorted(filenames):
                if not name.lower().endswith(DOC_SUFFIXES):
                    continue
                fs_path = os.path.join(dirpath, name)
                rel = os.path.relpath(fs_path, self.root).replace(os.sep, "/")
                url_path = "/" + rel
                seen.add(url_path)

                try:
                    st = os.stat(fs_path)
                except OSError:
                    continue
                stamp = (st.st_mtime, st.st_size)
                if self._stamp.get(url_path) == stamp:
                    continue  # 変わっていないので読み直さない

                try:
                    with open(fs_path, "rb") as f:
                        raw = f.read()
                except OSError:
                    continue

                text = raw.decode("utf-8", errors="replace")
                body, _ = strip_front_matter(text)
                self._docs[url_path] = Document(
                    url_path=url_path,
                    fs_path=fs_path,
                    mtime=st.st_mtime,
                    size=st.st_size,
                    etag=compute_etag(raw),
                    title=extract_title(text, os.path.splitext(name)[0]),
                    body=body,
                    raw=raw,
                )
                self._stamp[url_path] = stamp

        for gone in set(self._docs) - seen:
            del self._docs[gone]
            self._stamp.pop(gone, None)

        return self._docs

    def all(self):
        return self.refresh()

    def search(self, query, limit, offset):
        docs = self.refresh()
        needle = fold(query)
        if not needle:
            return []

        hits = []
        for doc in docs.values():
            title_hit = needle in fold(doc.title)
            body_count = fold(doc.body).count(needle)
            if not title_hit and body_count == 0:
                continue
            # タイトル一致を強く、本文は出現回数で。素朴だが順位付けはサーバの責務
            score = (100 if title_hit else 0) + body_count
            hits.append((score, doc))

        # 同点はパス順にして、同じ問い合わせが常に同じ順序になるようにする
        hits.sort(key=lambda pair: (-pair[0], pair[1].url_path.encode("utf-8")))
        return [doc for _, doc in hits[offset:offset + limit]]


# ---------------------------------------------------------------- 文書の検査

# ---------------------------------------------------------------- 上限の検査(--check)
#
# クライアント(src/gui/widgets/apps/MarkdownView.cpp)の parseBlocks() を写して、
# 文書がいくつのブロックになり、どこが本当に切れるかを数える。空行で区切っただけの概算だと
# 箇条書き・表・コードブロックも1つの「段落」に数えてしまい、切れない長い段落まで警告していた。
# クライアントの解釈を変えたらここも合わせること(docs/spec/PROTOCOL.md「制限値の一覧」)。

# 1ブロックの器(FixedString<kMdBlockTextBytes>)に入る文字数。終端の分だけ1少ない
LIMIT_BLOCK_TEXT = LIMIT_BLOCK_BYTES - 1
LIMIT_LIST_LEVELS = 8  # kMaxListLevels(引用の深さの上限にも使う)

# ImageCodec は先頭の数バイトで BMP/JPEG/PNG を見分け、どれでもなければ .pimg として読む。
# 拡張子の無いURLでも中身がこれらなら表示できるので、「読めないと分かっている形式」だけを指摘する
UNSUPPORTED_IMAGE_SUFFIXES = (".gif", ".webp", ".svg", ".avif", ".heic", ".tif", ".tiff", ".ico")


class MdBlock:
    """parseBlocks() が作る1ブロック。検査に要るものだけを持つ。"""
    __slots__ = ("kind", "offset", "text_bytes", "cells", "table_cols", "url")

    def __init__(self, kind, offset, text_bytes=0, cells=None, table_cols=0, url=None):
        self.kind = kind               # heading/paragraph/code/list/quote/link/image/table/rule
        self.offset = offset           # 文書の先頭からのバイト位置(行番号を出すため)
        self.text_bytes = text_bytes   # Label に入れる表示用テキストの長さ(切れるかどうかの判定用)
        self.cells = cells or []       # 表の行: 各セルの (位置, 長さ)。\\| を区切りにしない
        self.table_cols = table_cols   # 表の行: 区切り行の列数(4へ丸める前)
        self.url = url                 # 画像: 参照先


def _inline_len(raw: bytes) -> int:
    """applyInlineMarkdown() の結果の長さ。`x`→~x~ は同じ長さ、[t](u)→_t_ は短くなる。"""
    n, i, out = len(raw), 0, 0
    while i < n:
        c = raw[i]
        if c == 0x60:  # `
            close, nl = raw.find(b"`", i + 1), raw.find(b"\n", i + 1)
            if close != -1 and (nl == -1 or close < nl):
                out += close - i + 1
                i = close + 1
                continue
        elif c == 0x5B:  # [
            cb, nl1 = raw.find(b"]", i + 1), raw.find(b"\n", i + 1)
            if cb != -1 and (nl1 == -1 or cb < nl1) and cb + 1 < n and raw[cb + 1] == 0x28:
                cp, nl2 = raw.find(b")", cb + 2), raw.find(b"\n", cb + 2)
                if cp != -1 and (nl2 == -1 or cp < nl2):
                    out += 2 + (cb - (i + 1))
                    i = cp + 1
                    continue
        out += 1
        i += 1
    return out


def _skip_front_matter(t: bytes) -> int:
    """skipFrontMatter(): 先頭行が --- で、後に --- か ... の行があれば、その次の位置を返す。"""
    nl = t.find(b"\n")
    first_end = len(t) if nl == -1 else nl
    if t[:first_end].strip(b" ") != b"---":
        return 0
    pos = len(t) if first_end == len(t) else first_end + 1
    while pos <= len(t):
        nl = t.find(b"\n", pos)
        line_end = len(t) if nl == -1 else nl
        if t[pos:line_end].strip(b" ") in (b"---", b"..."):
            return len(t) if line_end == len(t) else line_end + 1
        if nl == -1:
            break
        pos = nl + 1
    return 0


def _trim_row(t: bytes, s: int, e: int):
    """テーブルの行の先頭/末尾の空白と | を外した範囲(tryParseTableDelimiterRow/splitTableRow 共通)。"""
    while s < e and t[s] == 0x20:
        s += 1
    if s < e and t[s] == 0x7C:
        s += 1
    while e > s and t[e - 1] in (0x20, 0x0D):
        e -= 1
    if e > s and t[e - 1] == 0x7C:
        e -= 1
    return s, e


def _delimiter_cols(t: bytes, s: int, e: int) -> int:
    """tryParseTableDelimiterRow(): 区切り行なら列数(丸める前)、違えば0。"""
    s, e = _trim_row(t, s, e)
    if s >= e:
        return 0
    cols = 0
    for cell in t[s:e].split(b"|"):
        cell = cell.strip(b" ")
        if cell.startswith(b":"):
            cell = cell[1:]
        if cell.endswith(b":"):
            cell = cell[:-1]
        if not cell or cell.strip(b"-"):
            return 0
        cols += 1
    return cols


def _split_row(t: bytes, s: int, e: int):
    """splitTableRow(): セルの (位置, 長さ) の並び。直前が \\ の | は区切りにしない。"""
    s, e = _trim_row(t, s, e)
    if s > e:
        s = e
    cells, cell_start = [], s
    for i in range(s, e + 1):
        at_end = i == e
        is_pipe = not at_end and t[i] == 0x7C
        escaped = is_pipe and i > cell_start and t[i - 1] == 0x5C
        if at_end or (is_pipe and not escaped):
            cs, ce = cell_start, i
            while cs < ce and t[cs] == 0x20:
                cs += 1
            while ce > cs and t[ce - 1] == 0x20:
                ce -= 1
            cells.append((cs, ce - cs))
            cell_start = i + 1
    return cells


def _list_item(t: bytes, s: int, e: int):
    """tryParseListItem(): リスト項目なら (表示の前置きの長さ, 中身の開始位置)、違えば None。"""
    i = s
    while i < e and t[i] == 0x20:
        i += 1
    if i >= e:
        return None
    c = t[i]
    if c in b"-*+" and i + 1 < e and t[i + 1] == 0x20:
        cs = i + 1
        while cs < e and t[cs] == 0x20:
            cs += 1
        if cs + 3 <= e and t[cs] == 0x5B and t[cs + 1] in b" xX" and t[cs + 2] == 0x5D:
            after = cs + 3
            if after == e or t[after] == 0x20:
                return 0, (after if after == e else after + 1)  # チェックボックスは前置き無し(アイコン)
        return 2, cs  # "- "
    j = i
    while j < e and 0x30 <= t[j] <= 0x39:
        j += 1
    if j > i and j < e and t[j] == 0x2E and j + 1 < e and t[j + 1] == 0x20:
        cs = j + 1
        while cs < e and t[cs] == 0x20:
            cs += 1
        # 実際の番号は数え直した値だが、桁数はほぼ同じなので元の数字で見積もる
        return len(str(int(t[i:j]))) + 2, cs  # "N. "
    return None


def _thematic_break(t: bytes, s: int, e: int) -> bool:
    i, lead = s, 0
    while i < e and t[i] == 0x20 and lead < 3:
        i += 1
        lead += 1
    if i >= e or t[i] not in b"*-_":
        return False
    marker, count = t[i], 0
    for c in t[i:e]:
        if c == marker:
            count += 1
        elif c not in b" \t\r":
            return False
    return count >= 3


def _blockquote(t: bytes, s: int, e: int):
    """tryParseBlockquote(): 引用行なら中身の開始位置、違えば None。"""
    i, lead = s, 0
    while i < e and t[i] == 0x20 and lead < 3:
        i += 1
        lead += 1
    if i >= e or t[i] != 0x3E:
        return None
    while i < e and t[i] == 0x3E:
        i += 1
        if i < e and t[i] == 0x20:
            i += 1
    return i


def _whole_line_link(t: bytes, s: int, e: int):
    """行全体が [text](url) なら text の長さ、違えば None。"""
    if e - s < 4 or t[s] != 0x5B:
        return None
    cb = t.find(b"]", s)
    if cb == -1 or cb >= e or cb + 1 >= e or t[cb + 1] != 0x28:
        return None
    cp = t.find(b")", cb)
    if cp == -1 or cp >= e or cp != e - 1:
        return None
    return cb - (s + 1)


def parse_blocks(t: bytes):
    """MarkdownView::parseBlocks() の写し。クライアントは LIMIT_BLOCKS で止めるが、ここでは最後まで数える。"""
    blocks = []
    n = len(t)
    pos = _skip_front_matter(t)
    para = [-1]

    def push_split(kind, start, end):
        # pushSplitBlock(): LIMIT_BLOCK_TEXT を超える分を行の境目(無ければUTF-8の文字の境目)で分ける
        while start < end:
            chunk_end = nxt = end
            if end - start > LIMIT_BLOCK_TEXT:
                cut = -1
                for i in range(start + LIMIT_BLOCK_TEXT, start, -1):
                    if t[i] == 0x0A:
                        cut = i
                        break
                if cut > start:
                    chunk_end, nxt = cut, cut + 1
                else:
                    c = start + LIMIT_BLOCK_TEXT
                    while c > start and (t[c] & 0xC0) == 0x80:
                        c -= 1
                    if c <= start:
                        c = start + LIMIT_BLOCK_TEXT
                    chunk_end = nxt = c
            blocks.append(MdBlock(kind, start, chunk_end - start))
            start = nxt

    def flush(end_pos):
        if para[0] >= 0 and end_pos > para[0]:
            push_split("paragraph", para[0], end_pos)
        para[0] = -1

    def single(kind, off, raw, prefix, inline=True):
        # 1行で完結する要素: 元の文字列を器へ写す時点と、記法を変換して前置きを付けた後の2か所で
        # LIMIT_BLOCK_TEXT を超えた分が切れる。元が超えていればその長さを、でなければ変換後の長さを持つ
        shown = prefix + (_inline_len(raw[:LIMIT_BLOCK_TEXT]) if inline else len(raw))
        blocks.append(MdBlock(kind, off, max(len(raw), shown) if len(raw) > LIMIT_BLOCK_TEXT else shown))

    while pos < n:
        nl = t.find(b"\n", pos)
        line_end = n if nl == -1 else nl
        line_len = line_end - pos
        next_pos = n if nl == -1 else nl + 1
        prev = pos - 1 if pos > 0 else pos
        blank = not t[pos:line_end].strip(b" \t\r")

        if not blank and line_len >= 3 and t[pos:pos + 3] == b"```":
            flush(prev)
            content_start = next_pos
            search, fence_start, fence_end = content_start, -1, -1
            while search <= n:
                inl = t.find(b"\n", search)
                ile = n if inl == -1 else inl
                if ile - search >= 3 and t[search:search + 3] == b"```":
                    fence_start, fence_end = search, ile
                    break
                if inl == -1:
                    break
                search = inl + 1
            if fence_start != -1:
                content_end = fence_start - 1 if fence_start > content_start else content_start
            else:
                content_end = n
            if content_end > content_start:
                push_split("code", content_start, content_end)
            else:
                blocks.append(MdBlock("code", content_start))
            pos = n if fence_end in (-1, n) else fence_end + 1
            continue

        table_cols, delim_end = 0, -1
        pipe = t.find(b"|", pos)
        if not blank and pipe != -1 and pipe < line_end and line_end < n:
            dnl = t.find(b"\n", line_end + 1)
            delim_end = n if dnl == -1 else dnl
            table_cols = _delimiter_cols(t, line_end + 1, delim_end)

        if blank:
            flush(prev)
        elif _thematic_break(t, pos, line_end):
            flush(prev)
            blocks.append(MdBlock("rule", pos))
        elif line_len >= 2 and t[pos] == 0x23:  # #
            flush(prev)
            i, level = pos, 0
            while i < line_end and t[i] == 0x23 and level < 3:
                i += 1
                level += 1
            while i < line_end and t[i] == 0x20:
                i += 1
            single("heading", pos, t[i:line_end], 4)  # "**" + 見出し + "**"
        elif line_len >= 2 and t[pos:pos + 2] == b"![":
            flush(prev)
            p_open, p_close = t.find(b"(", pos), t.find(b")", pos)
            if p_open != -1 and p_close != -1 and p_open < line_end and p_close <= line_end:
                url = t[p_open + 1:p_close].decode("utf-8", "replace")
                blocks.append(MdBlock("image", pos, url=url))
        elif table_cols:
            flush(prev)
            row_s, row_e = pos, line_end
            while True:
                blocks.append(MdBlock("table", row_s, cells=_split_row(t, row_s, row_e),
                                      table_cols=table_cols))
                if row_s == pos:
                    row_s = n if delim_end == n else delim_end + 1  # 区切り行を読み飛ばす
                else:
                    row_s = n if row_e == n else row_e + 1
                if row_s >= n:
                    break
                rnl = t.find(b"\n", row_s)
                row_e = n if rnl == -1 else rnl
                if not t[row_s:row_e].strip(b" \t\r") or b"|" not in t[row_s:row_e]:
                    break  # 空行か | の無い行で表は終わる
            pos = row_s
            continue
        else:
            q = _blockquote(t, pos, line_end)
            li = None if q is not None else _list_item(t, pos, line_end)
            if q is not None:
                flush(prev)
                single("quote", pos, t[q:line_end], 0)
            elif li is not None:
                flush(prev)
                single("list", pos, t[li[1]:line_end], li[0])
            else:
                link = _whole_line_link(t, pos, line_end)
                if link is not None:
                    flush(prev)
                    single("link", pos, t[pos + 1:pos + 1 + link], 2, inline=False)  # "_" + 文字 + "_"
                elif para[0] < 0:
                    para[0] = pos
        pos = next_pos
    flush(n)
    return blocks


BLOCK_KIND_NAMES = {"heading": "見出し", "list": "リスト項目", "quote": "引用", "link": "リンク行"}


def client_source(raw: bytes) -> bytes:
    """クライアントが読む範囲。doc_text(FixedString<kMdMaxSourceBytes>)は終端の分だけ1少ない
    LIMIT_DOC_BYTES - 1 バイトまでで、切るときはUTF-8の文字の途中で終わらないよう文字の頭まで戻す。"""
    n = LIMIT_DOC_BYTES - 1
    if len(raw) <= n:
        return raw
    while n > 0 and (raw[n] & 0xC0) == 0x80:
        n -= 1
    return raw[:n]


def check_document(raw: bytes):
    """1文書ぶんの指摘(文字列のリスト)とブロック数を返す。本当に切れる・表示されないものだけを指摘する。"""
    notes = []
    text = client_source(raw)
    if raw[len(text):].strip():  # 末尾の改行や空白だけが落ちるのは困らない
        notes.append("サイズ %dB > %dB (%d行目の途中から後が切り捨てられます)"
                     % (len(raw), LIMIT_DOC_BYTES, text.count(b"\n") + 1))
    blocks = parse_blocks(text)

    def line_of(off):
        return text.count(b"\n", 0, off) + 1

    if len(blocks) > LIMIT_BLOCKS:
        notes.append("ブロック数 %d > %d (%d行目から後が表示されません。長い段落・コードは%dBごとに1ブロック)"
                     % (len(blocks), LIMIT_BLOCKS, line_of(blocks[LIMIT_BLOCKS].offset), LIMIT_BLOCK_TEXT))

    long_items = []
    for b in blocks:
        if b.kind in BLOCK_KIND_NAMES and b.text_bytes > LIMIT_BLOCK_TEXT:
            long_items.append("%d行目の%s %dB" % (line_of(b.offset), BLOCK_KIND_NAMES[b.kind], b.text_bytes))
        elif b.kind == "table":
            for off, length in b.cells[:min(b.table_cols, LIMIT_TABLE_COLS)]:  # 右の切り捨て分は見ない
                shown = length - text.count(b"\\|", off, off + length)  # \\| は | に戻してから器へ入れる
                if length > LIMIT_BLOCK_TEXT or shown > LIMIT_BLOCK_TEXT:
                    long_items.append("%d行目の表のセル %dB" % (line_of(b.offset), length))
    if long_items:
        shown = ", ".join(long_items[:5]) + (" ほか%d件" % (len(long_items) - 5) if len(long_items) > 5 else "")
        notes.append("1行で%dBを超える要素があります(途中で切れます): %s" % (LIMIT_BLOCK_TEXT, shown))

    for b in blocks:
        if b.kind == "table" and max(b.table_cols, len(b.cells)) > LIMIT_TABLE_COLS:
            notes.append("%d行目に%d列のテーブルがあります > %d列 (%d列目から右が切り捨てられます)"
                         % (line_of(b.offset), max(b.table_cols, len(b.cells)), LIMIT_TABLE_COLS,
                            LIMIT_TABLE_COLS + 1))
            break

    for b in blocks:
        if b.kind != "image":
            continue
        ref = b.url.strip().split("#", 1)[0].split("?", 1)[0]
        if ref.lower().endswith(UNSUPPORTED_IMAGE_SUFFIXES):
            notes.append("%d行目の画像 %s は表示できない形式です (使えるのは .pimg .png .jpg .bmp)"
                         % (line_of(b.offset), b.url))
            break
    return notes, len(blocks)


def check_documents(index, out=sys.stdout):
    """文書がクライアントの上限に収まっているかを調べる。--check 用。

    上限を超えても配信はできる(クライアントが切り捨てる)が、
    書いた人が気付けないと「後半が消えた」という形で表面化するため。
    クライアントが分けて表示できるもの(長い段落・コードブロック)は指摘しない。
    """
    docs = index.all()
    if not docs:
        print("文書が1件も見つかりません: %s" % index.root, file=out)
        return 1

    problems = 0
    for url_path in sorted(docs, key=lambda p: p.encode("utf-8")):
        doc = docs[url_path]
        notes, nblocks = check_document(doc.raw)

        if len(url_path.encode("utf-8")) > LIMIT_PATH_BYTES:
            notes.append("パス長 %dB > %dB (クライアントが取得しません)"
                         % (len(url_path.encode("utf-8")), LIMIT_PATH_BYTES))

        if notes:
            problems += 1
            print("[NG] %s" % url_path, file=out)
            for note in notes:
                print("       - %s" % note, file=out)
        else:
            print("[OK] %s  (%dB, %dブロック, %s)" % (url_path, len(doc.raw), nblocks, doc.title), file=out)

    print("", file=out)
    print("%d件中 %d件に指摘があります。" % (len(docs), problems), file=out)
    return 1 if problems else 0


# ---------------------------------------------------------------- HTTPハンドラ

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "picoos-reference/1"

    # --- 応答の送出 ---------------------------------------------------

    def _send(self, status, body=b"", content_type="text/plain; charset=utf-8",
              extra_headers=None):
        """本文を必ず Content-Length 付きで送る。

        chunked も圧縮も使わない(プロトコルで禁止している)。
        """
        if isinstance(body, str):
            body = body.encode("utf-8")

        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        for key, value in (extra_headers or {}).items():
            self.send_header(key, value)
        self.end_headers()
        if self.command != "HEAD" and body:
            self.wfile.write(body)
        self.close_connection = True

    def _send_tsv(self, status, text, extra_headers=None):
        self._send(status, text, "text/plain; charset=utf-8", extra_headers)

    def _send_error_text(self, status, message):
        self._send(status, message + "\n")

    # --- 条件付きGET ---------------------------------------------------

    def _not_modified(self, etag, mtime):
        """If-None-Match / If-Modified-Since を見て 304 にできるか判定する。"""
        inm = self.headers.get("If-None-Match")
        if inm:
            for candidate in inm.split(","):
                candidate = candidate.strip()
                if candidate.startswith("W/"):
                    candidate = candidate[2:]
                candidate = candidate.strip('"')
                if candidate == etag or candidate == "*":
                    return True
            # ETagが提示されたなら日付は見ない(ETagのほうが強い)
            return False

        ims = self.headers.get("If-Modified-Since")
        if ims:
            try:
                since = parsedate_to_datetime(ims).timestamp()
            except (TypeError, ValueError):
                return False
            # HTTP-dateは秒精度なので切り捨てて比較する
            return int(mtime) <= int(since)

        return False

    # --- ルーティング ---------------------------------------------------

    def do_HEAD(self):
        self.do_GET()

    def _parse_request_target(self):
        """リクエストラインをバイト列に戻してから解釈する。

        http.server は受信したバイト列を latin-1 で文字列化するため、
        パーセントエンコードされていない生のUTF-8(日本語のパスや検索語)が
        そのままでは文字化けする。仕様上クライアントはURLエンコードして送るが、
        参照実装としては素の状態でも取り違えないようにしておく。
        """
        # 分解は文字列のまま行う(urlsplitはバイト列を渡すと内部でASCIIデコードし、
        # 非ASCIIバイトで例外になる)。各成分をlatin-1でバイト列へ戻してから
        # パーセントデコードし、UTF-8として解釈する。
        parts = urllib.parse.urlsplit(self.path)

        raw_path = parts.path.encode("latin-1", "replace")
        path = urllib.parse.unquote_to_bytes(raw_path).decode("utf-8", "replace")

        query = {}
        raw_query = parts.query.encode("latin-1", "replace")
        for pair in raw_query.split(b"&"):
            if not pair:
                continue
            raw_key, _, raw_value = pair.partition(b"=")
            key = self._decode_component(raw_key)
            value = self._decode_component(raw_value)
            query.setdefault(key, []).append(value)

        return path, query

    @staticmethod
    def _decode_component(raw):
        return urllib.parse.unquote_to_bytes(raw.replace(b"+", b" ")).decode("utf-8", "replace")

    def do_GET(self):
        try:
            self._route()
        except Exception as exc:  # 壊れた要求でサーバごと落とさない
            self.log_message("error: %s", exc)
            try:
                self._send_error_text(500, "internal server error")
            except Exception:
                pass

    def _public(self, path):
        """文書ルートの中のパス("/a.md")を、クライアントから見えるパス("/docs/a.md")にする。"""
        return self.server.opts.base_path + path

    def _route(self):
        path, query = self._parse_request_target()

        # ベースパスを外す。「/docs」だけで来たら「/docs/」へ回す(文書中の相対リンクが狂わないように)。
        # 頭に付いていなければ、前のプロキシが外して渡したものとしてそのまま扱う
        base = self.server.opts.base_path
        if base:
            if path == base:
                return self._send(301, b"", extra_headers={"Location": base + "/"})
            if path.startswith(base + "/"):
                path = path[len(base):]

        if path == DISCOVERY_PATH:
            return self.handle_discovery()
        if self.server.opts.search_path and path == self.server.opts.search_path:
            return self.handle_search(query)
        if self.server.opts.manifest_path and path == self.server.opts.manifest_path:
            return self.handle_manifest()
        if path == "/":
            return self.handle_root()
        return self.handle_file(path)

    def do_POST(self):
        self._send_error_text(405, "GET のみ対応しています")

    # --- 各エンドポイント -------------------------------------------------

    def handle_discovery(self):
        opts = self.server.opts
        if not opts.discovery:
            # 素の静的ファイルサーバの再現。クライアントは検索を無効化して続行する
            return self._send_error_text(404, "not found")

        lines = [tsv_line("version", PROTOCOL_VERSION)]
        if opts.name:
            lines.append(tsv_line("name", opts.name))
        if opts.home:
            lines.append(tsv_line("home", self._public(opts.home)))
        if opts.search_path:
            lines.append(tsv_line("search", self._public(opts.search_path)))
        if opts.manifest_path:
            lines.append(tsv_line("manifest", self._public(opts.manifest_path)))

        body = "".join(lines).encode("utf-8")
        etag = compute_etag(body)
        if self._not_modified(etag, 0):
            return self._send(304, b"", extra_headers={"ETag": '"%s"' % etag})
        self._send_tsv(200, body, {"ETag": '"%s"' % etag})

    def handle_root(self):
        home = self.server.opts.home
        if home:
            # リダイレクトの追従もここで試せるようにしておく
            return self._send(302, b"", extra_headers={"Location": self._public(home)})
        self._send_error_text(404, "home が設定されていません")

    def handle_search(self, query):
        values = query.get("q") or []
        if not values:
            return self._send_error_text(400, "q が指定されていません")

        q = values[0]
        limit = self._int_param(query, "limit", 10, 1, LIMIT_SEARCH_RESULTS)
        offset = self._int_param(query, "offset", 0, 0, 100000)

        hits = self.server.index.search(q, limit, offset)
        # 一致0件は404ではなく200+空本文(プロトコルで規定)
        body = "".join(
            tsv_line(self._public(doc.url_path), doc.title, doc.etag,
                     make_snippet(doc.body, fold(q)))
            for doc in hits
        )
        self._send_tsv(200, body)

    def handle_manifest(self):
        docs = self.server.index.all()
        # パスの昇順(UTF-8バイト列の辞書順)。クライアントは自分の目録と
        # 先頭から突き合わせるため、順序が崩れると比較できない
        ordered = sorted(docs.values(), key=lambda d: d.url_path.encode("utf-8"))
        # ベースパスは全部に同じものが付くので、付けても順序は崩れない
        body = "".join(tsv_line(self._public(doc.url_path), doc.etag) for doc in ordered).encode("utf-8")

        etag = compute_etag(body)
        if self._not_modified(etag, 0):
            return self._send(304, b"", extra_headers={"ETag": '"%s"' % etag})
        self._send_tsv(200, body, {"ETag": '"%s"' % etag})

    def handle_file(self, path):
        fs_path = self._resolve(path)
        if fs_path is None:
            return self._send_error_text(404, "not found")
        if not os.path.isfile(fs_path):
            return self._send_error_text(404, "not found")

        try:
            st = os.stat(fs_path)
            with open(fs_path, "rb") as f:
                data = f.read()
        except OSError:
            return self._send_error_text(404, "not found")

        etag = compute_etag(data)
        headers = {
            "ETag": '"%s"' % etag,
            "Last-Modified": formatdate(st.st_mtime, usegmt=True),
        }
        if self._not_modified(etag, st.st_mtime):
            return self._send(304, b"", extra_headers=headers)

        lower = fs_path.lower()
        if lower.endswith(DOC_SUFFIXES):
            content_type = "text/markdown; charset=utf-8"
            if len(data) > LIMIT_DOC_BYTES:
                self.log_message("warning: %s は %dB で上限(%dB)を超えています",
                                 path, len(data), LIMIT_DOC_BYTES)
        elif lower.endswith(".pimg"):
            content_type = "application/octet-stream"
        else:
            content_type = mimetypes.guess_type(fs_path)[0] or "application/octet-stream"

        self._send(200, data, content_type, headers)

    # --- 補助 -----------------------------------------------------------

    def _int_param(self, query, key, default, lo, hi):
        values = query.get(key) or []
        if not values:
            return default
        try:
            value = int(values[0])
        except ValueError:
            return default
        return max(lo, min(hi, value))

    def _resolve(self, path):
        """URLパスをdoc root配下の実パスへ。root外へ出る指定はNoneを返す。"""
        normalized = posixpath.normpath(path)
        if not normalized.startswith("/"):
            return None
        parts = [p for p in normalized.split("/") if p and p != "."]
        if any(p == ".." for p in parts):
            return None

        root = self.server.index.root
        fs_path = os.path.join(root, *parts) if parts else root
        real = os.path.realpath(fs_path)
        if real != os.path.realpath(root) and not real.startswith(os.path.realpath(root) + os.sep):
            return None
        return real

    def client_ip(self):
        """送り元のIP(ログ用)。--trust-proxy のときは X-Forwarded-For の一番右(Apache が見た相手)。"""
        if self.server.opts.trust_proxy and hasattr(self, "headers"):
            last = (self.headers.get("X-Forwarded-For") or "").split(",")[-1].strip()
            if last:
                return last
        return self.client_address[0]

    def log_message(self, fmt, *args):
        sys.stderr.write("%s - %s\n" % (self.client_ip(), fmt % args))


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, addr, handler, index, opts):
        super().__init__(addr, handler)
        self.index = index
        self.opts = opts


# ---------------------------------------------------------------- エントリポイント

def main(argv=None):
    repo_root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

    parser = argparse.ArgumentParser(
        description="pico-os ドキュメントサーバ プロトコル v1 の参照実装 (docs/spec/PROTOCOL.md)")
    parser.add_argument("--root", default=os.path.join(repo_root, "examples"),
                        help="配る文書のディレクトリ (既定: リポジトリの examples/)")
    parser.add_argument("--host", default="0.0.0.0", help="待ち受けアドレス")
    parser.add_argument("--port", type=int, default=8080, help="待ち受けポート")
    parser.add_argument("--name", default="pico-os reference server",
                        help="discoveryで返すサーバ名")
    parser.add_argument("--home", default="", help="discoveryで返すホーム文書のパス")
    parser.add_argument("--no-discovery", action="store_true",
                        help="/.well-known/pico-os を404にする(素の静的サーバの再現)")
    parser.add_argument("--no-search", action="store_true",
                        help="検索を提供しない(検索非対応サーバの再現)")
    parser.add_argument("--no-manifest", action="store_true",
                        help="マニフェストを提供しない")
    parser.add_argument("--base-path", default="",
                        help="公開するパス(例: /docs → https://example.com/docs/)。既定はルート")
    parser.add_argument("--trust-proxy", action="store_true",
                        help="前に立つ Apache 等の X-Forwarded-For をログの送り元に使う")
    parser.add_argument("--check", action="store_true",
                        help="文書がクライアントの上限に収まっているか検査して終了する")
    opts = parser.parse_args(argv)

    if not os.path.isdir(opts.root):
        print("ディレクトリがありません: %s" % opts.root, file=sys.stderr)
        return 2

    index = DocIndex(opts.root)

    if opts.check:
        return check_documents(index)

    try:
        opts.base_path = normalize_base_path(opts.base_path)
    except ValueError as e:
        print(str(e), file=sys.stderr)
        return 2
    if opts.home and not opts.home.startswith("/"):
        opts.home = "/" + opts.home

    opts.discovery = not opts.no_discovery
    opts.search_path = None if opts.no_search else "/v1/search"
    opts.manifest_path = None if opts.no_manifest else "/v1/manifest"

    # 起動時に一度索引を作る(件数と上限超過をその場で知らせる)
    docs = index.all()
    oversized = [p for p, d in docs.items() if len(d.raw) > LIMIT_DOC_BYTES]

    print("pico-os reference server (protocol v%d)" % PROTOCOL_VERSION)
    print("  文書ルート : %s (%d件)" % (index.root, len(docs)))
    base = opts.base_path
    print("  待ち受け   : http://%s:%d%s/" % (opts.host, opts.port, base))
    print("  discovery  : %s" % (DISCOVERY_PATH + ("(%s%s でも可)" % (base, DISCOVERY_PATH) if base else "")
                                 if opts.discovery else "無効(404)"))
    print("  検索       : %s" % (base + opts.search_path if opts.search_path else "非対応"))
    print("  マニフェスト: %s" % (base + opts.manifest_path if opts.manifest_path else "非対応"))
    if opts.home:
        print("  ホーム     : %s" % (base + opts.home))
    if opts.trust_proxy:
        print("  プロキシ   : X-Forwarded-For を信じる")
    if oversized:
        print("  警告       : %d件が%dBの上限を超えています(--check で詳細)"
              % (len(oversized), LIMIT_DOC_BYTES))
    print("  終了       : Ctrl-C")

    try:
        with Server((opts.host, opts.port), Handler, index, opts) as httpd:
            httpd.serve_forever()
    except KeyboardInterrupt:
        print("\n終了します。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
