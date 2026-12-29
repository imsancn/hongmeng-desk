// SPDX-License-Identifier: AGPL-3.0-only
// OpenHarmony API 23 KeyCode / MouseButton mapping to RustDesk 1.5.5 protobuf input enums.

export interface MappedKey {
  isControl: boolean
  code: number
}

export function modifierMask(ev: KeyEvent): number {
  let mask = 0
  if (ev.getModifierKeyState !== undefined) {
    try {
      if (ev.getModifierKeyState(['Shift'])) { mask |= 1 }
      if (ev.getModifierKeyState(['Ctrl'])) { mask |= 2 }
      if (ev.getModifierKeyState(['Alt'])) { mask |= 4 }
    } catch {
      // Ignore if modifier query is unsupported on this runtime.
    }
  }
  return mask
}

export function mouseButtonBit(btn: MouseButton): number {
  if (btn === MouseButton.Left) { return 1 }
  if (btn === MouseButton.Right) { return 2 }
  if (btn === MouseButton.Middle) { return 4 }
  if (btn === MouseButton.Back) { return 8 }
  if (btn === MouseButton.Forward) { return 16 }
  return 0
}

export function mapKeyCode(keyCode: number, shift: boolean): MappedKey | undefined {
  // Digits 0..9 (KEYCODE_0=2000..2009)
  if (keyCode >= 2000 && keyCode <= 2009) {
    const d = keyCode - 2000
    const shifted: string = ')!@#$%^&*('
    return { isControl: false, code: shift ? shifted.charCodeAt(d) : (48 + d) }
  }
  // Numpad 0..9 (KEYCODE_NUMPAD_0=2103..2112)
  if (keyCode >= 2103 && keyCode <= 2112) {
    return { isControl: false, code: 48 + (keyCode - 2103) }
  }
  // Letters A..Z (KEYCODE_A=2017..2042)
  if (keyCode >= 2017 && keyCode <= 2042) {
    const base = shift ? 65 : 97
    return { isControl: false, code: base + (keyCode - 2017) }
  }
  // Function keys F1..F12 (KEYCODE_F1=2090..2101) -> ControlKey F1..F12
  if (keyCode >= 2090 && keyCode <= 2101) {
    const fMap: number[] = [9, 13, 14, 15, 16, 17, 18, 19, 20, 10, 11, 12]
    return { isControl: true, code: fMap[keyCode - 2090] }
  }

  switch (keyCode) {
    case 2012: return { isControl: true, code: 32 } // UpArrow
    case 2013: return { isControl: true, code: 6 }  // DownArrow
    case 2014: return { isControl: true, code: 22 } // LeftArrow
    case 2015: return { isControl: true, code: 28 } // RightArrow
    case 2043: return { isControl: false, code: shift ? 60 : 44 } // , <
    case 2044: return { isControl: false, code: shift ? 62 : 46 } // . >
    case 2045: return { isControl: true, code: 1 }  // Alt
    case 2046: return { isControl: true, code: 75 } // RAlt
    case 2047: return { isControl: true, code: 29 } // Shift
    case 2048: return { isControl: true, code: 73 } // RShift
    case 2049: return { isControl: true, code: 31 } // Tab
    case 2050: return { isControl: true, code: 30 } // Space
    case 2054: return { isControl: true, code: 27 } // Return
    case 2055: return { isControl: true, code: 2 }  // Backspace
    case 2056: return { isControl: false, code: shift ? 126 : 96 } // ` ~
    case 2057: return { isControl: false, code: shift ? 95 : 45 }  // - _
    case 2058: return { isControl: false, code: shift ? 43 : 61 }  // = +
    case 2059: return { isControl: false, code: shift ? 123 : 91 } // [ {
    case 2060: return { isControl: false, code: shift ? 125 : 93 } // ] }
    case 2061: return { isControl: false, code: shift ? 124 : 92 } // \ |
    case 2062: return { isControl: false, code: shift ? 58 : 59 }  // ; :
    case 2063: return { isControl: false, code: shift ? 34 : 39 }  // ' "
    case 2064: return { isControl: false, code: shift ? 63 : 47 }  // / ?
    case 2068: return { isControl: true, code: 26 } // PageUp
    case 2069: return { isControl: true, code: 25 } // PageDown
    case 2070: return { isControl: true, code: 8 }  // Escape
    case 2071: return { isControl: true, code: 5 }  // Delete
    case 2072: return { isControl: true, code: 4 }  // Control
    case 2073: return { isControl: true, code: 74 } // RControl
    case 2074: return { isControl: true, code: 3 }  // CapsLock
    case 2076: return { isControl: true, code: 23 } // Meta
    case 2077: return { isControl: true, code: 64 } // RWin
    case 2081: return { isControl: true, code: 21 } // Home
    case 2082: return { isControl: true, code: 7 }  // End
    case 2083: return { isControl: true, code: 58 } // Insert
    case 2102: return { isControl: true, code: 63 } // NumLock
    case 2119: return { isControl: true, code: 72 } // NumpadEnter
    default: return undefined
  }
}
