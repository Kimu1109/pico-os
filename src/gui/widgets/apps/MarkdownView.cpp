#include "gui/widgets/apps/MarkdownView.hpp"
#include "OS_Data.hpp"
#include "gui/ScopedClip.hpp"
#include "storage/SD_IO.hpp"
#include "gui/core/GFX_Functions.hpp"
#include "gui/icons/icon_render.h"
#include "system/Log_Functions.hpp"
#include "SdFat.h"

MarkdownView::MarkdownView(int16_t x, int16_t y, int16_t w, int16_t h) {
    this->l_rect = {x, y, w, h};

    for (int i = 0; i < kLabelPoolSize; i++) {
        labelPool[i] = new Label<kMdBlockTextBytes>(kPadding, 0, "");
        labelPool[i]->setParent(this);
        labelPool[i]->setVisible(false);
        labelPool[i]->setDisableMarkdirty(true);
        //表示のために置いているだけなので、タップは親(MarkdownView)へ通す。
        //WidgetFunctions::Add()は子孫も全てwidgetsへ積むため、これが無いと
        //子が別の「根」として当たり判定に混ざり、リンクのタップを奪ってしまう
        labelPool[i]->setHitTransparent(true);
        boundLabelBlock[i] = -1;
        children_.push_back(labelPool[i]);
    }
    for (int i = 0; i < kImagePoolSize; i++) {
        //onRAM=false: .pimgはSDから都度ストリーミングして描画する。
        //RAMに載せるとスプライトのピクセルバッファが画像サイズぶん必要になり、
        //MarkdownViewの占有量が「開いた文書次第」で青天井になってしまう。
        //.bmp/.jpg/.pngだけはスプライトへ解いて持つ。.jpg/.pngは1枚 kImageMaxBytes までに縮めるので
        //占有量は kImagePoolSize x kImageMaxBytes で止まる(幅は bindImageSlot() で本文の幅に合わせる)。
        //.bmpは縮められない(ImageCodec::CanScale())ので元の大きさのまま持つ(docs/spec/PROTOCOL.md「画像とその他のリソース」)
        imagePool[i] = new Image("", kPadding, 0, false);
        imagePool[i]->setParent(this);
        imagePool[i]->setVisible(false);
        imagePool[i]->setDisableMarkdirty(true);
        //表示のために置いているだけなので、タップは親(MarkdownView)へ通す。
        //WidgetFunctions::Add()は子孫も全てwidgetsへ積むため、これが無いと
        //子が別の「根」として当たり判定に混ざり、リンクのタップを奪ってしまう
        imagePool[i]->setHitTransparent(true);
        boundImageBlock[i] = -1;
        children_.push_back(imagePool[i]);
    }
    for (int i = 0; i < kCheckboxIconPoolSize; i++) {
        checkboxIconPool[i] = new Icon(kPadding, 0, IconID::CheckboxOff, kCheckboxIconSize);
        checkboxIconPool[i]->setParent(this);
        checkboxIconPool[i]->setVisible(false);
        checkboxIconPool[i]->setDisableMarkdirty(true);
        //表示のために置いているだけなので、タップは親(MarkdownView)へ通す。
        //WidgetFunctions::Add()は子孫も全てwidgetsへ積むため、これが無いと
        //子が別の「根」として当たり判定に混ざり、リンクのタップを奪ってしまう
        checkboxIconPool[i]->setHitTransparent(true);
        boundCheckboxIconBlock[i] = -1;
        children_.push_back(checkboxIconPool[i]);
    }
    checkboxIconPx = IconRender::IconPixelSize(kCheckboxIconSize);

    //表示用のLabel(labelPool)と同じ容量でないと、長いブロックを途中までしか測れず
    //高さが足りなくなって次のブロックと重なる
    measure_label = new Label<kMdBlockTextBytes>(0, 0, ""); // レンダリングツリーには含めない（getChildren()に入れない）
}

MarkdownView::~MarkdownView() {
    //コンストラクタで確保したプールを全て解放する。
    //measure_labelはchildren_に入れていないので個別に解放が要る
    for (int i = 0; i < kLabelPoolSize; i++) delete labelPool[i];
    for (int i = 0; i < kImagePoolSize; i++) delete imagePool[i];
    for (int i = 0; i < kCheckboxIconPoolSize; i++) delete checkboxIconPool[i];
    delete measure_label;

    children_.clear();
}

// ---------- ロード & パース ----------

bool MarkdownView::load(const char* path) {
    FsFile f = OSData::SD.open(path);
    if (!f) return false;

    //文書内の参照(画像)を解決する基準。パスが長すぎて収まらない場合は
    //基準を持たない扱いにする(ルート基準へ退避する)
    if (!doc_path.assign(path)) doc_path.clear();

    const size_t file_size = f.fileSize();
    size_t size = file_size;
    if (size > kMdMaxSourceBytes) {
        size = kMdMaxSourceBytes;
        //黙って切るとドキュメントの後半が消えた理由が分からなくなる
        LOG_SYS_WARN("MarkdownView: %s が上限(%uB)を超えているため %uB で打ち切りました",
            path, (unsigned)kMdMaxSourceBytes, (unsigned)file_size);
    }

    //以前はnew char[size+1]でファイル全体ぶんの一時バッファを取っていたが、
    //ドキュメント全体と同じ大きさ(最大8KiB)の塊をヒープへ一度に要求することになり、
    //断片化の原因として一番大きかった。スタック上の小さなチャンクで読み進めて
    //doc_textへ追記する形にして、ヒープを一切使わないようにする
    doc_text.clear();
    char chunk[256];
    size_t remaining = size;
    while (remaining > 0) {
        const size_t want = (remaining < sizeof(chunk)) ? remaining : sizeof(chunk);
        const int got = f.read((uint8_t*)chunk, want);
        if (got <= 0) break; //読み取り失敗。読めたところまでで打ち切る
        doc_text.append(chunk, (size_t)got);
        remaining -= (size_t)got;
    }
    f.close();

    return finishLoad(path);
}

// 文字列から読み込む(Luaなど、SDに書かずに文書を渡したい用)。基準パスは持たない
// (画像の相対参照はルート基準になる)。8KiB(kMdMaxSourceBytes)を超える分は切り捨てる
bool MarkdownView::loadText(const char* text, size_t len) {
    doc_path.clear();
    if (!text) len = 0;
    if (len > kMdMaxSourceBytes) {
        len = kMdMaxSourceBytes;
        LOG_SYS_WARN("MarkdownView: 文字列が上限(%uB)を超えているため打ち切りました", (unsigned)kMdMaxSourceBytes);
    }
    doc_text.clear();
    if (len) doc_text.append(text, len);
    return finishLoad("(text)");
}

void MarkdownView::setSize(int w, int h) {
    if (w == this->l_rect.w && h == this->l_rect.h) return;
    markdirty(this->getScreenRect());
    this->l_rect.w = (int16_t)w;
    this->l_rect.h = (int16_t)h;
    // 折り返し幅が変わるので、持っている文書で組み直す(スクロール位置は先頭へ戻る)
    if (!doc_text.empty()) {
        if (!doc_path.empty()) {
            FixedString<PICO_PATH_LEN> p = doc_path;
            load(p.c_str());
        } else {
            finishLoad("(text)");
        }
    }
    this->needsRender();
}

bool MarkdownView::finishLoad(const char* path) {
    parseBlocks();

    //1ブロックがkMdBlockTextBytesを超えるとLabelへ入れる時点で切り詰められる。
    //長い段落/コードブロックはparseBlocks()がkMdBlockTextBytesに収まるよう分けるので、
    //ここで超えうるのは1行で完結する要素(見出し・リスト項目・引用等)だけ。
    //srcLengthでの概算判定(インライン記法の変換で増減するため厳密ではない)だが、
    //上限に当たっていること自体に気付けるようにしておく
    int oversized = 0;
    for (const MdBlock& b : blocks) {
        if (b.srcLength >= kMdBlockTextBytes) oversized++;
    }
    if (oversized > 0) {
        LOG_SYS_WARN("MarkdownView: %s に1ブロック上限(%uB)を超える行が%d件あります(表示が途中で切れます)",
            path, (unsigned)kMdBlockTextBytes, oversized);
    }
    if ((int)blocks.size() >= kMaxBlocks) {
        LOG_SYS_WARN("MarkdownView: %s がブロック数の上限(%d)に達しました(以降は表示されません)",
            path, kMaxBlocks);
    }

    layoutBlocks();

    scroll_y = 0;

    //前の文書のスロットは「非表示にしてから」外す。
    //boundを-1にするだけだと、hideXxxSlot()が「既に未使用」と見て早期リターンし、
    //古いテキストが表示されたまま残る(短い文書を開いたとき下部に前の内容が出る)
    for (int i = 0; i < kLabelPoolSize; i++) hideLabelSlot(i);
    for (int i = 0; i < kImagePoolSize; i++) hideImageSlot(i);
    for (int i = 0; i < kCheckboxIconPoolSize; i++) hideCheckboxIconSlot(i);

    bindVisibleBlocks(true);

    this->needsRender();
    return true;
}

