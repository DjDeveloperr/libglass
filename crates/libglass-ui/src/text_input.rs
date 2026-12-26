//! Native single-line text input controller with full selection, word navigation,
//! clipboard copy/cut/paste (`wl-copy`/`wl-paste`), and blinking caret state.

use std::io::Write;
use std::process::{Command, Stdio};
use std::time::Instant;

#[derive(Debug, Clone)]
pub struct TextInput {
    pub text: String,
    pub cursor: usize,
    pub selection_anchor: Option<usize>,
    pub cursor_blink: Instant,
}

impl Default for TextInput {
    fn default() -> Self {
        Self::new()
    }
}

impl TextInput {
    pub fn new() -> Self {
        Self {
            text: String::new(),
            cursor: 0,
            selection_anchor: None,
            cursor_blink: Instant::now(),
        }
    }

    pub fn with_text(text: impl Into<String>) -> Self {
        let text = text.into();
        let cursor = text.len();
        Self {
            text,
            cursor,
            selection_anchor: None,
            cursor_blink: Instant::now(),
        }
    }

    pub fn set_text(&mut self, text: impl Into<String>) {
        self.text = text.into();
        self.cursor = self.text.len();
        self.selection_anchor = None;
        self.cursor_blink = Instant::now();
    }

    pub fn clear(&mut self) {
        self.text.clear();
        self.cursor = 0;
        self.selection_anchor = None;
        self.cursor_blink = Instant::now();
    }

    pub fn selection_range(&self) -> Option<(usize, usize)> {
        let anchor = self.selection_anchor?;
        if anchor == self.cursor {
            None
        } else if anchor < self.cursor {
            Some((anchor, self.cursor))
        } else {
            Some((self.cursor, anchor))
        }
    }

    pub fn selected_text(&self) -> Option<&str> {
        let (a, b) = self.selection_range()?;
        self.text.get(a..b)
    }

    pub fn select_all(&mut self) {
        if self.text.is_empty() {
            self.selection_anchor = None;
            self.cursor = 0;
        } else {
            self.selection_anchor = Some(0);
            self.cursor = self.text.len();
        }
        self.cursor_blink = Instant::now();
    }

    pub fn clear_selection(&mut self) {
        self.selection_anchor = None;
    }

    pub fn delete_selection(&mut self) -> bool {
        if let Some((a, b)) = self.selection_range() {
            self.text.drain(a..b);
            self.cursor = a;
            self.selection_anchor = None;
            self.cursor_blink = Instant::now();
            true
        } else {
            self.selection_anchor = None;
            false
        }
    }

    pub fn insert_str(&mut self, s: &str) -> bool {
        let clean: String = s.chars().filter(|c| !c.is_control()).collect();
        if clean.is_empty() {
            return false;
        }
        self.delete_selection();
        self.cursor = self.cursor.min(self.text.len());
        self.text.insert_str(self.cursor, &clean);
        self.cursor += clean.len();
        self.cursor_blink = Instant::now();
        true
    }

    pub fn insert_char(&mut self, c: char) -> bool {
        if c.is_control() {
            return false;
        }
        self.delete_selection();
        self.cursor = self.cursor.min(self.text.len());
        self.text.insert(self.cursor, c);
        self.cursor += c.len_utf8();
        self.cursor_blink = Instant::now();
        true
    }

    pub fn backspace(&mut self, word: bool) -> bool {
        if self.delete_selection() {
            return true;
        }
        if self.cursor == 0 {
            return false;
        }
        let prev = if word {
            prev_word_boundary(&self.text, self.cursor)
        } else {
            prev_char_boundary(&self.text, self.cursor)
        };
        self.text.drain(prev..self.cursor);
        self.cursor = prev;
        self.cursor_blink = Instant::now();
        true
    }

    pub fn delete(&mut self, word: bool) -> bool {
        if self.delete_selection() {
            return true;
        }
        if self.cursor >= self.text.len() {
            return false;
        }
        let next = if word {
            next_word_boundary(&self.text, self.cursor)
        } else {
            next_char_boundary(&self.text, self.cursor)
        };
        self.text.drain(self.cursor..next);
        self.cursor_blink = Instant::now();
        true
    }

    pub fn move_left(&mut self, shift: bool, word: bool) {
        if shift {
            if self.selection_anchor.is_none() {
                self.selection_anchor = Some(self.cursor);
            }
            self.cursor = if word {
                prev_word_boundary(&self.text, self.cursor)
            } else {
                prev_char_boundary(&self.text, self.cursor)
            };
        } else if let Some((a, _)) = self.selection_range() {
            self.cursor = a;
            self.selection_anchor = None;
        } else {
            self.selection_anchor = None;
            self.cursor = if word {
                prev_word_boundary(&self.text, self.cursor)
            } else {
                prev_char_boundary(&self.text, self.cursor)
            };
        }
        self.cursor_blink = Instant::now();
    }

