#pragma once

#include <cstring>
#include "util/FixedString.hpp"
#include "consts.hpp"

// Markdownブラウザの「場所の入力」(フッタをタップ / Ctrl+L)で打たれた文字列を、
// リンクの参照(MarkdownScene::onLinkTap() へ渡すもの)へ直す。描画にもSDにも依存しない。
//
// 入力は**今の文書の中のリンクと同じ扱い**にするのが基本(相対も絶対URLも、解決は onLinkTap() 任せ):
//   "http://host/a.md" / "https://…"   … そのまま(絶対URL)
//   "/docs/a.md"                        … ローカルならSDのルートから、リモートならそのサーバのルートから
//   "./a.md" "../a.md" "a.md" "dir/a.md" … 今の文書からの相対
// ただしブラウザのURL欄と同じく、**http:// を省いたホスト名は補う**:
//   "example.com" "example.com/a.md" "192.168.1.5:8080/x" "localhost:8000" → "http://" を前に付ける
// 見分けは「最初の '/' までの部分に ':' がある(ポート)、または '.' を含み、かつ入力全体が
// '/' を含まない1語なら .md/.txt で終わらない」。"intro.md" は相対、"example.com" はホストになる。
// "localhost" だけのような点もポートも無い1語は相対の扱い(http:// を付けて打てばよい)。
//
// 前後の空白は捨てる。空・溢れはfalse。
namespace BrowserAddress {

    namespace detail {
        inline bool EndsWithNoCase(const char* s, size_t len, const char* suffix){
            const size_t n = strlen(suffix);
            if(len < n) return false;
            for(size_t i = 0; i < n; i++){
                char c = s[len - n + i];
                if(c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
                if(c != suffix[i]) return false;
            }
            return true;
        }

        // http:// を補うべきホスト名らしい形か(上の説明を参照)
        inline bool LooksLikeHost(const char* s, size_t len){
            if(len == 0 || s[0] == '/' || s[0] == '.') return false;
            size_t first = 0;
            while(first < len && s[first] != '/') first++;
            bool dot = false;
            for(size_t i = 0; i < first; i++){
                if(s[i] == ':') return true;        //ポート
                if(s[i] == '.') dot = true;
            }
            if(!dot) return false;
            //"intro.md" のような1語のファイル名は相対
            if(first == len && (EndsWithNoCase(s, len, ".md") || EndsWithNoCase(s, len, ".txt") ||
                                EndsWithNoCase(s, len, ".markdown"))) return false;
            return true;
        }
    }

    // 入力 → リンクの参照。空・長すぎるならfalse
    template <size_t N>
    inline bool ToLinkRef(const char* input, FixedString<N>& out){
        out.clear();
        if(!input) return false;
        while(*input == ' ' || *input == '\t') input++;
        size_t len = strlen(input);
        while(len > 0 && (input[len - 1] == ' ' || input[len - 1] == '\t' ||
                          input[len - 1] == '\n' || input[len - 1] == '\r')) len--;
        if(len == 0) return false;

        //"scheme://" があればそのまま(未知のschemeは onLinkTap() 側の解決で弾かれる)
        bool has_scheme = false;
        for(size_t i = 0; i + 2 < len; i++){
            const char c = input[i];
            if(c == ':'){ has_scheme = (i > 0 && input[i + 1] == '/' && input[i + 2] == '/'); break; }
            if(!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                 c == '+' || c == '-' || c == '.')) break;
        }

        if(!has_scheme && detail::LooksLikeHost(input, len)){
            if(!out.assign("http://")) return false;
        }
        if(!out.append(input, len)){ out.clear(); return false; }
        return true;
    }
}