// 文書内の参照を doc_path 基準で解決する。
//
// キャッシュはサーバ上のパスをそのままミラーしているので、リモート文書でも
// この1つの規則で足りる:
//   /cache/host/docs/a.md から "img/x.pimg" -> /cache/host/docs/img/x.pimg
//   これは http://host/docs/img/x.pimg を取ってきたときの置き場所と一致する
// そのためMarkdownView側にネットワークの知識は要らない。
bool MarkdownView::resolveRef(const char* ref, size_t len, FixedString<PICO_PATH_LEN>& out) const {
    FixedString<PICO_PATH_LEN> raw;
    if (!raw.assign(ref, len)) {
        out.clear();
        return false;
    }

    //基準が無い(load前/パスが長すぎた)場合は、従来どおりそのまま使う
    if (doc_path.empty()) return out.assign(raw);

    if (PICO_IO::resolve(out, doc_path.c_str(), raw.c_str())) return true;

    //解決できなければ素のまま試す(絶対パスで書かれている場合など)
    return out.assign(raw);
}

// ---------- インライン要素（コード/リンク）認識 ----------

// src中の `code` を波線(~code~)、[text](url) を下線(_text_) へ変換する。
// LabelのparseMarkup()は**/_/~ をトグル式のインライン装飾として解釈できるため、
// ここで変換すれば追加のLabel改修なしに「同じ行の中に」コード風/リンク風の
// 装飾を混在させて描画できる。
// 注意点:
//   - コードスパン・リンクとも改行をまたぐ場合は解釈せず、記号をそのまま出力する
//   - コード内容に *, _, ~ が含まれる場合、Label側のトグルに影響してしまう
//     （Label側がバックスラッシュエスケープに対応していないための既知の制約）
//   - 1ブロックに複数リンクがある場合、装飾自体は全リンクに適用されるが、
//     タップで開けるのは findFirstInlineLink() が拾う最初の1件のみ
FixedString<kMdBlockTextBytes> MarkdownView::applyInlineMarkdown(const FixedString<kMdBlockTextBytes>& src) const {
    FixedString<kMdBlockTextBytes> out;
    const int n = (int)src.length();

    for (int i = 0; i < n; i++) {
        char c = src[i];

        // インラインコード `code`
        if (c == '`') {
            int close = src.indexOf('`', i + 1);
            int nl = src.indexOf('\n', i + 1);
            if (close != -1 && (nl == -1 || close < nl)) {
                out.append("~");
                out.append(src.c_str() + i + 1, close - (i + 1));
                out.append("~");
                i = close;
                continue;
            }
            out.append(c);
            continue;
        }

        // インラインリンク [text](url)
        if (c == '[') {
            int closeBracket = src.indexOf(']', i + 1);
            int nl1 = src.indexOf('\n', i + 1);
            if (closeBracket != -1 && (nl1 == -1 || closeBracket < nl1) &&
                closeBracket + 1 < n && src[closeBracket + 1] == '(') {
                int closeParen = src.indexOf(')', closeBracket + 2);
                int nl2 = src.indexOf('\n', closeBracket + 2);
                if (closeParen != -1 && (nl2 == -1 || closeParen < nl2)) {
                    out.append("_");
                    out.append(src.c_str() + i + 1, closeBracket - (i + 1));
                    out.append("_");
                    i = closeParen;
                    continue;
                }
            }
            out.append(c);
            continue;
        }

        out.append(c);
    }
    return out;
}

// doc_text の [start, end) 範囲内で最初に見つかる [text](url) のURL部分を探す。
// 改行をまたぐ組は無視する。
bool MarkdownView::findFirstInlineLink(int start, int end, uint16_t& urlOffOut, uint16_t& urlLenOut) const {
    for (int i = start; i < end; i++) {
        if (doc_text[i] != '[') continue;

        int closeBracket = doc_text.indexOf(']', i + 1);
        if (closeBracket == -1 || closeBracket >= end) continue;

        int nl1 = doc_text.indexOf('\n', i + 1);
        if (nl1 != -1 && nl1 < closeBracket) continue;

        if (closeBracket + 1 >= end || doc_text[closeBracket + 1] != '(') continue;

        int closeParen = doc_text.indexOf(')', closeBracket + 2);
        if (closeParen == -1 || closeParen >= end) continue;

        int nl2 = doc_text.indexOf('\n', closeBracket + 2);
        if (nl2 != -1 && nl2 < closeParen) continue;

        urlOffOut = closeBracket + 2;
        urlLenOut = closeParen - (closeBracket + 2);
        return true;
    }
    return false;
}

// ---------- リスト行の判定 ----------
// 先頭スペース2個につき1段のネストとして扱う。
// 「- 」「* 」「+ 」= 箇条書き、「数字. 」= 番号付き。
// 箇条書きの内容が `[ ] `/`[x] `/`[X] ` で始まる場合はチェックボックス項目
// （GFMのタスクリスト相当）として扱う。表示はアイコン（IconID::CheckboxOn/Off）で
// 行い、イミュータブル（タップ等での状態変更は不可）とする。
bool MarkdownView::tryParseListItem(int lineStart, int lineEnd, int& indentOut, bool& orderedOut,
                                     int& numberOut, int& contentStartOut,
                                     bool& isCheckboxOut, bool& checkedOut) const {
    isCheckboxOut = false;
    checkedOut = false;

    int i = lineStart;
    int spaces = 0;
    while (i < lineEnd && doc_text[i] == ' ') { spaces++; i++; }
    if (i >= lineEnd) return false;

    indentOut = spaces / 2;
    if (indentOut >= kMaxListLevels) indentOut = kMaxListLevels - 1;

    char c = doc_text[i];

    // 箇条書き: -, *, + の直後に半角スペース
    // (「**太字**」等は連続した記号なのでこの条件には合致しない)
    if ((c == '-' || c == '*' || c == '+') && i + 1 < lineEnd && doc_text[i + 1] == ' ') {
        orderedOut = false;
        numberOut = 0;
        contentStartOut = i + 1;
        while (contentStartOut < lineEnd && doc_text[contentStartOut] == ' ') contentStartOut++;

        // チェックボックス（イミュータブル）: "[ ] " / "[x] " / "[X] "（内容が空の "[x]" のみも許容）
        if (contentStartOut + 3 <= lineEnd &&
            doc_text[contentStartOut] == '[' &&
            (doc_text[contentStartOut + 1] == ' ' || doc_text[contentStartOut + 1] == 'x' || doc_text[contentStartOut + 1] == 'X') &&
            doc_text[contentStartOut + 2] == ']') {
            int afterBracket = contentStartOut + 3;
            if (afterBracket == lineEnd || doc_text[afterBracket] == ' ') {
                isCheckboxOut = true;
                checkedOut = (doc_text[contentStartOut + 1] == 'x' || doc_text[contentStartOut + 1] == 'X');
                contentStartOut = (afterBracket == lineEnd) ? afterBracket : afterBracket + 1;
            }
        }

        return true;
    }

    // 番号付き: 数字が1つ以上続いた後に '.' + 半角スペース
    int j = i;
    int num = 0;
    bool hasDigit = false;
    while (j < lineEnd && doc_text[j] >= '0' && doc_text[j] <= '9') {
        num = num * 10 + (doc_text[j] - '0');
        j++;
        hasDigit = true;
    }
    if (hasDigit && j < lineEnd && doc_text[j] == '.' && j + 1 < lineEnd && doc_text[j + 1] == ' ') {
        orderedOut = true;
        numberOut = num;
        contentStartOut = j + 1;
        while (contentStartOut < lineEnd && doc_text[contentStartOut] == ' ') contentStartOut++;
        return true;
    }

    return false;
}

// ---------- 水平線の判定 ----------
// CommonMark準拠: 行頭(最大3個までの半角スペースを許容)から、`*`/`-`/`_`のいずれか
// 1種類の文字と半角スペース/タブのみで構成され、かつその文字が3個以上出現する場合に
// 水平線と判定する。他の文字が1つでも混じっていれば水平線ではない。
bool MarkdownView::tryParseThematicBreak(int lineStart, int lineEnd) const {
    int i = lineStart;
    int leadingSpaces = 0;
    while (i < lineEnd && doc_text[i] == ' ' && leadingSpaces < 3) { i++; leadingSpaces++; }
    if (i >= lineEnd) return false;

    char marker = doc_text[i];
    if (marker != '*' && marker != '-' && marker != '_') return false;

    int count = 0;
    for (int j = i; j < lineEnd; j++) {
        char c = doc_text[j];
        if (c == marker) {
            count++;
        } else if (c == ' ' || c == '\t' || c == '\r') {
            // マーカー文字の間の空白は許容する
        } else {
            return false;
        }
    }
    return count >= 3;
}

