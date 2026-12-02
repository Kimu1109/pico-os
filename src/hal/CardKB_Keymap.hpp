#pragma once
#include <cstdint>
#include "system/KeyInput_Functions.hpp"

// CardKB2のキーと組み合わせの表。**I2CモードとUARTモードの両方がここを通る**ので、
// 半角/全角・矢印・Ctrl+英字などの組み合わせは、どちらのモードでも同じキーで同じ打鍵になる。
// 描画にもシリアルにもI2Cにも依存しない(ホストテストはこれだけで確かめられる)。
//
// ---- 2つのモードで届くもの ----
//   UART(CardKbUart): キー番号と押した/離した。修飾キー(Aa/Sym/Fn)の状態はPico側が持ち、KeyToEvent() へ渡す
//   I2C (CardKbFunctions): 本体が修飾キーを反映した1バイト。ASCIIはそのまま文字、
//        0x80以上は本体のFnの段の符号(下の表の4列目。M5Unit-KEYBOARDの表と同じ)なので、
//        キー番号へ引き戻してから KeyToEvent(fn=true) を通す(DecodeI2c())。
//        → Fnの組み合わせの意味はUARTと同じ表1つで決まる
//
// ---- 組み合わせ(pico-os独自。キー番号で決める) ----
//   Fn+Space = 半角/全角(日本語⇔英字。PCの Ctrl+Space と同じ。Fn は Ctrl の役なので)
//   Fn+Enter = Tab      Fn+1 = Esc      Fn+Del = Delete
//   Fn+D/Z/X/C = ↑←↓→(CardKB2の印字どおり)。Aa(Shift)が効いていればShift付き(範囲選択)
//   Fn+それ以外の英字 = Ctrl+英字(小文字)。Ctrl+D/Z/X/C は矢印に取られて打てない
//   Fn+Sym+数字 = 本体のモード切り替え(Fn+Sym+1=I2C / 2=UART)なので打鍵にしない
//   Fn+数字(1以外) = 割り当てなし
//
// ---- モードによって違ってしまうところ(本体が送るものの違い) ----
//   - I2Cでは本体がFn+Enter・Fn+Delを普通の Enter・Backspace と同じ符号で送るので、Tab・Delete にならない
//   - I2CのFnの段は Shift を伝えないので、矢印にShiftは付かない
//   - I2Cで本体がFnの段の符号を送るかは**実物では未確認**(M5のライブラリは0x7Fより上を捨てている。Todoist参照)。
//     送らない場合、I2CではFnの組み合わせが使えない(日本語の切り替えは Ctrl+Space の代わりが無いので
//     キー盤の切り替えボタンを使う)。知らない符号は CardKbFunctions がログに1回出す
namespace CardKbKeymap {

    constexpr int kNumKeys = 43;

    // キー番号 = 行×11+列(4行×11列。10番は欠番)
    constexpr int kKey1      = 0;
    constexpr int kKeyDelete = 21;
    constexpr int kKeyAa     = 22;
    constexpr int kKeyD      = 25;
    constexpr int kKeyEnter  = 32;
    constexpr int kKeyFn     = 33;
    constexpr int kKeySym    = 34;
    constexpr int kKeyZ      = 35;
    constexpr int kKeyX      = 36;
    constexpr int kKeyC      = 37;
    constexpr int kKeySpace  = 42;

    inline bool IsModifier(int k){ return k == kKeyAa || k == kKeyFn || k == kKeySym; }

    // キー番号と修飾キーの状態 → 打鍵。打鍵にならなければfalse
    bool KeyToEvent(int key, bool fn, bool sym, bool caps, KeyInputFunctions::Event& out);

    // I2Cモードの1バイト → 打鍵。打鍵として扱えない値(0=押していない、ゴミ、割り当てなし)はfalse
    bool DecodeI2c(uint8_t raw, KeyInputFunctions::Event& out);

    // 本体がFnの段で送る符号 → キー番号。Fnの段に無ければ-1(テスト・診断用)
    int KeyFromFnCode(uint8_t code);
}
