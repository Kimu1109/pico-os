#include "hal/CardKB_Keymap.hpp"

namespace {
    using KeyInputFunctions::Event;
    using KeyInputFunctions::Key;

    // キー番号 → 文字(通常 / Aa / Sym / Fn)。M5Unit-KEYBOARD(MIT、M5Stack)の unit_CardKB2UART.cpp の表から。
    // 0は文字にならないキー(欠番・Aa・Fn・Sym)。0x08=Delete(後退)、0x0A=Enter、27=Esc。
    // 4列目(Fn)はI2Cモードで本体が送る符号で、DecodeI2c() がキー番号へ引き戻すのに使う
    // (打鍵としての意味は KeyToEvent() の fn の分岐が決める)
    constexpr uint8_t kKeyMap[CardKbKeymap::kNumKeys][4] = {
        {'1','1','!',27},  {'2','2','@',128}, {'3','3','#',129}, {'4','4','$',130}, {'5','5','%',131},
        {'6','6','^',132}, {'7','7','&',133}, {'8','8','*',134}, {'9','9','(',135}, {'0','0',')',136},
        {0,0,0,0},                                                              // 10: 欠番
        {'q','Q','~',137}, {'w','W','`',138}, {'e','E','?',139}, {'r','R','\\',140}, {'t','T','/',141},
        {'y','Y','|',142}, {'u','U','_',143}, {'i','I','-',144}, {'o','O','+',145}, {'p','P','=',146},
        {0x08,0x08,0x08,0x08},                                                  // 21: Delete
        {0,0,0,0},                                                              // 22: Aa
        {'a','A','{',148}, {'s','S','}',149}, {'d','D','^',181}, {'f','F','[',150}, {'g','G',']',151},
        {'h','H','"',152}, {'j','J','\'',153}, {'k','K',';',154}, {'l','L',':',155},
        {0x0A,0x0A,0x0A,0x0A},                                                  // 32: Enter
        {0,0,0,0}, {0,0,0,0},                                                   // 33: Fn, 34: Sym
        {'z','Z','z',180}, {'x','X','x',182}, {'c','C','c',183}, {'v','V','<',157}, {'b','B','>',158},
        {'n','N',',',159}, {'m','M','.',160},
        {' ',' ',' ',161},                                                      // 42: Space
    };
}

bool CardKbKeymap::KeyToEvent(int key, bool fn, bool sym, bool caps, Event& out){
    out = Event{};
    if(key < 0 || key >= kNumKeys) return false;
    if(caps) out.mods |= KeyInputFunctions::Shift;

    if(fn){
        //Fn+Sym+数字は本体のモード切り替え。打鍵にしない
        if(sym) return false;
        switch(key){
            case kKey1:      out.key = Key::Escape; return true;
            case kKeyD:      out.key = Key::Up;     return true;
            case kKeyZ:      out.key = Key::Left;   return true;
            case kKeyX:      out.key = Key::Down;   return true;
            case kKeyC:      out.key = Key::Right;  return true;
            case kKeyDelete: out.key = Key::Delete; return true;
            case kKeyEnter:  out.key = Key::Tab;    out.mods = 0; return true;
            case kKeySpace:  out.key = Key::Zenhan; out.mods = 0; return true;
            default: break;
        }
        const char c = (char)kKeyMap[key][0];
        if(c >= 'a' && c <= 'z'){
            out.key  = Key::Char;
            out.cp   = (uint32_t)c;     //Ctrl+文字は小文字で送る(USBシリアルの "key 1 u+63" と同じ)
            out.mods = KeyInputFunctions::Ctrl;
            return true;
        }
        return false;   //Fn+数字等は割り当てなし
    }

    const uint8_t c = kKeyMap[key][sym ? 2 : (caps ? 1 : 0)];
    if(c == 0) return false;
    if(c == 0x08){ out.key = Key::Backspace; return true; }
    if(c == 0x0A){ out.key = Key::Enter;     return true; }
    out.key = Key::Char;
    out.cp  = c;
    return true;
}

int CardKbKeymap::KeyFromFnCode(uint8_t code){
    if(code == 0) return -1;
    for(int k = 0; k < kNumKeys; k++){
        if(kKeyMap[k][3] == code) return k;
    }
    return -1;
}

bool CardKbKeymap::DecodeI2c(uint8_t raw, Event& out){
    out = Event{};
    if(raw >= 0x20 && raw <= 0x7E){
        out.key = Key::Char;
        out.cp  = raw;
        return true;
    }
    switch(raw){
        case 0x08: case 0x7F: out.key = Key::Backspace; return true;
        case 0x09:            out.key = Key::Tab;       return true;
        case 0x0A: case 0x0D: out.key = Key::Enter;     return true;
        case 0x1B:            return KeyToEvent(kKey1, true, false, false, out);   //Fn+1
        default: break;
    }
    //Fnの段の符号(初代CardKBのカーソル 0xB4〜0xB7 も同じ値)。UARTと同じ表で意味を決める
    if(raw >= 0x80){
        const int key = KeyFromFnCode(raw);
        if(key >= 0) return KeyToEvent(key, true, false, false, out);
    }
    return false;   //0(押していない)・読み出しのゴミ(0x01等)・割り当てなし
}