// ---------- 引用行の判定 ----------
// 行頭(最大3個までの半角スペースを許容)に `>` が1個以上連続している場合を
// 引用行と判定する。`>>text` のようにスペース無しでの連結、`> > text` のように
// スペースを挟んだ連結の両方に対応する（`>`の直後の半角スペース1個だけを区切りとして消費）。
bool MarkdownView::tryParseBlockquote(int lineStart, int lineEnd, int& depthOut, int& contentStartOut) const {
    int i = lineStart;
    int leadingSpaces = 0;
    while (i < lineEnd && doc_text[i] == ' ' && leadingSpaces < 3) { i++; leadingSpaces++; }
    if (i >= lineEnd || doc_text[i] != '>') return false;

    int depth = 0;
    while (i < lineEnd && doc_text[i] == '>') {
        depth++;
        i++;
        if (i < lineEnd && doc_text[i] == ' ') i++; // `>`直後の半角スペース1個は区切りとして消費
    }
    if (depth > kMaxListLevels) depth = kMaxListLevels;

    depthOut = depth - 1; // 0始まりに変換
    contentStartOut = i;
    return true;
}

// ---------- 先頭メタデータ(フロントマター)の無視 ----------
// 文書の先頭行が正確に "---" のみである場合にYAMLフロントマターの開始とみなし、
// 以降で再び "---" または "..." のみの行(終端フェンス)が現れる位置までをスキップする。
// 終端フェンスが見つからない場合は、誤検知で本文を消してしまわないよう
// 何もスキップせずstartPosをそのまま返す。
int MarkdownView::skipFrontMatter(int startPos, int len) const {
    // 行の前後の空白を除いた中身が delim と一致するかどうかを判定する
    auto isDelimLine = [&](int lineStart, int lineEnd, const char* delim) -> bool {
        int s = lineStart, e = lineEnd;
        while (s < e && doc_text[s] == ' ') s++;
        while (e > s && doc_text[e - 1] == ' ') e--;
        size_t dlen = strlen(delim);
        if ((size_t)(e - s) != dlen) return false;
        for (size_t k = 0; k < dlen; k++) {
            if (doc_text[s + (int)k] != delim[k]) return false;
        }
        return true;
    };

    int firstLineEnd = doc_text.indexOf('\n', startPos);
    if (firstLineEnd == -1) firstLineEnd = len;

    if (!isDelimLine(startPos, firstLineEnd, "---")) return startPos;

    int searchPos = (firstLineEnd == len) ? len : firstLineEnd + 1;
    while (searchPos <= len) {
        int nl = doc_text.indexOf('\n', searchPos);
        int lineEnd = (nl == -1) ? len : nl;

        if (isDelimLine(searchPos, lineEnd, "---") || isDelimLine(searchPos, lineEnd, "...")) {
            return (lineEnd == len) ? len : lineEnd + 1;
        }
        if (nl == -1) break; // 終端フェンスが見つからないまま文書末尾に到達
        searchPos = nl + 1;
    }

    return startPos; // 終端が見つからなかった＝フロントマターではない可能性が高いので何もしない
}

// ---------- テーブルの判定・分割 ----------

// 区切り行（例: `| --- | :---: | ---: |`）かどうかを判定する。
// 先頭/末尾の`|`と前後の空白は無視し、残りを`|`で分割した各セルが
// 「(任意の:)(1個以上の-)(任意の:)」のみで構成されることを要求する。
// 列数が1つも取れない場合や、いずれかのセルが不正な場合はfalseを返す。
bool MarkdownView::tryParseTableDelimiterRow(int lineStart, int lineEnd, uint8_t& colCountOut,
                                              uint8_t alignOut[kMdTableMaxCols]) const {
    int s = lineStart, e = lineEnd;
    while (s < e && doc_text[s] == ' ') s++;
    if (s < e && doc_text[s] == '|') s++;
    while (e > s && (doc_text[e - 1] == ' ' || doc_text[e - 1] == '\r')) e--;
    if (e > s && doc_text[e - 1] == '|') e--;
    if (s >= e) return false;

    uint8_t col = 0;
    int cellStart = s;

    auto finalizeCell = [&](int cellEnd) -> bool {
        int cs = cellStart, ce = cellEnd;
        while (cs < ce && doc_text[cs] == ' ') cs++;
        while (ce > cs && doc_text[ce - 1] == ' ') ce--;
        if (cs >= ce) return false; // 空セルは区切り行として不正

        bool leftColon = (doc_text[cs] == ':');
        bool rightColon = (doc_text[ce - 1] == ':');
        int dashStart = cs + (leftColon ? 1 : 0);
        int dashEnd = ce - (rightColon ? 1 : 0);
        if (dashStart >= dashEnd) return false; // ダッシュが1個も無い

        for (int k = dashStart; k < dashEnd; k++) {
            if (doc_text[k] != '-') return false;
        }

        if (col < kMdTableMaxCols) {
            alignOut[col] = (leftColon && rightColon) ? 1 : (rightColon ? 2 : 0);
        }
        col++;
        return true;
    };

    for (int i = s; i <= e; i++) {
        bool atEnd = (i == e);
        if (atEnd || doc_text[i] == '|') {
            if (!finalizeCell(i)) return false;
            cellStart = i + 1;
        }
    }

    if (col == 0) return false;
    colCountOut = (col > (uint8_t)kMdTableMaxCols) ? (uint8_t)kMdTableMaxCols : col;
    return true;
}

// ヘッダ候補行の直後の行が区切り行として成立するかを判定する。
// headerEnd は呼び出し側の lineEnd と同じ意味（'\n'の位置、または末尾ならlen）。
bool MarkdownView::detectTableStart(int headerStart, int headerEnd, int len, uint8_t& colCountOut,
                                     uint8_t alignOut[kMdTableMaxCols], int& delimLineEndOut) const {
    (void)headerStart;
    if (headerEnd >= len) return false; // ヘッダ候補行が文書末尾＝区切り行が存在し得ない

    int delimStart = headerEnd + 1;
    if (delimStart > len) return false;

    int delimNl = doc_text.indexOf('\n', delimStart);
    int delimEnd = (delimNl == -1) ? len : delimNl;

    if (!tryParseTableDelimiterRow(delimStart, delimEnd, colCountOut, alignOut)) return false;

    delimLineEndOut = delimEnd;
    return true;
}

// 行を`|`区切りでセルに分割する。先頭/末尾の`|`は区切りとして扱い、`\|`は
// エスケープされたパイプ文字として分割対象から除外する（アンエスケープ自体は
// formatTableCellText()側で行う）。各セルの前後の空白はトリムする。
void MarkdownView::splitTableRow(int lineStart, int lineEnd, uint16_t cellOffsetOut[kMdTableMaxCols],
                                  uint16_t cellLengthOut[kMdTableMaxCols], uint8_t maxCols, uint8_t& cellCountOut) const {
    for (int c = 0; c < kMdTableMaxCols; c++) {
        cellOffsetOut[c] = 0;
        cellLengthOut[c] = 0;
    }
    cellCountOut = 0;

    int s = lineStart, e = lineEnd;
    while (s < e && doc_text[s] == ' ') s++;
    if (s < e && doc_text[s] == '|') s++;
    while (e > s && (doc_text[e - 1] == ' ' || doc_text[e - 1] == '\r')) e--;
    if (e > s && doc_text[e - 1] == '|') e--;
    if (s > e) s = e;

    uint8_t col = 0;
    int cellStart = s;

    for (int i = s; i <= e; i++) {
        bool atEnd = (i == e);
        bool isPipe = !atEnd && doc_text[i] == '|';
        bool isEscapedPipe = isPipe && i > cellStart && doc_text[i - 1] == '\\';
        if (atEnd || (isPipe && !isEscapedPipe)) {
            int cs = cellStart, ce = i;
            while (cs < ce && doc_text[cs] == ' ') cs++;
            while (ce > cs && doc_text[ce - 1] == ' ') ce--;

            if (col < maxCols && col < kMdTableMaxCols) {
                cellOffsetOut[col] = (uint16_t)cs;
                cellLengthOut[col] = (uint16_t)(ce - cs);
            }
            col++;
            cellStart = i + 1;
        }
    }

    cellCountOut = col;
}