    pub fn move_right(&mut self, shift: bool, word: bool) {
        if shift {
            if self.selection_anchor.is_none() {
                self.selection_anchor = Some(self.cursor);
            }
            self.cursor = if word {
                next_word_boundary(&self.text, self.cursor)
            } else {
                next_char_boundary(&self.text, self.cursor)
            };
        } else if let Some((_, b)) = self.selection_range() {
            self.cursor = b;
            self.selection_anchor = None;
        } else {
            self.selection_anchor = None;
            self.cursor = if word {
                next_word_boundary(&self.text, self.cursor)
            } else {
                next_char_boundary(&self.text, self.cursor)
            };
        }
        self.cursor_blink = Instant::now();
    }

    pub fn move_home(&mut self, shift: bool) {
        if shift {
            if self.selection_anchor.is_none() {
                self.selection_anchor = Some(self.cursor);
            }
        } else {
            self.selection_anchor = None;
        }
        self.cursor = 0;
        self.cursor_blink = Instant::now();
    }

    pub fn move_end(&mut self, shift: bool) {
        if shift {
            if self.selection_anchor.is_none() {
                self.selection_anchor = Some(self.cursor);
            }
        } else {
            self.selection_anchor = None;
        }
        self.cursor = self.text.len();
        self.cursor_blink = Instant::now();
    }

    pub fn copy_to_clipboard(&self) -> bool {
        let Some(sel) = self.selected_text() else {
            return false;
        };
        wl_copy(sel)
    }

    pub fn cut_to_clipboard(&mut self) -> bool {
        let Some(sel) = self.selected_text().map(str::to_string) else {
            return false;
        };
        let _ = wl_copy(&sel);
        self.delete_selection()
    }

    pub fn paste_from_clipboard(&mut self) -> bool {
        let Some(clip) = wl_paste() else {
            return false;
        };
        self.insert_str(&clip)
    }

    pub fn cursor_visible(&self) -> bool {
        (self.cursor_blink.elapsed().as_millis() / 530) % 2 == 0
    }
}

pub fn prev_char_boundary(s: &str, idx: usize) -> usize {
    let mut i = idx.min(s.len());
    while i > 0 {
        i -= 1;
        if s.is_char_boundary(i) {
            return i;
        }
    }
    0
}

pub fn next_char_boundary(s: &str, idx: usize) -> usize {
    let mut i = idx.min(s.len());
    while i < s.len() {
        i += 1;
        if s.is_char_boundary(i) {
            return i;
        }
    }
    s.len()
}

pub fn prev_word_boundary(s: &str, idx: usize) -> usize {
    let mut i = idx.min(s.len());
    while i > 0 {
        let p = prev_char_boundary(s, i);
        let ch = s[p..i].chars().next().unwrap_or(' ');
        if !ch.is_whitespace() {
            break;
        }
        i = p;
    }
    while i > 0 {
        let p = prev_char_boundary(s, i);
        let ch = s[p..i].chars().next().unwrap_or(' ');
        if ch.is_whitespace() {
            break;
        }
        i = p;
    }
    i
}

pub fn next_word_boundary(s: &str, idx: usize) -> usize {
    let mut i = idx.min(s.len());
    while i < s.len() {
        let n = next_char_boundary(s, i);
        let ch = s[i..n].chars().next().unwrap_or(' ');
        if !ch.is_whitespace() {
            break;
        }
        i = n;
    }
    while i < s.len() {
        let n = next_char_boundary(s, i);
        let ch = s[i..n].chars().next().unwrap_or(' ');
        if ch.is_whitespace() {
            break;
        }
        i = n;
    }
    i
}

pub fn wl_copy(text: &str) -> bool {
    if let Ok(mut child) = Command::new("wl-copy").stdin(Stdio::piped()).spawn() {
        if let Some(mut stdin) = child.stdin.take() {
            let _ = stdin.write_all(text.as_bytes());
        }
        let _ = child.wait();
        return true;
    }
    false
}

pub fn wl_paste() -> Option<String> {
    let out = Command::new("wl-paste")
        .arg("--no-newline")
        .output()
        .ok()?;
    if !out.status.success() {
        return None;
    }
    Some(String::from_utf8_lossy(&out.stdout).into_owned())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn selection_and_word_navigation() {
        let mut input = TextInput::with_text("hello liquid glass");
        input.select_all();
        assert_eq!(input.selected_text(), Some("hello liquid glass"));
        input.insert_str("hi world");
        assert_eq!(input.text, "hi world");
        assert!(input.selection_range().is_none());

        input.move_left(true, true);
        assert_eq!(input.selected_text(), Some("world"));
        assert!(input.backspace(false));
        assert_eq!(input.text, "hi ");

        input.move_home(true);
        assert_eq!(input.selected_text(), Some("hi "));
        input.move_right(false, false);
        assert!(input.selection_range().is_none());
        assert_eq!(input.cursor, 3);
    }
}
