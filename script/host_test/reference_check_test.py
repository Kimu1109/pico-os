#!/usr/bin/env python3
"""
reference_check_test.py
-----------------------
参照実装(script/tools/reference_server.py)の --check(check_documents())のテスト。

--check はクライアント(src/gui/widgets/apps/MarkdownView.cpp)の parseBlocks() を写して文書をブロックに分け、
本当に切れる・表示されないものだけを指摘する。見ること:
  - 長い段落・コードブロックは 511B ごとに分けて表示されるので指摘しない(分けた分はブロック数に数える)
  - リスト項目・表の行・見出しを1つずつ数え、128 を超えたら何行目から表示されないかを出す
  - 1行で完結する要素(見出し・リスト項目・引用・リンク行・表のセル)が 511B を超えたら指摘する。
    前置き("- " や見出しの "**")とインライン記法の変換([t](u) → _t_)を含めた表示の長さで見る
  - 表の列は \\| を区切りに数えない(splitTableRow と同じ)。5列以上だけを指摘する
  - 画像は .pimg .png .jpg .bmp(拡張子の無いもの)は通し、GIF 等の読めない形式だけを指摘する
  - 大きさは、クライアントが読む 8191B(文字の途中で切らない)より後に、空白以外が残るときだけ指摘する

parse_blocks() がクライアントと同じブロックに分けることは、作るときに実物の parseBlocks() と
リポジトリの全 .md で突き合わせて確かめた。ここでは要の形を数で押さえる。

使い方: python3 reference_check_test.py
"""

import importlib.util
import io
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
SERVER_PY = os.path.join(ROOT, "script", "tools", "reference_server.py")

spec = importlib.util.spec_from_file_location("reference_server", SERVER_PY)
rs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rs)

failures = 0


def check(cond, label):
    global failures
    print("%s %s" % ("[ OK ]" if cond else "[FAIL]", label))
    if not cond:
        failures += 1


def eq(actual, expected, label):
    global failures
    ok = actual == expected
    print("%s %-44s 実測=%r%s" % ("[ OK ]" if ok else "[FAIL]", label, actual, "" if ok else " 期待=%r" % (expected,)))
    if not ok:
        failures += 1


def kinds(text):
    return [b.kind for b in rs.parse_blocks(text.encode("utf-8"))]


def notes(text):
    return rs.check_document(text.encode("utf-8"))[0]


def has(text, needle):
    return any(needle in n for n in notes(text))


def test_blocks():
    print("\n---- ブロックの分け方 ----")
    doc = ("---\ntitle: t\n---\n# 見出し\n\n段落の1行目\n2行目\n\n- a\n- b\n  1. c\n\n"
           "| a | b |\n|---|---|\n| 1 | 2 |\n\n```\nx\n```\n> 引用\n***\n[リンク](x.md)\n![絵](a.pimg)\n")
    eq(kinds(doc), ["heading", "paragraph", "list", "list", "list", "table", "table",
                    "code", "quote", "rule", "link", "image"], "要素ごとに1ブロック(表は行ごと)")

    # 1行 49B x 30行 = 1470B の段落 → 行の境目(10行 = 490B ごと)で 511B 以下に分ける
    para = ("あ" * 16 + "\n") * 30
    blocks = rs.parse_blocks(para.encode("utf-8"))
    check(all(b.kind == "paragraph" and b.text_bytes <= 511 for b in blocks), "長い段落は511B以下に分ける")
    eq(len(blocks), 3, "1470Bの段落は3ブロック(行の境目で切る)")
    eq(sum(b.text_bytes for b in blocks) + len(blocks) - 1, len(para.encode("utf-8")),
       "分けても1バイトも落ちない(切った改行の分だけ少ない)")

    # 改行の無い 1500B の行は UTF-8 の文字の境目で切る(3バイト文字なので 510B ずつ)
    blocks = rs.parse_blocks(("い" * 500).encode("utf-8"))
    eq([b.text_bytes for b in blocks], [510, 510, 480], "改行の無い行は文字の境目で分ける")

    code = "```\n" + "print('hello world')\n" * 100 + "```\n"
    eq(len(rs.parse_blocks(code.encode("utf-8"))), 5, "2100Bのコードブロックは5ブロック")


def test_long_text_is_not_reported():
    print("\n---- 分けて表示できるものは指摘しない ----")
    eq(notes("# t\n\n" + ("長い段落です。" * 40 + "\n") * 5), [], "長い段落")
    eq(notes("```\n" + "x = 1\n" * 300 + "```\n"), [], "長いコードブロック")
    # 箇条書き・表・コードを空行で区切らずに並べても、1つの段落ではない
    lst = "".join("- 項目その%dです。少し長めに書いておく。\n" % i for i in range(40))
    eq(notes(lst), [], "40項目の箇条書き(空行区切りなら1つの大きな段落に見える)")


def test_block_limit():
    print("\n---- ブロック数 ----")
    eq(notes("".join("- %d\n" % i for i in range(128))), [], "128ブロックちょうどは収まる")
    n = notes("".join("- %d\n" % i for i in range(130)))
    check(len(n) == 1 and "ブロック数 130 > 128" in n[0] and "129行目から" in n[0],
          "130ブロックは129行目から表示されない")
    # 段落は1つでも、分けた分がブロック数に数わる
    big = "# t\n\n" + ("あ" * 16 + "\n") * 150 + "\n" + "".join("- %d\n" % i for i in range(120))
    check(has(big, "ブロック数"), "長い段落を分けた分もブロック数に数える")