// テーブルセル1つ分の表示用テキストを生成する。splitTableRow()が分割時に
// 読み飛ばした`\|`はここでアンエスケープして`|`に戻す。
// テーブルは装飾を持たない直接描画(frameへの直接print)で表示するため、
// `code`や[text](url)等のインライン装飾はここでは変換しない
// （変換すると`~`や`_`がそのまま文字として表示されてしまうため）。
FixedString<kMdBlockTextBytes> MarkdownView::formatTableCellText(int offset, int length) const {
    FixedString<kMdBlockTextBytes> raw;
    raw.assign(doc_text.c_str() + offset, (size_t)length);

    FixedString<kMdBlockTextBytes> unescaped;
    const int n = (int)raw.length();
    for (int i = 0; i < n; i++) {
        if (raw[i] == '\\' && i + 1 < n && raw[i + 1] == '|') {
            unescaped.append('|');
            i++; // '|' は消費済み
        } else {
            unescaped.append(raw[i]);
        }
    }
    return unescaped;
}

void MarkdownView::parseBlocks() {
    blocks.clear();
    blocks.reserve(kMaxBlocks);

    const int len = doc_text.length();
    int pos = skipFrontMatter(0, len);
    int paraStart = -1;

    // 番号付きリストのネスト段ごとの現在の番号。
    // 段落・見出し等の非リスト行が来たら全段リセットする。
    int orderedCounter[kMaxListLevels];
    for (int i = 0; i < kMaxListLevels; i++) orderedCounter[i] = 0;

    auto resetListCounters = [&]() {
        for (int i = 0; i < kMaxListLevels; i++) orderedCounter[i] = 0;
    };

    // 段落/コードブロックを積む。1つのLabelに入るのはkMdBlockTextBytes-1バイトまでなので、
    // 超える分は行の境目(無ければUTF-8の文字の境目)で分け、joinNextで続けて並べる。
    // 段落のインライン記法は行をまたがない(applyInlineMarkdown参照)ので行で切れば崩れず、
    // 変換後の長さは元の長さ以下(`x`→~x~は同じ、[t](u)→_t_は短くなる)なので切り詰められない
    auto pushSplitBlock = [&](MdBlockType type, int start, int end) {
        constexpr int kLimit = (int)kMdBlockTextBytes - 1;
        bool pushed = false;
        while (start < end && (int)blocks.size() < kMaxBlocks) {
            int chunkEnd = end, next = end;
            if (end - start > kLimit) {
                int cut = -1;
                for (int i = start + kLimit; i > start; i--) {
                    if (doc_text[i] == '\n') { cut = i; break; }
                }
                if (cut > start) {
                    chunkEnd = cut;
                    next = cut + 1;
                } else {
                    // 1行が長すぎる: 文字の途中で切らないよう継続バイトを避ける
                    int c = start + kLimit;
                    while (c > start && ((uint8_t)doc_text[c] & 0xC0) == 0x80) c--;
                    if (c <= start) c = start + kLimit;
                    chunkEnd = next = c;
                }
            }

            MdBlock b{};
            b.type = type;
            b.srcOffset = start;
            b.srcLength = chunkEnd - start;
            b.joinNext = (next < end);

            if (type == MdBlockType::Paragraph) {
                uint16_t linkOff, linkLen;
                if (findFirstInlineLink(b.srcOffset, b.srcOffset + b.srcLength, linkOff, linkLen)) {
                    b.urlOffset = linkOff;
                    b.urlLength = linkLen;
                }
            }

            blocks.push_back(b);
            pushed = true;
            start = next;
        }
        //ブロック数の上限で打ち切った場合、最後に積んだ分が「続きあり」のまま残らないようにする
        if (start < end && pushed) blocks.back().joinNext = false;
    };

    auto flushParagraph = [&](int endPos) {
        if (paraStart >= 0 && endPos > paraStart) {
            pushSplitBlock(MdBlockType::Paragraph, paraStart, endPos);
        }
        paraStart = -1;
    };

    // 行全体が [text](url) だけかどうかを判定するヘルパー
    auto tryParseWholeLineLink = [&](int lineStart, int lineEnd, MdBlock& outBlock) -> bool {
        if (lineEnd - lineStart < 4) return false;
        if (doc_text[lineStart] != '[') return false;
        int closeBracket = doc_text.indexOf(']', lineStart);
        if (closeBracket == -1 || closeBracket >= lineEnd) return false;
        if (closeBracket + 1 >= lineEnd || doc_text[closeBracket + 1] != '(') return false;
        int closeParen = doc_text.indexOf(')', closeBracket);
        if (closeParen == -1 || closeParen >= lineEnd) return false;
        // 末尾までがリンク構文のみ（前後の余分なテキストが無い）
        if (closeParen != lineEnd - 1) return false;

        outBlock.type = MdBlockType::Link;
        outBlock.srcOffset = lineStart + 1;
        outBlock.srcLength = closeBracket - (lineStart + 1);
        outBlock.urlOffset = closeBracket + 2;
        outBlock.urlLength = closeParen - (closeBracket + 2);
        return true;
    };

    while (pos < len && (int)blocks.size() < kMaxBlocks) {
        int nl = doc_text.indexOf('\n', pos);
        int lineEnd = (nl == -1) ? len : nl;
        int lineLen = lineEnd - pos;

        bool isBlank = true;
        for (int i = pos; i < lineEnd; i++) {
            char c = doc_text[i];
            if (c != ' ' && c != '\t' && c != '\r') { isBlank = false; break; }
        }

        // フェンス付きコードブロック開始
        if (!isBlank && lineLen >= 3 && doc_text[pos] == '`' && doc_text[pos+1] == '`' && doc_text[pos+2] == '`') {
            flushParagraph(pos > 0 ? pos - 1 : pos);
            resetListCounters();

            int contentStart = (nl == -1) ? len : nl + 1;
            int searchPos = contentStart;
            int fenceEndLineStart = -1, fenceEndLineEnd = -1;

            while (searchPos <= len) {
                int innerNl = doc_text.indexOf('\n', searchPos);
                int innerLineEnd = (innerNl == -1) ? len : innerNl;
                if (innerLineEnd - searchPos >= 3 &&
                    doc_text[searchPos] == '`' && doc_text[searchPos+1] == '`' && doc_text[searchPos+2] == '`') {
                    fenceEndLineStart = searchPos;
                    fenceEndLineEnd = innerLineEnd;
                    break;
                }
                if (innerNl == -1) break;
                searchPos = innerNl + 1;
            }

            int contentEnd = (fenceEndLineStart != -1) ? (fenceEndLineStart > contentStart ? fenceEndLineStart - 1 : contentStart) : len;

            if ((int)blocks.size() < kMaxBlocks) {
                if (contentEnd > contentStart) {
                    pushSplitBlock(MdBlockType::CodeBlock, contentStart, contentEnd);
                } else {
                    MdBlock b{};
                    b.type = MdBlockType::CodeBlock;
                    b.srcOffset = contentStart;
                    b.srcLength = 0;
                    blocks.push_back(b);
                }
            }

            pos = (fenceEndLineEnd == -1) ? len : ((fenceEndLineEnd == len) ? len : fenceEndLineEnd + 1);
            continue;
        }

        // テーブル判定用（'|'を含む行のみ、区切り行チェックに進む）
        int quickPipe = -1;
        if (!isBlank) quickPipe = doc_text.indexOf('|', pos);
        uint8_t tblColCount = 0;
        uint8_t tblAlign[kMdTableMaxCols] = {};
        int tblDelimLineEnd = -1;
        bool isTableStart = (quickPipe != -1 && quickPipe < lineEnd) &&
                             detectTableStart(pos, lineEnd, len, tblColCount, tblAlign, tblDelimLineEnd);

        if (isBlank) {
            flushParagraph(pos > 0 ? pos - 1 : pos);
            // 空行だけではリストの番号は途切れさせない（tight/looseリスト双方に対応）
        } else if (tryParseThematicBreak(pos, lineEnd)) {
            // 水平線（***, ---, ___）
            flushParagraph(pos > 0 ? pos - 1 : pos);
            resetListCounters();

            if ((int)blocks.size() < kMaxBlocks) {
                MdBlock b{};
                b.type = MdBlockType::HorizontalRule;
                b.srcOffset = pos;
                b.srcLength = 0; // テキストは持たない。render()内で直接罫線を描画する
                blocks.push_back(b);
            }
        } else if (lineLen >= 2 && doc_text[pos] == '#') {
            flushParagraph(pos > 0 ? pos - 1 : pos);
            resetListCounters();
            int level = 0, i = pos;
            while (i < lineEnd && doc_text[i] == '#' && level < 3) { level++; i++; }
            while (i < lineEnd && doc_text[i] == ' ') i++;

            MdBlock b{};
            b.type = (level == 1) ? MdBlockType::H1 : (level == 2 ? MdBlockType::H2 : MdBlockType::H3);
            b.srcOffset = i;
            b.srcLength = lineEnd - i;

            uint16_t linkOff, linkLen;
            if (findFirstInlineLink(b.srcOffset, b.srcOffset + b.srcLength, linkOff, linkLen)) {
                b.urlOffset = linkOff;
                b.urlLength = linkLen;
            }

            blocks.push_back(b);
        } else if (lineLen >= 2 && doc_text[pos] == '!' && doc_text[pos + 1] == '[') {
            flushParagraph(pos > 0 ? pos - 1 : pos);
            resetListCounters();
            int pOpen = doc_text.indexOf('(', pos);
            int pClose = doc_text.indexOf(')', pos);
            if (pOpen != -1 && pClose != -1 && pOpen < lineEnd && pClose <= lineEnd) {
                MdBlock b{};
                b.type = MdBlockType::Image;
                b.srcOffset = pOpen + 1;
                b.srcLength = pClose - (pOpen + 1);
                blocks.push_back(b);
            }
        } else if (isTableStart) {
            // ---- テーブル ----
            flushParagraph(pos > 0 ? pos - 1 : pos);
            resetListCounters();

            // ヘッダ行
            if ((int)blocks.size() < kMaxBlocks) {
                MdBlock b{};
                b.type = MdBlockType::TableRow;
                b.tableIsHeader = true;
                b.tableColCount = tblColCount;
                for (int c = 0; c < kMdTableMaxCols; c++) b.tableAlign[c] = tblAlign[c];
                uint8_t cellCount = 0;
                splitTableRow(pos, lineEnd, b.tableCellOffset, b.tableCellLength, tblColCount, cellCount);
                blocks.push_back(b);
            }

            // 区切り行を読み飛ばして、続くデータ行を読めるだけ読む
            // （空行、'|'を含まない行、または文書末尾でテーブル終了とみなす）
            int dataPos = (tblDelimLineEnd == len) ? len : tblDelimLineEnd + 1;
            while (dataPos < len && (int)blocks.size() < kMaxBlocks) {
                int rNl = doc_text.indexOf('\n', dataPos);
                int rLineEnd = (rNl == -1) ? len : rNl;

                bool rBlank = true;
                for (int k = dataPos; k < rLineEnd; k++) {
                    char ch = doc_text[k];
                    if (ch != ' ' && ch != '\t' && ch != '\r') { rBlank = false; break; }
                }
                if (rBlank) break;

                int rPipe = doc_text.indexOf('|', dataPos);
                if (rPipe == -1 || rPipe >= rLineEnd) break; // '|'の無い行でテーブル終了

                MdBlock rb{};
                rb.type = MdBlockType::TableRow;
                rb.tableIsHeader = false;
                rb.tableColCount = tblColCount;
                for (int c = 0; c < kMdTableMaxCols; c++) rb.tableAlign[c] = tblAlign[c];
                uint8_t rCellCount = 0;
                splitTableRow(dataPos, rLineEnd, rb.tableCellOffset, rb.tableCellLength, tblColCount, rCellCount);
                blocks.push_back(rb);

                dataPos = (rNl == -1) ? len : rNl + 1;
            }

            pos = dataPos;
            continue; // posを直接更新したので、ループ末尾の共通処理をスキップする
        } else {
            int qDepth, qContentStart;
            if (tryParseBlockquote(pos, lineEnd, qDepth, qContentStart)) {
                flushParagraph(pos > 0 ? pos - 1 : pos);
                resetListCounters();

                if ((int)blocks.size() < kMaxBlocks) {
                    MdBlock b{};
                    b.type = MdBlockType::Quote;
                    b.srcOffset = qContentStart;
                    b.srcLength = lineEnd - qContentStart;
                    b.quoteDepth = (uint8_t)qDepth;

                    uint16_t linkOff, linkLen;
                    if (findFirstInlineLink(b.srcOffset, b.srcOffset + b.srcLength, linkOff, linkLen)) {
                        b.urlOffset = linkOff;
                        b.urlLength = linkLen;
                    }

                    blocks.push_back(b);
                }
            } else {
                int indent, number, contentStart;
                bool ordered, isCheckbox, checked;
                if (tryParseListItem(pos, lineEnd, indent, ordered, number, contentStart, isCheckbox, checked)) {
                    flushParagraph(pos > 0 ? pos - 1 : pos);

                    if ((int)blocks.size() < kMaxBlocks) {
                        // このリスト項目より深いネストのカウンタは新しいサブリストの
                        // 開始として扱うためリセットする
                        for (int lvl = indent + 1; lvl < kMaxListLevels; lvl++) orderedCounter[lvl] = 0;

                        MdBlock b{};
                        b.type = MdBlockType::ListItem;
                        b.srcOffset = contentStart;
                        b.srcLength = lineEnd - contentStart;
                        b.listIndent = (uint8_t)indent;
                        b.listOrdered = ordered;
                        b.listIsCheckbox = isCheckbox;
                        b.listChecked = checked;

                        if (ordered) {
                            orderedCounter[indent]++;
                            b.listNumber = orderedCounter[indent];
                        } else {
                            orderedCounter[indent] = 0;
                            b.listNumber = 0;
                        }

                        uint16_t linkOff, linkLen;
                        if (findFirstInlineLink(b.srcOffset, b.srcOffset + b.srcLength, linkOff, linkLen)) {
                            b.urlOffset = linkOff;
                            b.urlLength = linkLen;
                        }

                        blocks.push_back(b);
                    }
                } else {
                    MdBlock linkBlock{};
                    if (tryParseWholeLineLink(pos, lineEnd, linkBlock)) {
                        flushParagraph(pos > 0 ? pos - 1 : pos);
                        resetListCounters();
                        if ((int)blocks.size() < kMaxBlocks) blocks.push_back(linkBlock);
                    } else if (paraStart < 0) {
                        paraStart = pos;
                        resetListCounters(); // 通常の段落が始まったのでリストは終了
                    }
                }
            }
        }

        pos = (nl == -1) ? len : nl + 1;
    }
    flushParagraph(len);
}

