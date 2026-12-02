#!/usr/bin/env python3
"""Hugo のサイトから pico-os の Markdown ブラウザ向けの配布物を作り、置く。

テーマ部品 picoos-md(このファイルの隣)を入れたサイトを Hugo でビルドすると、各ページの隣に
index.md(長いページは index-2.md …)ができる。この道具はその .md を集めて

  1. 文書が参照する画像を集める。テーマの pimg = true で .pimg へ書き換えたものは、元の .png 等から
     generate_pimg.py で作る
  2. クライアントの上限(8KB・128ブロック等)に収まっているかを reference_server.py --check で見る
  3. 置き先(ドキュメントサーバの文書のフォルダ等)へ写す。前に自分が置いて今は無いファイル
     (短くなって要らなくなった index-3.md 等)は消す。自分が置いていないファイルには触らない

使い方は server/docs/hugo/README.md。標準ライブラリだけで動く(画像の変換だけ Pillow が要る)。

    # ビルドしてドキュメントサーバの文書のフォルダへ置く
    python3 server/docs/hugo/picoos_md.py --source lua-api-doc --dest /srv/pico-docs/lua-api

    # ビルド済みの出力(GitHub Pages へ出す _site/lua-api 等)の画像を変換して検査だけする
    python3 server/docs/hugo/picoos_md.py --built _site/lua-api
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path, PurePosixPath

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent.parent
DEFAULT_PIMG_TOOL = REPO / "script" / "tools" / "generate_pimg.py"
DEFAULT_CHECK_TOOL = REPO / "script" / "tools" / "reference_server.py"

# 置き先に、この道具が置いたファイルの一覧を残す(次に置くとき、要らなくなった物だけを消すため)
LIST_NAME = ".picoos-md-files"
# 配布物に入れるもの。.well-known/pico-os はサーバ情報(テーマの discovery = true のときだけできる)
WELL_KNOWN = ".well-known/pico-os"
IMAGE_EXTS = (".png", ".jpg", ".jpeg", ".gif")
# 文書が参照していれば一緒に置く画像。本体が描けるのは .pimg .png .jpg .bmp(GIF は描けない)
REF_EXTS = (".pimg", ".png", ".jpg", ".jpeg", ".bmp", ".gif")

LINK_RE = re.compile(r"\]\(([^)\s]+)(?:\s[^)]*)?\)")


def log(msg):
    print(msg, file=sys.stderr)


def run_hugo(hugo, source, out_dir, base_url, extra):
    cmd = [hugo, "--source", str(source), "--destination", str(out_dir), "--cleanDestinationDir"]
    if base_url:
        cmd += ["--baseURL", base_url]
    cmd += extra
    log("$ " + " ".join(cmd))
    subprocess.run(cmd, check=True)


def collect(built: Path):
    """ビルドの出力から配布物(.md とサーバ情報)を集め、出力の頭からの相対パスの一覧を返す。"""
    files = sorted(p.relative_to(built).as_posix() for p in built.rglob("*.md") if p.is_file())
    if (built / WELL_KNOWN).is_file():
        files.append(WELL_KNOWN)
    return files


def referenced_images(built: Path, md_files):
    """文書が参照している画像(サイトの中のもの)を、出力の頭からの相対パスで返す。"""
    found = set()
    for rel in md_files:
        if not rel.endswith(".md"):
            continue
        text = (built / rel).read_text(encoding="utf-8")
        for m in LINK_RE.finditer(text):
            target = m.group(1)
            if re.match(r"^[a-zA-Z][a-zA-Z0-9+.-]*:", target) or target.startswith("/"):
                continue
            if not target.lower().endswith(REF_EXTS):
                continue
            p = PurePosixPath(rel).parent / target
            parts = []
            for seg in p.parts:
                if seg == "..":
                    if not parts:
                        break  # サイトの外。扱わない
                    parts.pop()
                elif seg != ".":
                    parts.append(seg)
            else:
                found.add("/".join(parts))
    return sorted(found)


def prepare_images(built: Path, images, pimg_tool: Path, transparent: bool):
    """参照されている画像を揃える。.pimg は出力の中の元の画像(同じ名前の .png 等)から作る。
    置ける物の一覧と、問題の数を返す。"""
    made, problems = [], 0
    for rel in images:
        dst = built / rel
        if not rel.lower().endswith(".pimg"):
            if not dst.is_file():
                log("[NG] %s: 文書が参照している画像がありません" % rel)
                problems += 1
                continue
            if rel.lower().endswith(".gif"):
                log("[注意] %s: 本体は GIF を描けません(テーマの pimg = true で .pimg へ変換できます)" % rel)
            made.append(rel)
            continue
        src = None
        for ext in IMAGE_EXTS + tuple(e.upper() for e in IMAGE_EXTS):
            cand = dst.with_suffix(ext)
            if cand.is_file():
                src = cand
                break
        if src is None:
            if dst.is_file():  # .pimg を最初から置いてあるサイト
                made.append(rel)
            else:
                log("[NG] %s: 元の画像(.png .jpg .gif)が見つかりません" % rel)
                problems += 1
            continue
        if dst.is_file() and dst.stat().st_mtime >= src.stat().st_mtime:
            made.append(rel)
            continue
        cmd = [sys.executable, str(pimg_tool), str(src), str(dst)]
        if transparent:
            cmd.append("--transparent")
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            log("[NG] %s: 変換に失敗しました\n%s" % (rel, (r.stderr or r.stdout).strip()))
            problems += 1
            continue
        made.append(rel)
    return made, problems


def check_limits(built: Path, files, check_tool: Path, verbose: bool):
    """reference_server.py --check を、配布物だけを写した場所で回す(HTML 等を混ぜない)。指摘のあった文書の数を返す。

    「512B の段落」の指摘は既定では数えない。検査は空行で区切っただけの概算で、箇条書き・表・コードブロックも
    1つの段落に数えるうえ、本体は長い段落とコードを 511 バイトごとに分けて並べる(MarkdownView の pushSplitBlock)ので、
    切れて読めなくなるのは文書の大きさ・ブロック数・表の列数・パスの長さのほう。
    表の列数は \\| を区切りに数えずに数え直す(本体の splitTableRow と同じ)。
    「.pimg ではありません」も .png .jpg .bmp なら数えない(本体は ImageCodec で読める。docs/design/gui.md「画像の形式」)。
    --verbose で全部出す。
    """
    if not check_tool.is_file():
        log("上限の検査を飛ばします(%s がありません)" % check_tool)
        return 0
    with tempfile.TemporaryDirectory(prefix="picoos-md-check-") as tmp:
        for rel in files:
            if rel.endswith(".md"):
                (Path(tmp) / rel).parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(built / rel, Path(tmp) / rel)
        r = subprocess.run([sys.executable, str(check_tool), "--root", tmp, "--check"],
                           capture_output=True, text=True)
    # 「[NG] /path」に続く「  - 指摘」の並びを読む
    reports, cur, skipped = [], None, 0
    def wide_table(path):
        """\\| を区切りに数えずに、4列を超える表があるかを見る(本体の splitTableRow と同じ。検査は \\| も数える)。"""
        f = built / path.lstrip("/")
        if not f.is_file():
            return True
        fence = False
        for line in f.read_text(encoding="utf-8").splitlines():
            if line.startswith(("```", "~~~")):
                fence = not fence
            elif not fence and line.strip().startswith("|"):
                cells = re.split(r"(?<!\\)\|", line.strip().strip("|"))
                if len(cells) > 4:
                    return True
        return False
    for line in (r.stdout + r.stderr).splitlines():
        if line.startswith("[NG] "):
            cur = [line, [], line[5:].strip()]
            reports.append(cur)
        elif cur is not None and line.strip().startswith("- "):
            if not verbose and ("の段落があります" in line
                                or re.search(r"\.(png|jpe?g|bmp) は \.pimg ではありません", line, re.I)
                                or ("列のテーブルがあります" in line and not wide_table(cur[2]))):
                skipped += 1
                continue
            cur[1].append(line)
        elif not line.startswith("[OK]"):
            cur = None
    bad = [rep for rep in reports if rep[1]]
    for head, notes, _ in bad:
        log(head)
        for n in notes:
            log(n)
    if skipped:
        log("(本体では問題にならない指摘 %d 件(512B の段落・PNG 等の画像・\\| を含む表)を省きました。全部見るなら --verbose)" % skipped)
    return len(bad)


def place(built: Path, files, dest: Path, dry_run: bool):
    """配布物を dest へ写し、前に置いて今は無いファイルを消す。"""
    list_path = dest / LIST_NAME
    old = set()
    if list_path.is_file():
        old = {l for l in list_path.read_text(encoding="utf-8").splitlines() if l and not l.startswith("#")}
    new = set(files)

    copied = 0
    for rel in sorted(new):
        src, dst = built / rel, dest / rel
        if dst.is_file() and dst.stat().st_size == src.stat().st_size and dst.read_bytes() == src.read_bytes():
            continue
        copied += 1
        if dry_run:
            log("写す: %s" % rel)
            continue
        dst.parent.mkdir(parents=True, exist_ok=True)
        # 書きかけをサーバが配らないよう、隣へ書いてから置き換える
        tmp = dst.with_name(dst.name + ".picoos-md-tmp")
        shutil.copyfile(src, tmp)
        os.replace(tmp, dst)

    removed = 0
    for rel in sorted(old - new):
        p = dest / rel
        if not p.is_file():
            continue
        removed += 1
        if dry_run:
            log("消す: %s" % rel)
            continue
        p.unlink()
        # 空になったフォルダも片付ける(dest 自体は残す)
        d = p.parent
        while d != dest and d.is_dir() and not any(d.iterdir()):
            d.rmdir()
            d = d.parent

    if not dry_run:
        dest.mkdir(parents=True, exist_ok=True)
        body = "# picoos_md.py が置いたファイル(次に置くとき、ここに載っていて要らなくなった物を消す)\n"
        body += "".join(rel + "\n" for rel in sorted(new))
        tmp = list_path.with_name(LIST_NAME + ".tmp")
        tmp.write_text(body, encoding="utf-8")
        os.replace(tmp, list_path)
    log("%s: %d 件を写し、%d 件を消しました(全部で %d 件)%s"
        % (dest, copied, removed, len(new), "(--dry-run なので何もしていません)" if dry_run else ""))


def main(argv=None):
    ap = argparse.ArgumentParser(description="Hugo のサイトから pico-os の Markdown ブラウザ向けの配布物を作って置く")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--source", type=Path, help="Hugo のサイト(hugo.toml のあるフォルダ)。ビルドから行う")
    src.add_argument("--built", type=Path, help="ビルド済みの出力のフォルダ(画像の変換は、この中へ書く)")
    ap.add_argument("--dest", type=Path, help="置き先(ドキュメントサーバの文書のフォルダの中等)。無ければ変換と検査だけ")
    ap.add_argument("--base-url", default="/", help="--source のときの Hugo の baseURL(既定 /。リンクは相対なので置き先と合わせなくてよい)")
    ap.add_argument("--hugo", default=os.environ.get("HUGO", "hugo"), help="hugo のコマンド(既定 hugo、環境変数 HUGO)")
    ap.add_argument("--hugo-arg", action="append", default=[], help="hugo へそのまま渡す引数(何度でも)")
    ap.add_argument("--pimg-tool", type=Path, default=DEFAULT_PIMG_TOOL, help="generate_pimg.py の場所")
    ap.add_argument("--transparent", action="store_true", help="画像の透過を残す(generate_pimg.py --transparent)")
    ap.add_argument("--check-tool", type=Path, default=DEFAULT_CHECK_TOOL, help="reference_server.py の場所")
    ap.add_argument("--strict", action="store_true", help="上限の検査に指摘があれば置かずに止める")
    ap.add_argument("--verbose", action="store_true", help="上限の検査の指摘を全部出す(「512B の段落」も)")
    ap.add_argument("--dry-run", action="store_true", help="置き先へ何を写し、何を消すかを出すだけ")
    args = ap.parse_args(argv)

    with tempfile.TemporaryDirectory(prefix="picoos-md-build-") as tmp:
        if args.source:
            built = Path(tmp)
            run_hugo(args.hugo, args.source, built, args.base_url, args.hugo_arg)
        else:
            built = args.built
            if not built.is_dir():
                ap.error("%s がありません" % built)

        files = collect(built)
        if not any(f.endswith(".md") for f in files):
            log("配布物(.md)が1つもできていません。サイトの hugo.toml で theme に picoos-md を入れ、"
                "[outputs] へ \"picoos\" を足してください(server/docs/hugo/README.md)")
            return 1

        problems = 0
        images = referenced_images(built, files)
        if images:
            made, problems = prepare_images(built, images, args.pimg_tool, args.transparent)
            files += made
        ng = check_limits(built, files, args.check_tool, args.verbose)
        log("文書 %d 件・画像 %d 件・上限の指摘 %d 件" % (sum(f.endswith(".md") for f in files), len(images), ng))
        if args.strict and (ng or problems):
            log("--strict: 指摘があるので置きません")
            return 1

        if args.dest:
            if args.dest.resolve() == built.resolve():
                ap.error("--dest にビルドの出力そのものは指定できません")
            place(built, sorted(set(files)), args.dest, args.dry_run)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
