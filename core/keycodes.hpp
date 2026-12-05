#pragma once

#include <array>
#include <cstdint>

namespace novadesk {

// Canonical keycodes matching USB HID Usage Page 0x07 (identical to SDL_Scancode!)
enum NDKeyCode : uint16_t {
    ND_KEY_UNKNOWN = 0,

    ND_KEY_A = 4,
    ND_KEY_B = 5,
    ND_KEY_C = 6,
    ND_KEY_D = 7,
    ND_KEY_E = 8,
    ND_KEY_F = 9,
    ND_KEY_G = 10,
    ND_KEY_H = 11,
    ND_KEY_I = 12,
    ND_KEY_J = 13,
    ND_KEY_K = 14,
    ND_KEY_L = 15,
    ND_KEY_M = 16,
    ND_KEY_N = 17,
    ND_KEY_O = 18,
    ND_KEY_P = 19,
    ND_KEY_Q = 20,
    ND_KEY_R = 21,
    ND_KEY_S = 22,
    ND_KEY_T = 23,
    ND_KEY_U = 24,
    ND_KEY_V = 25,
    ND_KEY_W = 26,
    ND_KEY_X = 27,
    ND_KEY_Y = 28,
    ND_KEY_Z = 29,

    ND_KEY_1 = 30,
    ND_KEY_2 = 31,
    ND_KEY_3 = 32,
    ND_KEY_4 = 33,
    ND_KEY_5 = 34,
    ND_KEY_6 = 35,
    ND_KEY_7 = 36,
    ND_KEY_8 = 37,
    ND_KEY_9 = 38,
    ND_KEY_0 = 39,

    ND_KEY_RETURN = 40,
    ND_KEY_ESCAPE = 41,
    ND_KEY_BACKSPACE = 42,
    ND_KEY_TAB = 43,
    ND_KEY_SPACE = 44,

    ND_KEY_MINUS = 45,
    ND_KEY_EQUALS = 46,
    ND_KEY_LEFTBRACKET = 47,
    ND_KEY_RIGHTBRACKET = 48,
    ND_KEY_BACKSLASH = 49,
    ND_KEY_NONUSHASH = 50,
    ND_KEY_SEMICOLON = 51,
    ND_KEY_APOSTROPHE = 52,
    ND_KEY_GRAVE = 53,
    ND_KEY_COMMA = 54,
    ND_KEY_PERIOD = 55,
    ND_KEY_SLASH = 56,
    ND_KEY_CAPSLOCK = 57,

    ND_KEY_F1 = 58,
    ND_KEY_F2 = 59,
    ND_KEY_F3 = 60,
    ND_KEY_F4 = 61,
    ND_KEY_F5 = 62,
    ND_KEY_F6 = 63,
    ND_KEY_F7 = 64,
    ND_KEY_F8 = 65,
    ND_KEY_F9 = 66,
    ND_KEY_F10 = 67,
    ND_KEY_F11 = 68,
    ND_KEY_F12 = 69,

    ND_KEY_PRINTSCREEN = 70,
    ND_KEY_SCROLLLOCK = 71,
    ND_KEY_PAUSE = 72,
    ND_KEY_INSERT = 73,
    ND_KEY_HOME = 74,
    ND_KEY_PAGEUP = 75,
    ND_KEY_DELETE = 76,
    ND_KEY_END = 77,
    ND_KEY_PAGEDOWN = 78,
    ND_KEY_RIGHT = 79,
    ND_KEY_LEFT = 80,
    ND_KEY_DOWN = 81,
    ND_KEY_UP = 82,

    ND_KEY_NUMLOCKCLEAR = 83,
    ND_KEY_KP_DIVIDE = 84,
    ND_KEY_KP_MULTIPLY = 85,
    ND_KEY_KP_MINUS = 86,
    ND_KEY_KP_PLUS = 87,
    ND_KEY_KP_ENTER = 88,
    ND_KEY_KP_1 = 89,
    ND_KEY_KP_2 = 90,
    ND_KEY_KP_3 = 91,
    ND_KEY_KP_4 = 92,
    ND_KEY_KP_5 = 93,
    ND_KEY_KP_6 = 94,
    ND_KEY_KP_7 = 95,
    ND_KEY_KP_8 = 96,
    ND_KEY_KP_9 = 97,
    ND_KEY_KP_0 = 98,
    ND_KEY_KP_PERIOD = 99,

    ND_KEY_NONUSBACKSLASH = 100,
    ND_KEY_APPLICATION = 101,
    ND_KEY_POWER = 102,
    ND_KEY_KP_EQUALS = 103,