// ---------- レイアウト（高さ事前計算） ----------

FixedString<kMdBlockTextBytes> MarkdownView::formatBlockText(const MdBlock& b) const {
    FixedString<kMdBlockTextBytes> raw;
    switch (b.type) {
        case MdBlockType::H1:
        case MdBlockType::H2:
        case MdBlockType::H3: {
            raw.assign(doc_text.c_str() + b.srcOffset, b.srcLength);
            FixedString<kMdBlockTextBytes> result;
            result.append("**");
            result.append(applyInlineMarkdown(raw));
            result.append("**");
            return result;
        }
        case MdBlockType::Link: {
            raw.assign(doc_text.c_str() + b.srcOffset, b.srcLength);
            FixedString<kMdBlockTextBytes> result;
            result.append("_");
            result.append(raw);
            result.append("_"); // 下線で視覚的に示す
            return result;
        }
        case MdBlockType::ListItem: {
            raw.assign(doc_text.c_str() + b.srcOffset, b.srcLength);
            if (b.listIsCheckbox) {
                // マーカーはアイコン(IconID::CheckboxOn/Off)側で表現するため、
                // テキスト側には付与しない
                return applyInlineMarkdown(raw);
            }
            FixedString<kMdBlockTextBytes> result;
            if (b.listOrdered) {
                result.appendFormat("%u.", (unsigned)b.listNumber);
            } else {
                // 記号自体はネスト段によらず統一（フォントの文字種カバレッジに配慮し、
                // 絵文字的な行頭記号は使わずASCIIのみを使用）。段の深さはインデント幅で表現する。
                result.append("-");
            }
            result.append(" ");
            result.append(applyInlineMarkdown(raw));
            return result;
        }
        case MdBlockType::Quote: {
            raw.assign(doc_text.c_str() + b.srcOffset, b.srcLength);
            return applyInlineMarkdown(raw);
        }
        case MdBlockType::HorizontalRule:
        case MdBlockType::TableRow:
            return FixedString<kMdBlockTextBytes>(); // どちらもLabel1個には対応しない要素。専用のバインド処理で個別に描画する
        case MdBlockType::CodeBlock:
            raw.assign(doc_text.c_str() + b.srcOffset, b.srcLength);
            return raw;
        default: // Paragraph
            raw.assign(doc_text.c_str() + b.srcOffset, b.srcLength);
            return applyInlineMarkdown(raw);
    }
}

