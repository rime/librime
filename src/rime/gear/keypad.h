//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_GEAR_KEYPAD_H_
#define RIME_GEAR_KEYPAD_H_

#include <rime/key_table.h>

namespace rime {

inline char KeypadToChar(int ch) {
  if (ch == XK_KP_Space)
    return ' ';
  if (ch == XK_KP_Equal)
    return '=';
  // X11 keypad operators and digits follow ASCII order from '*' to '9'.
  if (ch >= XK_KP_Multiply && ch <= XK_KP_9)
    return static_cast<char>('*' + (ch - XK_KP_Multiply));
  return 0;
}

}  // namespace rime

#endif  // RIME_GEAR_KEYPAD_H_
