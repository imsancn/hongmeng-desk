// SPDX-License-Identifier: AGPL-3.0-only
//! Translate only desktop keyboard and pointer messages into enumerated API 23 events.
//! Unrecognized keys, OS power actions and unbounded strings are never forwarded.
use crate::wire::message::{self as m, ControlKey as K};
use std::{collections::VecDeque, sync::OnceLock, time::Instant};

const MOVE: i32 = 1;
const DOWN: i32 = 2;
const UP: i32 = 3;
const WHEEL: i32 = 4;
const KEY_DOWN: i32 = 5;
const KEY_UP: i32 = 6;
const SHIFT: i32 = 2047;
const CTRL: i32 = 2072;
const ALT: i32 = 2045;
const META: i32 = 2076;
const LIMIT: usize = 128;

// A desktop client without a shape falls back to a small dot. Give it an
// outlined arrow whose tip is the actual click location. No position is sent:
// the controller's window system moves this cursor without waiting for video.
pub(crate) fn desktop_cursor() -> m::CursorData {
    const ARROW: &[&[u8]] = &[
        b"#",
        b"##",
        b"#W#",
        b"#WW#",
        b"#WWW#",
        b"#WWWW#",
        b"#WWWWW#",
        b"#WWWWWW#",
        b"#WWWWWWW#",
        b"#WWWWWWWW#",
        b"#WWWWWWWWW#",
        b"#WWWWWWWWWW#",
        b"#WWWWWWWWWWW#",
        b"#WWWWWWWWWWWW#",
        b"#WWWWWWWWWWWWW#",
        b"#WWWWWWWWWWWWWW#",
        b"#WWWWWWWWW######",
        b"#WWWWW#WWW#",
        b"#WWWW##WWWW#",
        b"#WWW#  #WWW#",
        b"#WW#   #WWWW#",
        b"#W#     #WWW#",
        b"##      #WWWW#",
        b"#        #WWW#",
        b"         #WW##",
        b"          ##",
    ];
    static COLORS: OnceLock<bytes::Bytes> = OnceLock::new();
    let colors = COLORS.get_or_init(|| {
        use ruzstd::encoding::{compress_to_vec, CompressionLevel};
        let mut rgba = [0u8; 32 * 32 * 4];
        for (y, row) in ARROW.iter().enumerate() {
            for (x, px) in row.iter().enumerate() {
                if *px == b' ' {
                    continue;
                }
                let i = ((y + 2) * 32 + x + 2) * 4;
                let c = if *px == b'W' { 255 } else { 17 };
                rgba[i..i + 4].copy_from_slice(&[c, c, c, 255]);
            }
        }
        compress_to_vec(&rgba[..], CompressionLevel::Fastest).into()
    });
    m::CursorData {
        // RustDesk 1.5: low 53 bits of XXH3(width, height, hotx, hoty as LE i32, RGBA).
        id: 4_147_395_825_721_298,
        hotx: 2,
        hoty: 2,
        width: 32,
        height: 32,
        colors: colors.clone(),
        ..Default::default()
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(C)]
pub struct Event {
    pub kind: i32,
    pub code: i32,
    pub x: i32,
    pub y: i32,
}

pub(crate) struct QueuedEvent {
    pub event: Event,
    pub arrived: Instant,
    pub merged: u32,
}

#[derive(Default)]
pub struct Input {
    pub enabled: bool,
    pub overflow: bool,
    queue: VecDeque<QueuedEvent>,
    position: Option<(i32, i32)>,
    buttons: i32,
    held: Vec<i32>,
}

impl Input {
    pub fn set_enabled(&mut self, enabled: bool) {
        if self.enabled == enabled {
            return;
        }
        self.enabled = enabled;
        self.overflow = false;
        self.queue.clear();
        self.held.clear();
        self.position = None;
        self.buttons = 0;
    }

    #[cfg(test)]
    pub fn pop(&mut self) -> Option<Event> {
        self.pop_timed().map(|item| item.event)
    }

    pub fn is_empty(&self) -> bool {
        !self.enabled || self.queue.is_empty()
    }

    pub fn pop_timed(&mut self) -> Option<QueuedEvent> {
        if self.enabled {
            self.queue.pop_front()
        } else {
            None
        }
    }

    fn push(&mut self, ev: Event) {
        if !self.enabled {
            return;
        }
        let arrived = Instant::now();
        // Never wait to form a batch. Only replace undelivered positions within
        // the same gesture, keeping both the latest sample and its arrival time.
        if ev.kind == MOVE {
            if let Some(last) = self.queue.back_mut() {
                if last.event.kind == MOVE && last.event.code == ev.code {
                    last.event = ev;
                    last.arrived = arrived;
                    last.merged = last.merged.saturating_add(1);
                    return;
                }
            }
        }
        if self.queue.len() < LIMIT {
            self.queue.push_back(QueuedEvent {
                event: ev,
                arrived,
                merged: 0,
            });
        } else {
            // Never discard only the UP half of a gesture. The platform pump will
            // release everything already applied, then require a new local grant.
            self.set_enabled(false);
            self.overflow = true;
        }
    }

    pub fn mouse(&mut self, ev: m::MouseEvent, width: i32, height: i32) {
        if !self.enabled || ev.mask < 0 {
            return;
        }
        let action = ev.mask & 7;
        let button = ev.mask >> 3;
        let pos = (ev.x, ev.y);
        let inside = (0..width).contains(&ev.x) && (0..height).contains(&ev.y);
        match action {
            0 => {
                if !inside {
                    self.position = None;
                    return;
                }
                self.position = Some(pos);
                self.push(Event {
                    kind: MOVE,
                    code: self.buttons,
                    x: ev.x,
                    y: ev.y,
                });
            }
            1 | 2 if matches!(button, 1 | 2 | 4) => {
                let down = action == 1;
                if (self.buttons & button != 0) == down {
                    return;
                }
                // RustDesk omits coordinates on a stationary button event.
                let pos = if pos == (0, 0) {
                    self.position
                } else if inside {
                    Some(pos)
                } else {
                    None
                };
                if down && pos.is_none() {
                    return;
                }
                if let Some(p) = pos {
                    self.position = Some(p);
                }
                // A release outside the display uses the last position in the native pump.
                let (x, y) = pos.unwrap_or((-1, -1));
                self.buttons ^= button;
                self.push(Event {
                    kind: if down { DOWN } else { UP },
                    code: button,
                    x,
                    y,
                });
            }
            3 | 4 => {
                let x = -ev.x.clamp(-20, 20);
                let y = -ev.y.clamp(-20, 20);
                if x != 0 || y != 0 {
                    self.push(Event {
                        kind: WHEEL,
                        code: 0,
                        x,
                        y,
                    });
                }
            }
            _ => {}
        }
    }

    fn key_action(&mut self, code: i32, down: bool) {
        if !self.enabled {
            return;
        }
        if down {
            if !self.held.contains(&code) {
                self.held.push(code);
            }
        } else if let Some(index) = self.held.iter().position(|k| *k == code) {
            self.held.swap_remove(index);
        } else {
            return;
        }
        self.push(Event {
            kind: if down { KEY_DOWN } else { KEY_UP },
            code,
            x: 0,
            y: 0,
        });
    }

    fn stroke(&mut self, code: i32, down: bool, press: bool, mods: &[i32]) {
        if !down && !press {
            self.key_action(code, false);
            return;
        }
        let mut synthetic = Vec::with_capacity(4);
        for &modifier in mods {
            if !same_modifier(code, modifier)
                && !self.held.iter().any(|&k| same_modifier(k, modifier))
            {
                self.key_action(modifier, true);
                synthetic.push(modifier);
            }
        }
        self.key_action(code, true);
        if press {
            self.key_action(code, false);
        }
        for &modifier in synthetic.iter().rev() {
            self.key_action(modifier, false);
        }
    }

    pub fn key(&mut self, ev: m::KeyEvent) {
        use m::key_event::Union::*;
        if !self.enabled || ev.modifiers.len() > 10 {
            return;
        }
        let mut mods = Vec::with_capacity(4);
        for modifier in &ev.modifiers {
            match modifier.enum_value() {
                Ok(K::Shift | K::RShift) => mods.push(SHIFT),
                Ok(K::Control | K::RControl) => mods.push(CTRL),
                Ok(K::Alt | K::RAlt | K::Option) => mods.push(ALT),
                Ok(K::Meta | K::RWin) => mods.push(META),
                Ok(K::CapsLock | K::NumLock | K::Scroll) => {}
                _ => return,
            }
        }
        let mapped = match ev.union {
            Some(ControlKey(k)) => k.enum_value().ok().and_then(control).map(|c| (c, false)),
            // We advertise Linux so even Android/iOS controllers convert HID usages
            // to X11 codes before sending them. Never guess across overlapping tables.
            Some(Chr(c)) => match ev.mode.enum_value() {
                Ok(m::KeyboardMode::Legacy) => char::from_u32(c & 0xffff).and_then(ascii),
                Ok(m::KeyboardMode::Map | m::KeyboardMode::Translate | m::KeyboardMode::Auto) => {
                    x11(c & 0xffff).map(|v| (v, false))
                }
                Err(_) => None,
            },
            Some(Unicode(c)) if ev.down || ev.press => {
                if let Some((code, shift)) = char::from_u32(c).and_then(ascii) {
                    if shift {
                        mods.push(SHIFT);
                    }
                    self.stroke(code, true, true, &mods);
                }
                return;
            }
            Some(Seq(s)) if (ev.down || ev.press) && s.len() <= 24 && mods.is_empty() => {
                // Reject a whole mixed-language sequence instead of typing a partial command.
                if !s.chars().all(|ch| ascii(ch).is_some()) {
                    return;
                }
                for (key, shift) in s.chars().filter_map(ascii) {
                    self.stroke(key, true, true, if shift { &[SHIFT] } else { &[] });
                }
                return;
            }
            _ => None,
        };
        if let Some((code, shift)) = mapped {
            if shift && !mods.contains(&SHIFT) {
                mods.push(SHIFT);
            }
            self.stroke(code, ev.down, ev.press, &mods);
        }
    }
}

fn same_modifier(a: i32, b: i32) -> bool {
    a == b
        || matches!(
            (a, b),
            (2048, SHIFT) | (2073, CTRL) | (2046, ALT) | (2077, META)
        )
}

// SDK constants from multimodalinput/oh_key_code.h. Deliberately leave out
// Sleep, Power, LockScreen, CtrlAltDel, and device/service keys.
fn control(key: K) -> Option<i32> {
    use K::*;
    Some(match key {
        Alt | Option => ALT,
        RAlt => 2046,
        Shift => SHIFT,
        RShift => 2048,
        Control => CTRL,
        RControl => 2073,
        Meta => META,
        RWin => 2077,
        Backspace => 2055,
        Delete => 2071,
        Escape => 2070,
        Return => 2054,
        Tab => 2049,
        Space => 2050,
        Insert => 2083,
        Home => 2081,
        End => 2082,
        LeftArrow => 2014,
        RightArrow => 2015,
        UpArrow => 2012,
        DownArrow => 2013,
        PageUp => 2068,
        PageDown => 2069,
        CapsLock => 2074,
        NumLock => 2102,
        F1 => 2090,
        F2 => 2091,
        F3 => 2092,
        F4 => 2093,
        F5 => 2094,
        F6 => 2095,
        F7 => 2096,
        F8 => 2097,
        F9 => 2098,
        F10 => 2099,
        F11 => 2100,
        F12 => 2101,
        Numpad0 | Numpad1 | Numpad2 | Numpad3 | Numpad4 | Numpad5 | Numpad6 | Numpad7 | Numpad8
        | Numpad9 => 2103 + (key as i32 - Numpad0 as i32),
        Divide => 2113,
        Multiply => 2114,
        Subtract => 2115,
        Add => 2116,
        Decimal => 2117,
        NumpadEnter => 2119,
        Equals => 2120,
        _ => return None,
    })
}

fn letter(ch: u8) -> i32 {
    2017 + (ch - b'a') as i32
}

fn ascii(ch: char) -> Option<(i32, bool)> {
    if ch.is_ascii_alphabetic() {
        return Some((
            letter(ch.to_ascii_lowercase() as u8),
            ch.is_ascii_uppercase(),
        ));
    }
    match ch {
        '\n' | '\r' => return Some((2054, false)),
        '\t' => return Some((2049, false)),
        ' ' => return Some((2050, false)),
        _ => {}
    }
    const KEYS: [i32; 21] = [
        2000, 2001, 2002, 2003, 2004, 2005, 2006, 2007, 2008, 2009, 2056, 2057, 2058, 2059, 2060,
        2061, 2062, 2063, 2043, 2044, 2064,
    ];
    let plain = "0123456789\x60-=[]\\;',./";
    let shifted = ")!@#$%^&*(~_+{}|:\"<>?";
    plain
        .find(ch)
        .map(|i| (KEYS[i], false))
        .or_else(|| shifted.find(ch).map(|i| (KEYS[i], true)))
}

// Desktop peers use X11 keycodes (evdev + 8) for a Linux-mapped peer.
fn x11(key: u32) -> Option<i32> {
    Some(match key {
        9 => 2070,
        10..=18 => 2000 + key as i32 - 9,
        19 => 2000,
        20 => 2057,
        21 => 2058,
        22 => 2055,
        23 => 2049,
        24..=33 => letter(b"qwertyuiop"[(key - 24) as usize]),
        34 => 2059,
        35 => 2060,
        36 => 2054,
        37 => CTRL,
        38..=46 => letter(b"asdfghjkl"[(key - 38) as usize]),
        47 => 2062,
        48 => 2063,
        49 => 2056,
        50 => SHIFT,
        51 => 2061,
        52..=58 => letter(b"zxcvbnm"[(key - 52) as usize]),
        59 => 2043,
        60 => 2044,
        61 => 2064,
        62 => 2048,
        63 => 2114,
        64 => ALT,
        65 => 2050,
        66 => 2074,
        67..=76 => 2090 + key as i32 - 67,
        77 => 2102,
        79..=91 => [
            2110, 2111, 2112, 2115, 2107, 2108, 2109, 2116, 2104, 2105, 2106, 2103, 2117,
        ][(key - 79) as usize],
        95 => 2100,
        96 => 2101,
        104 => 2119,
        105 => 2073,
        106 => 2113,
        108 => 2046,
        110 => 2081,
        111 => 2012,
        112 => 2068,
        113 => 2014,
        114 => 2015,
        115 => 2082,
        116 => 2013,
        117 => 2069,
        118 => 2083,
        119 => 2071,
        133 => META,
        134 => 2077,
        _ => return None,
    })
}