FixedString<kMdBlockTextBytes> MarkdownView::getFormattedBlockText(int blockIdx, const MdBlock& b) {
    for (int i = 0; i < loadFormatCacheCount; i++) {
        if (loadFormatCacheBlockIdx[i] == blockIdx) return loadFormatCacheText[i];
    }
    FixedString<kMdBlockTextBytes> text = formatBlockText(b);
    if (loadFormatCacheCount < kLabelPoolSize) {
        loadFormatCacheText[loadFormatCacheCount] = text;
        loadFormatCacheBlockIdx[loadFormatCacheCount] = (int16_t)blockIdx;
        loadFormatCacheCount++;
    }
    return text;
}

void MarkdownView::layoutBlocks() {
    const int viewport_w = this->l_rect.w - SCROLL_L - kPadding * 2;
    int32_t y = kPadding;

    // layoutBlocks()はここから全ブロックを先頭順に処理する。直後にload()から呼ばれる
    // bindVisibleBlocks(true)は同じ先頭側のブロックを再度整形することになるため、
    // ここで新しくキャッシュを積み直す(前回のload()分は破棄してよい)。
    loadFormatCacheCount = 0;

    for (size_t idx = 0; idx < blocks.size(); idx++) {
        MdBlock& b = blocks[idx];

        if (b.type == MdBlockType::Image) {
            FixedString<PICO_PATH_LEN> path;
            resolveRef(doc_text.c_str() + b.srcOffset, b.srcLength, path);
            uint16_t w = 0, h = kPadding;
            //bindImageSlot()と同じ幅・大きさの上限で測る(JPEG・PNGは縮めた後の高さ)
            if (!Image::DisplaySize(path.c_str(), viewport_w, kImageMaxBytes, w, h)) h = kPadding;
            b.height = h;
        }
        else if (b.type == MdBlockType::HorizontalRule) {
            // Labelを介さない固定高さの罫線
            b.height = kHrHeight;
        }
        else if (b.type == MdBlockType::CodeBlock) {
            measure_label->setMaxWidth(viewport_w - kPadding * 2); // 内側に余白を持たせる
            measure_label->setFontSize(this->body_font_);
            measure_label->setText(getFormattedBlockText((int)idx, b));
            // 背景ボックス分の余白。続きのある(分けた)コードブロックは余白を付けず、
            // 次の分と箱を隙間なく繋げる
            b.height = measure_label->getH() + (b.joinNext ? 0 : kPadding * 2);
        }
        else if (b.type == MdBlockType::Link) {
            measure_label->setMaxWidth(viewport_w);
            measure_label->setFontSize(this->body_font_);
            measure_label->setText(getFormattedBlockText((int)idx, b));
            b.height = measure_label->getH();
        }
        else if (b.type == MdBlockType::ListItem) {
            int indentPx = b.listIndent * kListIndentWidth;
            int extra = b.listIsCheckbox ? (checkboxIconPx + kCheckboxIconGap) : 0;
            int w = viewport_w - indentPx - extra;
            if (w < 20) w = 20; // 極端なネストでも最低限の幅を確保
            measure_label->setMaxWidth(w);
            measure_label->setFontSize(fontSizeForBlock(b.type));
            measure_label->setText(getFormattedBlockText((int)idx, b));
            int textH = measure_label->getH();
            // チェックボックス項目はアイコンの縦幅もブロック高さに含める
            b.height = b.listIsCheckbox ? (uint16_t)std::max<int>(textH, checkboxIconPx) : textH;
        }
        else if (b.type == MdBlockType::Quote) {
            // (quoteDepth+1)段分のインデント幅を、縦バーの描画スペースも兼ねて確保する
            int indentPx = (b.quoteDepth + 1) * kQuoteIndentWidth;
            int w = viewport_w - indentPx;
            if (w < 20) w = 20;
            measure_label->setMaxWidth(w);
            measure_label->setFontSize(fontSizeForBlock(b.type));
            measure_label->setText(getFormattedBlockText((int)idx, b));
            b.height = measure_label->getH();
        }
        else if (b.type == MdBlockType::TableRow) {
            // Labelでの折返し測定は行わない（テーブルは1行のみの直接描画のため）。
            // 行の高さはフォントの実サイズ(px) + 上下パディングで決まる固定値とする。
            int lineH = FontFn::GetFontSize(fontSizeForBlock(b.type));
            b.height = (uint16_t)std::max(kTableMinRowHeight, lineH + kTableCellPadding * 2);
        }
        else {
            measure_label->setMaxWidth(viewport_w);
            measure_label->setFontSize(fontSizeForBlock(b.type));
            measure_label->setText(getFormattedBlockText((int)idx, b));
            b.height = measure_label->getH();
        }

        b.y = y;

        // 連続する同種の要素同士は間隔を詰めて、まとまりを見やすくする
        int spacing = kBlockSpacing;
        if (b.joinNext) spacing = 0; // 長いブロックを分けた続き。1つのまとまりとして詰める
        if (b.type == MdBlockType::ListItem &&
            idx + 1 < blocks.size() && blocks[idx + 1].type == MdBlockType::ListItem) {
            spacing = kBlockSpacing / 2;
        }
        if (b.type == MdBlockType::Quote &&
            idx + 1 < blocks.size() && blocks[idx + 1].type == MdBlockType::Quote &&
            blocks[idx + 1].quoteDepth == b.quoteDepth) {
            spacing = kBlockSpacing / 2;
        }
        if (b.type == MdBlockType::TableRow &&
            idx + 1 < blocks.size() && blocks[idx + 1].type == MdBlockType::TableRow) {
            spacing = 0; // 行同士を隙間なく詰めて、罫線が格子状に繋がるようにする
        }

        y += b.height + spacing;
    }

    total_height = y;
    max_scroll_y = std::max(0, (int)total_height - (int)this->l_rect.h);
}

FontFn::FontSize MarkdownView::fontSizeForBlock(MdBlockType type) const {
    switch (type) {
        case MdBlockType::H1:       return FontFn::Bigger;
        case MdBlockType::H2:       return FontFn::Big;
        case MdBlockType::H3:       return FontFn::Normal;
        case MdBlockType::ListItem: return this->body_font_;
        case MdBlockType::Quote:    return this->body_font_;
        case MdBlockType::TableRow: return FontFn::Small; // 表は列の幅が狭いので本文の設定に従わせない
        default:                    return this->body_font_;
    }
}

// ---------- ウィジェットプールの再バインド（仮想化の核） ----------

void MarkdownView::bindVisibleBlocks(bool force) {
    const int viewport_top = scroll_y;
    const int viewport_bottom = scroll_y + this->l_rect.h;

    int lo = 0, hi = (int)blocks.size();
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (blocks[mid].y + (int)blocks[mid].height < viewport_top) lo = mid + 1;
        else hi = mid;
    }

    int labelSlot = 0, imageSlot = 0, checkboxSlot = 0;

    for (int i = lo; i < (int)blocks.size() && blocks[i].y < viewport_bottom; i++) {
        const MdBlock& b = blocks[i];

        if (b.type == MdBlockType::Image) {
            if (imageSlot >= kImagePoolSize) continue; // プール枯渇。TODO: 画像密度が高い文書向けにプール拡張を検討
            bindImageSlot(imageSlot++, i, force);
        } else if (b.type == MdBlockType::HorizontalRule || b.type == MdBlockType::TableRow) {
            continue; // Labelを持たない要素。renderDecorations()内で直接描画する
        } else {
            if (labelSlot >= kLabelPoolSize) continue;
            bindLabelSlot(labelSlot++, i, force);

            if (b.type == MdBlockType::ListItem && b.listIsCheckbox && checkboxSlot < kCheckboxIconPoolSize) {
                bindCheckboxIconSlot(checkboxSlot++, i, force);
            }
        }
    }

    for (; labelSlot < kLabelPoolSize; labelSlot++) hideLabelSlot(labelSlot);
    for (; imageSlot < kImagePoolSize; imageSlot++) hideImageSlot(imageSlot);
    for (; checkboxSlot < kCheckboxIconPoolSize; checkboxSlot++) hideCheckboxIconSlot(checkboxSlot);
}