def test_long_lines():
    print("\n---- 1行で完結する要素の長さ ----")
    check(has("# " + "見" * 200 + "\n", "1行目の見出し"), "600Bの見出しは切れる")
    # 見出しは前後に "**" が付くので 508B で 512B になる
    check(not has("# " + "a" * 507 + "\n", "見出し"), "507Bの見出しは収まる(+4で511B)")
    check(has("# " + "a" * 508 + "\n", "見出し"), "508Bの見出しは切れる(+4で512B)")
    check(not has("- " + "a" * 509 + "\n", "リスト項目"), "509Bのリスト項目は収まる(\"- \"で511B)")
    check(has("- " + "a" * 510 + "\n", "リスト項目"), "510Bのリスト項目は切れる")
    check(has("10. " + "a" * 508 + "\n", "リスト項目"), "番号付きは番号の桁も数える")
    check(not has("- [x] " + "a" * 511 + "\n", "リスト項目"), "チェックボックスは前置きが無い(アイコン)")
    # [t](u) は _t_ に縮むので、元が 511B 以下なら表示は収まる。元が超えると変換の前に切れる(閉じ括弧が落ちる)
    check(not has("- [文書](" + "u" * 400 + ")\n" + "- " + "a" * 400 + " [x](y)\n", "リスト項目"),
          "リンクを含む項目は変換後の長さで見る")
    check(not has("- " + "a" * 500 + " [x](" + "u" * 5 + ")\n", "リスト項目"), "元が511B以下で変換後に縮めば収まる")
    check(has("- [文書](" + "u" * 600 + ")\n", "リスト項目"), "元が511Bを超えれば変換の前に切れる")
    check(has("> " + "q" * 520 + "\n", "1行目の引用"), "長い引用は切れる")
    check(has("[" + "t" * 520 + "](x.md)\n", "1行目のリンク行"), "長いリンク行は切れる")
    n = notes("| a | b |\n|---|---|\n| " + "c" * 600 + " | d |\n")
    check(any("3行目の表のセル 600B" in x for x in n), "600Bの表のセルは切れる")
    eq(notes("| a | b |\n|---|---|\n| " + "c" * 511 + " | d |\n"), [], "511Bの表のセルは収まる")


def test_tables():
    print("\n---- 表の列数 ----")
    eq(notes("| a | b \\| c | d | e |\n|---|---|---|---|\n| 1 | 2 \\| 3 | 4 | 5 |\n"), [],
       "\\| は区切りに数えない(4列)")
    n = notes("a|b|c|d|e\n-|-|-|-|-\n1|2|3|4|5\n")
    check(any("1行目に5列のテーブル" in x for x in n), "5列の表は指摘する")
    check(any("5列のテーブル" in x for x in notes("| a | b |\n|---|---|\n| 1 | 2 | 3 | 4 | 5 |\n")),
          "データ行だけが5列でも指摘する(5列目が落ちる)")
    # 区切り行の無い | の並びは表ではない(段落)
    eq(notes("a | b | c | d | e | f\nただの文\n"), [], "区切り行が無ければ表ではない")
    # コードブロックの中の表は表ではない
    eq(notes("```\na|b|c|d|e\n-|-|-|-|-\n```\n"), [], "コードブロックの中は数えない")


def test_images():
    print("\n---- 画像 ----")
    for ref in ("a.pimg", "img/a.png", "a.JPG", "a.jpeg", "a.bmp", "/img?id=3"):
        eq(notes("![絵](%s)\n" % ref), [], "表示できる: %s" % ref)
    for ref in ("a.gif", "a.GIF", "a.gif?v=2", "a.webp", "a.svg"):
        check(any("表示できない形式" in x for x in notes("![絵](%s)\n" % ref)), "表示できない: %s" % ref)
    eq(notes("文中の ![絵](a.gif) は画像として扱わない\n"), [], "行頭でない ![..](..) は画像ではない")
    eq(notes("```\n![絵](a.gif)\n```\n"), [], "コードブロックの中は数えない")


def test_size():
    print("\n---- 大きさ ----")
    eq(notes("a" * 8191), [], "8191Bは全部読める")
    eq(notes("a" * 8191 + "\n\n  \n"), [], "後ろに落ちるのが空白だけなら指摘しない")
    check(has("a" * 8192, "サイズ 8192B"), "8192B目に文字があれば切れる")
    raw = ("あ" * 2731).encode("utf-8")  # 8193B。8191B目は文字の途中なので 8190B で切る
    eq(len(rs.client_source(raw)), 8190, "文字の途中では切らない")


def test_check_documents():
    print("\n---- check_documents() ----")
    with tempfile.TemporaryDirectory() as tmp:
        with open(os.path.join(tmp, "ok.md"), "w", encoding="utf-8") as f:
            f.write("# よい文書\n\n" + ("長い段落。" * 50 + "\n") * 3)
        out = io.StringIO()
        eq(rs.check_documents(rs.DocIndex(tmp), out), 0, "指摘が無ければ0を返す")
        check("[OK] /ok.md" in out.getvalue() and "ブロック" in out.getvalue(), "[OK] の行にブロック数を出す")

        with open(os.path.join(tmp, "ng.md"), "w", encoding="utf-8") as f:
            f.write("# 悪い文書\n\n![絵](a.gif)\n")
        out = io.StringIO()
        eq(rs.check_documents(rs.DocIndex(tmp), out), 1, "指摘があれば1を返す")
        check("[NG] /ng.md" in out.getvalue() and "2件中 1件" in out.getvalue(), "[NG] の行と件数を出す")
        check("段落があります" not in out.getvalue(), "512Bの段落という指摘はもう出さない")


def main():
    test_blocks()
    test_long_text_is_not_reported()
    test_block_limit()
    test_long_lines()
    test_tables()
    test_images()
    test_size()
    test_check_documents()
    print("\n%s (失敗 %d件)" % ("ALL PASSED" if failures == 0 else "FAILED", failures))
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