    ND_KEY_F13 = 104,
    ND_KEY_F14 = 105,
    ND_KEY_F15 = 106,
    ND_KEY_F16 = 107,
    ND_KEY_F17 = 108,
    ND_KEY_F18 = 109,
    ND_KEY_F19 = 110,
    ND_KEY_F20 = 111,

    ND_KEY_MUTE = 127,
    ND_KEY_VOLUMEUP = 128,
    ND_KEY_VOLUMEDOWN = 129,

    ND_KEY_LCTRL = 224,
    ND_KEY_LSHIFT = 225,
    ND_KEY_LALT = 226,
    ND_KEY_LGUI = 227,
    ND_KEY_RCTRL = 228,
    ND_KEY_RSHIFT = 229,
    ND_KEY_RALT = 230,
    ND_KEY_RGUI = 231,
};

// Map USB HID Usage (0..255) -> Linux evdev keycode (X11 keycode = evdev + 8)
inline constexpr uint16_t hid_to_linux_evdev(uint16_t hid) {
    // Values from Linux <linux/input-event-codes.h>
    constexpr std::array<uint16_t, 256> kTable = []() {
        std::array<uint16_t, 256> t{};
        t[ND_KEY_A] = 30; t[ND_KEY_B] = 48; t[ND_KEY_C] = 46; t[ND_KEY_D] = 32;
        t[ND_KEY_E] = 18; t[ND_KEY_F] = 33; t[ND_KEY_G] = 34; t[ND_KEY_H] = 35;
        t[ND_KEY_I] = 23; t[ND_KEY_J] = 36; t[ND_KEY_K] = 37; t[ND_KEY_L] = 38;
        t[ND_KEY_M] = 50; t[ND_KEY_N] = 49; t[ND_KEY_O] = 24; t[ND_KEY_P] = 25;
        t[ND_KEY_Q] = 16; t[ND_KEY_R] = 19; t[ND_KEY_S] = 31; t[ND_KEY_T] = 20;
        t[ND_KEY_U] = 22; t[ND_KEY_V] = 47; t[ND_KEY_W] = 17; t[ND_KEY_X] = 45;
        t[ND_KEY_Y] = 21; t[ND_KEY_Z] = 44;

        t[ND_KEY_1] = 2; t[ND_KEY_2] = 3; t[ND_KEY_3] = 4; t[ND_KEY_4] = 5;
        t[ND_KEY_5] = 6; t[ND_KEY_6] = 7; t[ND_KEY_7] = 8; t[ND_KEY_8] = 9;
        t[ND_KEY_9] = 10; t[ND_KEY_0] = 11;

        t[ND_KEY_RETURN] = 28;
        t[ND_KEY_ESCAPE] = 1;
        t[ND_KEY_BACKSPACE] = 14;
        t[ND_KEY_TAB] = 15;
        t[ND_KEY_SPACE] = 57;

        t[ND_KEY_MINUS] = 12;
        t[ND_KEY_EQUALS] = 13;
        t[ND_KEY_LEFTBRACKET] = 26;
        t[ND_KEY_RIGHTBRACKET] = 27;
        t[ND_KEY_BACKSLASH] = 43;
        t[ND_KEY_NONUSHASH] = 43;
        t[ND_KEY_SEMICOLON] = 39;
        t[ND_KEY_APOSTROPHE] = 40;
        t[ND_KEY_GRAVE] = 41;
        t[ND_KEY_COMMA] = 51;
        t[ND_KEY_PERIOD] = 52;
        t[ND_KEY_SLASH] = 53;
        t[ND_KEY_CAPSLOCK] = 58;

        t[ND_KEY_F1] = 59; t[ND_KEY_F2] = 60; t[ND_KEY_F3] = 61; t[ND_KEY_F4] = 62;
        t[ND_KEY_F5] = 63; t[ND_KEY_F6] = 64; t[ND_KEY_F7] = 65; t[ND_KEY_F8] = 66;
        t[ND_KEY_F9] = 67; t[ND_KEY_F10] = 68; t[ND_KEY_F11] = 87; t[ND_KEY_F12] = 88;

        t[ND_KEY_PRINTSCREEN] = 99;
        t[ND_KEY_SCROLLLOCK] = 70;
        t[ND_KEY_PAUSE] = 119;
        t[ND_KEY_INSERT] = 110;
        t[ND_KEY_HOME] = 102;
        t[ND_KEY_PAGEUP] = 104;
        t[ND_KEY_DELETE] = 111;
        t[ND_KEY_END] = 107;
        t[ND_KEY_PAGEDOWN] = 109;
        t[ND_KEY_RIGHT] = 106;
        t[ND_KEY_LEFT] = 105;
        t[ND_KEY_DOWN] = 108;
        t[ND_KEY_UP] = 103;

        t[ND_KEY_NUMLOCKCLEAR] = 69;
        t[ND_KEY_KP_DIVIDE] = 98;
        t[ND_KEY_KP_MULTIPLY] = 55;
        t[ND_KEY_KP_MINUS] = 74;
        t[ND_KEY_KP_PLUS] = 78;
        t[ND_KEY_KP_ENTER] = 96;
        t[ND_KEY_KP_1] = 79; t[ND_KEY_KP_2] = 80; t[ND_KEY_KP_3] = 81;
        t[ND_KEY_KP_4] = 75; t[ND_KEY_KP_5] = 76; t[ND_KEY_KP_6] = 77;
        t[ND_KEY_KP_7] = 71; t[ND_KEY_KP_8] = 72; t[ND_KEY_KP_9] = 73;
        t[ND_KEY_KP_0] = 82; t[ND_KEY_KP_PERIOD] = 83;

        t[ND_KEY_NONUSBACKSLASH] = 86;
        t[ND_KEY_APPLICATION] = 127;
        t[ND_KEY_KP_EQUALS] = 117;

        t[ND_KEY_F13] = 183; t[ND_KEY_F14] = 184; t[ND_KEY_F15] = 185;
        t[ND_KEY_F16] = 186; t[ND_KEY_F17] = 187; t[ND_KEY_F18] = 188;
        t[ND_KEY_F19] = 189; t[ND_KEY_F20] = 190;

        t[ND_KEY_MUTE] = 113;
        t[ND_KEY_VOLUMEDOWN] = 114;
        t[ND_KEY_VOLUMEUP] = 115;

        t[ND_KEY_LCTRL] = 29;
        t[ND_KEY_LSHIFT] = 42;
        t[ND_KEY_LALT] = 56;
        t[ND_KEY_LGUI] = 125;
        t[ND_KEY_RCTRL] = 97;
        t[ND_KEY_RSHIFT] = 54;
        t[ND_KEY_RALT] = 100;
        t[ND_KEY_RGUI] = 126;
        return t;
    }();
    return (hid < kTable.size()) ? kTable[hid] : 0;
}

// Map macOS virtual keycode (HIToolbox kVK_*) -> USB HID Usage
inline constexpr uint16_t macos_vk_to_hid(uint16_t kvk) {
    constexpr std::array<uint16_t, 128> kTable = []() {
        std::array<uint16_t, 128> t{};
        t[0x00] = ND_KEY_A;
        t[0x01] = ND_KEY_S;
        t[0x02] = ND_KEY_D;
        t[0x03] = ND_KEY_F;
        t[0x04] = ND_KEY_H;
        t[0x05] = ND_KEY_G;
        t[0x06] = ND_KEY_Z;
        t[0x07] = ND_KEY_X;
        t[0x08] = ND_KEY_C;
        t[0x09] = ND_KEY_V;
        t[0x0A] = ND_KEY_NONUSBACKSLASH; // ISO Section key
        t[0x0B] = ND_KEY_B;
        t[0x0C] = ND_KEY_Q;
        t[0x0D] = ND_KEY_W;
        t[0x0E] = ND_KEY_E;
        t[0x0F] = ND_KEY_R;
        t[0x10] = ND_KEY_Y;
        t[0x11] = ND_KEY_T;
        t[0x12] = ND_KEY_1;
        t[0x13] = ND_KEY_2;
        t[0x14] = ND_KEY_3;
        t[0x15] = ND_KEY_4;
        t[0x16] = ND_KEY_6;
        t[0x17] = ND_KEY_5;
        t[0x18] = ND_KEY_EQUALS;
        t[0x19] = ND_KEY_9;
        t[0x1A] = ND_KEY_7;
        t[0x1B] = ND_KEY_MINUS;
        t[0x1C] = ND_KEY_8;
        t[0x1D] = ND_KEY_0;
        t[0x1E] = ND_KEY_RIGHTBRACKET;
        t[0x1F] = ND_KEY_O;
        t[0x20] = ND_KEY_U;
        t[0x21] = ND_KEY_LEFTBRACKET;
        t[0x22] = ND_KEY_I;
        t[0x23] = ND_KEY_P;
        t[0x24] = ND_KEY_RETURN;
        t[0x25] = ND_KEY_L;
        t[0x26] = ND_KEY_J;
        t[0x27] = ND_KEY_APOSTROPHE;
        t[0x28] = ND_KEY_K;
        t[0x29] = ND_KEY_SEMICOLON;
        t[0x2A] = ND_KEY_BACKSLASH;
        t[0x2B] = ND_KEY_COMMA;
        t[0x2C] = ND_KEY_SLASH;
        t[0x2D] = ND_KEY_N;
        t[0x2E] = ND_KEY_M;
        t[0x2F] = ND_KEY_PERIOD;
        t[0x30] = ND_KEY_TAB;
        t[0x31] = ND_KEY_SPACE;
        t[0x32] = ND_KEY_GRAVE;
        t[0x33] = ND_KEY_BACKSPACE;
        t[0x35] = ND_KEY_ESCAPE;
        t[0x36] = ND_KEY_RGUI;
        t[0x37] = ND_KEY_LGUI;
        t[0x38] = ND_KEY_LSHIFT;
        t[0x39] = ND_KEY_CAPSLOCK;
        t[0x3A] = ND_KEY_LALT;
        t[0x3B] = ND_KEY_LCTRL;
        t[0x3C] = ND_KEY_RSHIFT;
        t[0x3D] = ND_KEY_RALT;
        t[0x3E] = ND_KEY_RCTRL;
        t[0x3F] = ND_KEY_UNKNOWN; // Fn
        t[0x40] = ND_KEY_F17;
        t[0x41] = ND_KEY_KP_PERIOD;
        t[0x43] = ND_KEY_KP_MULTIPLY;
        t[0x45] = ND_KEY_KP_PLUS;
        t[0x47] = ND_KEY_NUMLOCKCLEAR;
        t[0x48] = ND_KEY_VOLUMEUP;
        t[0x49] = ND_KEY_VOLUMEDOWN;
        t[0x4A] = ND_KEY_MUTE;
        t[0x4B] = ND_KEY_KP_DIVIDE;
        t[0x4C] = ND_KEY_KP_ENTER;
        t[0x4E] = ND_KEY_KP_MINUS;
        t[0x4F] = ND_KEY_F18;
        t[0x50] = ND_KEY_F19;
        t[0x51] = ND_KEY_KP_EQUALS;
        t[0x52] = ND_KEY_KP_0;
        t[0x53] = ND_KEY_KP_1;
        t[0x54] = ND_KEY_KP_2;
        t[0x55] = ND_KEY_KP_3;
        t[0x56] = ND_KEY_KP_4;
        t[0x57] = ND_KEY_KP_5;
        t[0x58] = ND_KEY_KP_6;
        t[0x59] = ND_KEY_KP_7;
        t[0x5A] = ND_KEY_F20;
        t[0x5B] = ND_KEY_KP_8;
        t[0x5C] = ND_KEY_KP_9;
        t[0x60] = ND_KEY_F5;
        t[0x61] = ND_KEY_F6;
        t[0x62] = ND_KEY_F7;
        t[0x63] = ND_KEY_F3;
        t[0x64] = ND_KEY_F8;
        t[0x65] = ND_KEY_F9;
        t[0x67] = ND_KEY_F11;
        t[0x69] = ND_KEY_F13;
        t[0x6A] = ND_KEY_F16;
        t[0x6B] = ND_KEY_F14;
        t[0x6D] = ND_KEY_F10;
        t[0x6F] = ND_KEY_F12;
        t[0x71] = ND_KEY_F15;
        t[0x72] = ND_KEY_INSERT; // Help
        t[0x73] = ND_KEY_HOME;
        t[0x74] = ND_KEY_PAGEUP;
        t[0x75] = ND_KEY_DELETE;
        t[0x76] = ND_KEY_F4;
        t[0x77] = ND_KEY_END;
        t[0x78] = ND_KEY_F2;
        t[0x79] = ND_KEY_PAGEDOWN;
        t[0x7A] = ND_KEY_F1;
        t[0x7B] = ND_KEY_LEFT;
        t[0x7C] = ND_KEY_RIGHT;
        t[0x7D] = ND_KEY_DOWN;
        t[0x7E] = ND_KEY_UP;
        return t;
    }();
    return (kvk < kTable.size()) ? kTable[kvk] : static_cast<uint16_t>(ND_KEY_UNKNOWN);
}

// Map USB HID Usage -> macOS CGKeyCode (returns 0xFFFF if unmapped)
inline constexpr uint16_t hid_to_macos_vk(uint16_t hid) {
    constexpr std::array<uint16_t, 256> kTable = []() {
        std::array<uint16_t, 256> t{};
        for (auto& v : t) v = 0xFFFF;
        for (uint16_t vk = 0; vk < 128; ++vk) {
            uint16_t h = macos_vk_to_hid(vk);
            if (h != ND_KEY_UNKNOWN && h < t.size()) {
                t[h] = vk;
            }
        }
        return t;
    }();
    return (hid < kTable.size()) ? kTable[hid] : 0xFFFF;
}

} // namespace novadesk