void MarkdownView::bindLabelSlot(int slot, int blockIdx, bool force) {
    if (!force && boundLabelBlock[slot] == blockIdx) {
        labelPool[slot]->setVisible(true);
        return;
    }
    const MdBlock& b = blocks[blockIdx];
    Label<kMdBlockTextBytes>* lbl = labelPool[slot];

    lbl->setNoBackground();
    lbl->setBorder(PICO_BLACK, 0);
    lbl->setTextColor(PICO_BLACK);

    if (b.type == MdBlockType::CodeBlock) {
        lbl->setDisableAutoTextDecoration(true);
        lbl->setMaxWidth(this->l_rect.w - SCROLL_L - kPadding * 4);
        lbl->setBackgroundColor(PICO_LIGHTGREY);
        lbl->setBorder(PICO_DARKGREY, 1);
        lbl->setFontSize(this->body_font_);
        lbl->setText(getFormattedBlockText(blockIdx, b));
        lbl->setX(kPadding);
    } else if (b.type == MdBlockType::Link) {
        if(lbl->getDisableAutoTextDecoration())
            lbl->setDisableAutoTextDecoration(false);
        lbl->setMaxWidth(this->l_rect.w - SCROLL_L - kPadding * 2);
        lbl->setTextColor(PICO_BLUE);
        lbl->setFontSize(this->body_font_);
        lbl->setText(getFormattedBlockText(blockIdx, b));
        lbl->setX(kPadding);
    } else if (b.type == MdBlockType::ListItem) {
        if(lbl->getDisableAutoTextDecoration())
            lbl->setDisableAutoTextDecoration(false);
        int indentPx = b.listIndent * kListIndentWidth;
        int extra = b.listIsCheckbox ? (checkboxIconPx + kCheckboxIconGap) : 0;
        int w = this->l_rect.w - SCROLL_L - kPadding * 2 - indentPx - extra;
        if (w < 20) w = 20;
        lbl->setMaxWidth(w);
        lbl->setFontSize(fontSizeForBlock(b.type));
        lbl->setText(getFormattedBlockText(blockIdx, b));
        lbl->setX(kPadding + indentPx + extra);
    } else if (b.type == MdBlockType::Quote) {
        if(lbl->getDisableAutoTextDecoration())
            lbl->setDisableAutoTextDecoration(false);
        int indentPx = (b.quoteDepth + 1) * kQuoteIndentWidth;
        int w = this->l_rect.w - SCROLL_L - kPadding * 2 - indentPx;
        if (w < 20) w = 20;
        lbl->setMaxWidth(w);
        lbl->setTextColor(kQuoteTextColor); // 引用であることを視覚的に区別するため、やや薄い色にする
        lbl->setFontSize(fontSizeForBlock(b.type));
        lbl->setText(getFormattedBlockText(blockIdx, b));
        lbl->setX(kPadding + indentPx);
    } else {
        if(lbl->getDisableAutoTextDecoration())
            lbl->setDisableAutoTextDecoration(false);
        lbl->setMaxWidth(this->l_rect.w - SCROLL_L - kPadding * 2);
        lbl->setFontSize(fontSizeForBlock(b.type));
        lbl->setText(getFormattedBlockText(blockIdx, b));
        lbl->setX(kPadding);
    }

    lbl->setY(b.y);
    lbl->setVisible(true);
    boundLabelBlock[slot] = blockIdx;
}

void MarkdownView::bindImageSlot(int slot, int blockIdx, bool force) {
    if (!force && boundImageBlock[slot] == blockIdx) {
        imagePool[slot]->setVisible(true);
        return;
    }
    const MdBlock& b = blocks[blockIdx];
    Image* img = imagePool[slot];

    FixedString<PICO_PATH_LEN> imgPath;
    resolveRef(doc_text.c_str() + b.srcOffset, b.srcLength, imgPath);
    img->setMaxSize(this->l_rect.w - SCROLL_L - kPadding * 2, kImageMaxBytes);  // layoutBlocks()の viewport_w と同じ
    img->setPath(imgPath);
    img->setX(kPadding);
    img->setY(b.y);
    img->setVisible(true);

    boundImageBlock[slot] = blockIdx;
}

// チェックボックス項目のマーカー用アイコンをバインドする。イミュータブル表示専用
// （タップでの状態変更は行わない）。テキスト側(bindLabelSlot)とは独立して、
// 同じブロックの左側に重ねて配置する。
void MarkdownView::bindCheckboxIconSlot(int slot, int blockIdx, bool force) {
    if (!force && boundCheckboxIconBlock[slot] == blockIdx) {
        checkboxIconPool[slot]->setVisible(true);
        return;
    }
    const MdBlock& b = blocks[blockIdx];
    Icon* icon = checkboxIconPool[slot];

    icon->setIconId(b.listChecked ? IconID::CheckboxOn : IconID::CheckboxOff);

    int indentPx = b.listIndent * kListIndentWidth;
    icon->setX(kPadding + indentPx);
    icon->setY(b.y);
    icon->setVisible(true);

    boundCheckboxIconBlock[slot] = blockIdx;
}

void MarkdownView::hideLabelSlot(int slot) {
    if (boundLabelBlock[slot] == -1) return;
    labelPool[slot]->setVisible(false);
    boundLabelBlock[slot] = -1;
}

void MarkdownView::hideImageSlot(int slot) {
    if (boundImageBlock[slot] == -1) return;
    imagePool[slot]->setVisible(false);
    boundImageBlock[slot] = -1;
}

void MarkdownView::hideCheckboxIconSlot(int slot) {
    if (boundCheckboxIconBlock[slot] == -1) return;
    checkboxIconPool[slot]->setVisible(false);
    boundCheckboxIconBlock[slot] = -1;
}

// ---------- 装飾の直接描画（水平線の罫線・引用の縦バー・テーブルの罫線） ----------
// Labelプールに乗らない/乗せる必要のない視覚要素を、bindVisibleBlocks()と同じ
// ビューポート走査ロジックでビューポート内のみ対象に直接描画する。
// render()の最後（子ウィジェット描画の前）に呼び出す想定。
void MarkdownView::renderDecorations() {
    const int viewport_top = scroll_y;
    const int viewport_bottom = scroll_y + this->l_rect.h;

    int lo = 0, hi = (int)blocks.size();
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (blocks[mid].y + (int)blocks[mid].height < viewport_top) lo = mid + 1;
        else hi = mid;
    }

    const Rect g_rect = this->getScreenRect();
    const int contentTop = g_rect.y - scroll_y; // scroll_y=0のときの「文書y=0」が画面上で来る位置
    const int viewport_w = this->l_rect.w - SCROLL_L - kPadding * 2;

    // 枠線(1px)を潰さないよう、描画可能な縦範囲を1pxずつ内側に絞る
    const int clipTop = g_rect.y + 1;
    const int clipBottom = g_rect.y + g_rect.h - 1;

    // テーブルのセル文字を描画する際、フォントはセル単位ではなくテーブル単位で
    // 1度だけ適用する（頻繁な切替を避けるため）。描画が1件でもあれば、
    // 関数末尾でFontFn::SetDefault()により必ずデフォルトフォントへ戻す。
    bool tableFontApplied = false;
    const FontFn::FontSize tableFontSize = fontSizeForBlock(MdBlockType::TableRow);

    for (int i = lo; i < (int)blocks.size() && blocks[i].y < viewport_bottom; i++) {
        const MdBlock& b = blocks[i];

        if (b.type == MdBlockType::HorizontalRule) {
            int lineY = contentTop + (int)b.y + (int)b.height / 2;
            if (lineY < clipTop || lineY >= clipBottom) continue;
            OSData::frame->fillRect(g_rect.x + kPadding, lineY, viewport_w, 1, kHrColor);
        } else if (b.type == MdBlockType::Quote) {
            int barTop = contentTop + (int)b.y;
            int barBottom = barTop + (int)b.height;
            if (barTop < clipTop) barTop = clipTop;
            if (barBottom > clipBottom) barBottom = clipBottom;
            if (barBottom <= barTop) continue;

            // ネスト段数分だけ縦バーを重ねて描画する（GitHub等の表示に準拠）
            for (int lvl = 0; lvl <= (int)b.quoteDepth; lvl++) {
                int barX = g_rect.x + kPadding + lvl * kQuoteIndentWidth;
                OSData::frame->fillRect(barX, barTop, kQuoteBarWidth, barBottom - barTop, kQuoteBarColor);
            }
        } else if (b.type == MdBlockType::TableRow) {
            int rowTop = contentTop + (int)b.y;
            int rowBottom = rowTop + (int)b.height;

            int drawTop = rowTop, drawBottom = rowBottom;
            if (drawTop < clipTop) drawTop = clipTop;
            if (drawBottom > clipBottom) drawBottom = clipBottom;

            int colCount = std::max<int>(1, (int)b.tableColCount);
            int colWidth = viewport_w / colCount;

            // ヘッダ行の背景（罫線・文字より先に塗る）
            if (b.tableIsHeader && drawBottom > drawTop) {
                OSData::frame->fillRect(g_rect.x + kPadding, drawTop, viewport_w, drawBottom - drawTop, kTableHeaderBgColor);
            }

            // 上辺（先頭行なら表全体の上端、以降の行では前の行との境界線を兼ねる）
            if (rowTop >= clipTop && rowTop < clipBottom) {
                OSData::frame->fillRect(g_rect.x + kPadding, rowTop, viewport_w, 1, kTableLineColor);
            }
            // 下辺（このテーブルの最後の行のときだけ描画し、二重線にならないようにする）
            bool isLastRow = (i + 1 >= (int)blocks.size()) || (blocks[i + 1].type != MdBlockType::TableRow);
            if (isLastRow && rowBottom > clipTop && rowBottom <= clipBottom) {
                OSData::frame->fillRect(g_rect.x + kPadding, rowBottom - 1, viewport_w, 1, kTableLineColor);
            }
            // 縦罫線（列の左右境界。右端は割り切れない余りを吸収して確実に内側に収める）
            if (drawBottom > drawTop) {
                for (int c = 0; c <= colCount; c++) {
                    int lineX = (c == colCount)
                        ? (g_rect.x + kPadding + viewport_w - 1)
                        : (g_rect.x + kPadding + c * colWidth);
                    OSData::frame->fillRect(lineX, drawTop, 1, drawBottom - drawTop, kTableLineColor);
                }
            }

            // セルのテキストをLabelを介さず直接frameへ描画する。マークアップ解釈・折返しは
            // 行わない（1行のみ、列幅を超える分はclipRectで切り詰める）。
            // 行の一部だけが縦方向にはみ出て見えている場合はテキストを描かない
            // （文字が枠外へはみ出て描画されるのを避けるための簡易対策）。
            bool rowFullyVisible = (rowTop >= clipTop) && (rowBottom <= clipBottom);
            if (rowFullyVisible) {
                if (!tableFontApplied) {
                    FontFn::SetFontSize(tableFontSize);
                    OSData::frame->setTextColor(kTableTextColor);
                    tableFontApplied = true;
                }

                int textY = rowTop + kTableCellPadding;
                for (int c = 0; c < b.tableColCount && c < kMdTableMaxCols; c++) {
                    int cellW = colWidth - kTableCellPadding * 2;
                    if (cellW < 4) continue;
                    int cellBaseX = g_rect.x + kPadding + c * colWidth + kTableCellPadding;

                    FixedString<kMdBlockTextBytes> cellText = formatTableCellText(b.tableCellOffset[c], b.tableCellLength[c]);

                    // 列の寄せ(0=left,1=center,2=right)に応じて描画開始X座標を調整する。
                    // clipRect自体はセル全体の範囲を使うので、はみ出した分は
                    // 寄せの方向によらず正しく切り詰められる。
                    int textW = OSData::frame->textWidth(cellText.c_str());
                    int alignOffset = 0;
                    if (b.tableAlign[c] == 1) {       // center
                        alignOffset = (cellW - textW) / 2;
                    } else if (b.tableAlign[c] == 2) { // right
                        alignOffset = cellW - textW;
                    }
                    if (alignOffset < 0) alignOffset = 0;

                    ScopedClip clip(cellBaseX, textY, cellW, (int)b.height);
                    OSData::frame->setCursor(cellBaseX + alignOffset, textY);
                    OSData::frame->print(cellText.c_str());
                }
            }
        }
    }

    // テーブルの描画で切り替えたフォント・文字色は、この関数を抜ける前に必ず
    // デフォルトへ戻す（ITextColor::textColorDefault()相当）
    if (tableFontApplied) {
        FontFn::SetDefault();
        OSData::frame->setTextColor(PICO_FORECOLOR);
    }
}

