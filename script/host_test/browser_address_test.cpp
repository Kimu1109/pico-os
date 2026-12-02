// Markdownブラウザの場所の入力(BrowserAddress::ToLinkRef、apps/browser/Address_Input.hpp)の検証。
// 打たれた文字列 → リンクの参照(この後 MarkdownScene::onLinkTap() が今の文書を基準に解決する)。
#include "apps/browser/Address_Input.hpp"

#include <cstdio>
#include <cstring>

static int failures = 0;
static void expect(const char* in, const char* want){
    FixedString<PICO_STR_LL> out;
    const bool ok = BrowserAddress::ToLinkRef(in, out);
    const bool pass = want ? (ok && strcmp(out.c_str(), want) == 0) : !ok;
    printf("%s \"%s\" -> %s\n", pass ? "[ OK ]" : "[FAIL]", in ? in : "(null)", ok ? out.c_str() : "(false)");
    if(!pass) failures++;
}

int main(){
    //絶対URLはそのまま
    expect("http://example.com/docs/a.md", "http://example.com/docs/a.md");
    expect("https://example.com/", "https://example.com/");
    expect("HTTP://Example.com/x", "HTTP://Example.com/x");

    //http:// を省いたホスト名は補う
    expect("example.com", "http://example.com");
    expect("example.com/docs/a.md", "http://example.com/docs/a.md");
    expect("192.168.1.5:8080/x", "http://192.168.1.5:8080/x");
    expect("localhost:8000", "http://localhost:8000");
    expect("docs.example.com/intro.md", "http://docs.example.com/intro.md");

    //リンクと同じ扱い(相対・ルートから)
    expect("/docs/a.md", "/docs/a.md");
    expect("./a.md", "./a.md");
    expect("../a.md", "../a.md");
    expect("a.md", "a.md");
    expect("README.MD", "README.MD");
    expect("notes.txt", "notes.txt");
    expect("dir/a.md", "dir/a.md");
    expect("localhost", "localhost");   //点もポートも無い1語は相対

    //前後の空白は捨てる / 空はfalse
    expect("  example.com/a.md \n", "http://example.com/a.md");
    expect("", nullptr);
    expect("   ", nullptr);
    expect(nullptr, nullptr);

    //溢れはfalse(切り詰めた場所へ飛ばない)
    {
        char big[PICO_STR_LL + 16];
        memset(big, 'a', sizeof(big) - 1);
        big[sizeof(big) - 1] = '\0';
        expect(big, nullptr);
        //"http://" を足して溢れる場合も
        char host[PICO_STR_LL];
        memset(host, 'b', sizeof(host) - 1);
        host[sizeof(host) - 1] = '\0';
        memcpy(host, "x.com/", 6);
        expect(host, nullptr);
    }

    if(failures){ printf("%d failure(s)\n", failures); return 1; }
    printf("all passed\n");
    return 0;
}