// ---------- タッチ（スクロールバー領域のみでドラッグ、ScrollContainerと同じ流儀） ----------

void MarkdownView::causeOnPressStart() {
    Widget::causeOnPressStart();

    press_start_x = OSData::touchX - getScreenX();
    press_start_y = OSData::touchY - getScreenY();
    moved_beyond_threshold = false;

    is_scrolling = (press_start_x >= this->l_rect.w - SCROLL_L);
    sy = press_start_y;
    s_scroll_y = scroll_y;
}

void MarkdownView::causeOnPressMove() {
    Widget::causeOnPressMove();

    int rx = OSData::touchX - getScreenX();
    int ry = OSData::touchY - getScreenY();
    if (abs(rx - press_start_x) > kTapThreshold || abs(ry - press_start_y) > kTapThreshold) {
        moved_beyond_threshold = true;
    }

    int new_y;
    if (is_scrolling) {
        // スクロールバーの帯: つまみが指に付いてくる
        new_y = s_scroll_y + ((float)(ry - sy) / (float)this->l_rect.h) * max_scroll_y;
    } else {
        // 本体: しきい値を超えて動かしたら、中身が指に付いてくる(リンクのタップとは両立)
        if (!moved_beyond_threshold) return;
        new_y = s_scroll_y - (ry - sy);
    }
    scroll_y = constrain(new_y, 0, max_scroll_y);

    unsigned long now = millis();
    if (now - last_scroll_render_ms < 33) return;
    last_scroll_render_ms = now;

    bindVisibleBlocks(false);
    this->needsRender();
    for (int i = 0; i < kLabelPoolSize; i++) labelPool[i]->needsRender();
    for (int i = 0; i < kImagePoolSize; i++) imagePool[i]->needsRender();
    for (int i = 0; i < kCheckboxIconPoolSize; i++) checkboxIconPool[i]->needsRender();
}
// スクロール位置を直接指定する。範囲外は端で止める。
// ドラッグ時(causeOnPressMove)と同じ後始末 — 表示ブロックの貼り直しと、
// プールのウィジェットへの再描画要求 — をまとめて行う。
void MarkdownView::setScrollY(int y) {
    const int clamped = constrain(y, 0, max_scroll_y);
    if (clamped == scroll_y) return;

    scroll_y = clamped;

    bindVisibleBlocks(false);
    this->needsRender();
    for (int i = 0; i < kLabelPoolSize; i++) labelPool[i]->needsRender();
    for (int i = 0; i < kImagePoolSize; i++) imagePool[i]->needsRender();
    for (int i = 0; i < kCheckboxIconPoolSize; i++) checkboxIconPool[i]->needsRender();
}

int MarkdownView::findBlockAtScreenY(int screenY) const {
    int docY = screenY + scroll_y;
    int lo = 0, hi = (int)blocks.size();
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (blocks[mid].y + (int)blocks[mid].height < docY) lo = mid + 1;
        else hi = mid;
    }
    if (lo < (int)blocks.size() && docY >= blocks[lo].y && docY < blocks[lo].y + (int)blocks[lo].height) {
        return lo;
    }
    return -1;
}

void MarkdownView::causeOnPressEnd() {
    Widget::causeOnPressEnd();

    if (!is_scrolling && !moved_beyond_threshold) {
        int ry = OSData::touchY - getScreenY();
        int idx = findBlockAtScreenY(ry);
        // Link型の行だけでなく、段落/見出し/リスト項目/引用にインラインリンクが
        // 見つかっている場合(urlLength > 0)もタップで開けるようにする。
        // 1ブロックに複数リンクがある場合は最初の1件のみが対象になる点に注意。
        if (idx >= 0 && blocks[idx].urlLength > 0 && on_link_tap) {
            FixedString<PICO_PATH_LEN> url;
            url.assign(doc_text.c_str() + blocks[idx].urlOffset, blocks[idx].urlLength);
            on_link_tap(url);
        }
    }

    is_scrolling = false;
}

// ---------- 描画（枠・スクロールバー・装飾のみ。背景/子はコンポジタが処理） ----------

void MarkdownView::render() {
    if(!this->visible) return;
    if(!this->needs_redraw) return;

    if (prev_l_rect != l_rect) {
        markdirty(this->getScreenPrevRect());
    }

    const Rect g_rect = this->getScreenRect();

    OSData::frame->drawRect(g_rect.x, g_rect.y, g_rect.w, g_rect.h, PICO_BLACK);

    const int bar_x = g_rect.x + g_rect.w - SCROLL_L;
    const int bar_y = g_rect.y;
    const int bar_w = SCROLL_L;
    const int bar_h = g_rect.h;

    if (max_scroll_y > 0) {
        const int total_h = max_scroll_y + bar_h;
        int thumb_h = std::max(10, (bar_h * bar_h) / total_h);
        if (thumb_h > bar_h) thumb_h = bar_h;
        const int thumb_y = bar_y + (scroll_y * (bar_h - thumb_h)) / max_scroll_y;

        OSData::frame->fillRect(bar_x + bar_w - kBarThickness, thumb_y, kBarThickness, thumb_h, PICO_LIGHTGREY);
    }

    renderDecorations();

    markdirty(g_rect);
    prev_l_rect.copy(l_rect);

    this->needs_redraw = false;
}
