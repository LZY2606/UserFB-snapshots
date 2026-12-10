//! Replay a captured PTY stream through `vte::ansi::Processor`.
//!
//! Prints every `Handler` call, one per line. The capture can be fed one byte
//! per read, in fixed-size reads, or in pseudo-random read sizes, which makes
//! it easy to compare what a terminal would see for different read patterns:
//!
//! ```sh
//! cargo run --release --features ansi --example replay -- examples/captures/tui-sync.vte --bytewise > a.log
//! cargo run --release --features ansi --example replay -- examples/captures/tui-sync.vte --chunk 4096 > b.log
//! diff a.log b.log
//! ```
//!
//! `--bench N` skips the log and instead reports the CPU throughput of
//! processing the capture N times with a no-op handler.
use std::fmt;
use std::time::{Duration, Instant};

use vte::ansi::*;

#[derive(Default)]
struct Sync(Option<Instant>);

impl Timeout for Sync {
    fn set_timeout(&mut self, d: Duration) {
        self.0 = Some(Instant::now() + d);
    }

    fn clear_timeout(&mut self) {
        self.0 = None;
    }

    fn pending_timeout(&self) -> bool {
        self.0.is_some()
    }
}

/// Byte slice printed as length plus a short prefix.
struct Short<'a>(&'a [u8]);

impl fmt::Debug for Short<'_> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let n = self.0.len().min(24);
        write!(f, "{}b:{:?}", self.0.len(), String::from_utf8_lossy(&self.0[..n]))
    }
}

struct Log {
    out: Vec<String>,
}

impl Log {
    fn emit(&mut self, s: String) {
        self.out.push(s);
    }
}

impl Handler for Log {
    fn set_title(&mut self, a0: Option<String>) { self.emit(format!("set_title {:?}", a0)); }
    fn set_cursor_style(&mut self, a0: Option<CursorStyle>) { self.emit(format!("set_cursor_style {:?}", a0)); }
    fn set_cursor_shape(&mut self, a0: CursorShape) { self.emit(format!("set_cursor_shape {:?}", a0)); }
    fn input(&mut self, a0: char) { self.emit(format!("input {:?}", a0)); }
    fn goto(&mut self, a0: i32, a1: usize) { self.emit(format!("goto {:?} {:?}", a0, a1)); }
    fn goto_line(&mut self, a0: i32) { self.emit(format!("goto_line {:?}", a0)); }
    fn goto_col(&mut self, a0: usize) { self.emit(format!("goto_col {:?}", a0)); }
    fn insert_blank(&mut self, a0: usize) { self.emit(format!("insert_blank {:?}", a0)); }
    fn move_up(&mut self, a0: usize) { self.emit(format!("move_up {:?}", a0)); }
    fn move_down(&mut self, a0: usize) { self.emit(format!("move_down {:?}", a0)); }
    fn identify_terminal(&mut self, a0: Option<char>) { self.emit(format!("identify_terminal {:?}", a0)); }
    fn device_status(&mut self, a0: usize) { self.emit(format!("device_status {:?}", a0)); }
    fn move_forward(&mut self, a0: usize) { self.emit(format!("move_forward {:?}", a0)); }
    fn move_backward(&mut self, a0: usize) { self.emit(format!("move_backward {:?}", a0)); }
    fn move_down_and_cr(&mut self, a0: usize) { self.emit(format!("move_down_and_cr {:?}", a0)); }
    fn move_up_and_cr(&mut self, a0: usize) { self.emit(format!("move_up_and_cr {:?}", a0)); }
    fn put_tab(&mut self, a0: u16) { self.emit(format!("put_tab {:?}", a0)); }
    fn backspace(&mut self) { self.emit(format!("backspace")); }
    fn carriage_return(&mut self) { self.emit(format!("carriage_return")); }
    fn linefeed(&mut self) { self.emit(format!("linefeed")); }
    fn bell(&mut self) { self.emit(format!("bell")); }
    fn substitute(&mut self) { self.emit(format!("substitute")); }
    fn newline(&mut self) { self.emit(format!("newline")); }
    fn set_horizontal_tabstop(&mut self) { self.emit(format!("set_horizontal_tabstop")); }
    fn scroll_up(&mut self, a0: usize) { self.emit(format!("scroll_up {:?}", a0)); }
    fn scroll_down(&mut self, a0: usize) { self.emit(format!("scroll_down {:?}", a0)); }
    fn insert_blank_lines(&mut self, a0: usize) { self.emit(format!("insert_blank_lines {:?}", a0)); }
    fn delete_lines(&mut self, a0: usize) { self.emit(format!("delete_lines {:?}", a0)); }
    fn erase_chars(&mut self, a0: usize) { self.emit(format!("erase_chars {:?}", a0)); }
    fn delete_chars(&mut self, a0: usize) { self.emit(format!("delete_chars {:?}", a0)); }
    fn move_backward_tabs(&mut self, a0: u16) { self.emit(format!("move_backward_tabs {:?}", a0)); }
    fn move_forward_tabs(&mut self, a0: u16) { self.emit(format!("move_forward_tabs {:?}", a0)); }
    fn save_cursor_position(&mut self) { self.emit(format!("save_cursor_position")); }
    fn restore_cursor_position(&mut self) { self.emit(format!("restore_cursor_position")); }
    fn clear_line(&mut self, a0: LineClearMode) { self.emit(format!("clear_line {:?}", a0)); }
    fn clear_screen(&mut self, a0: ClearMode) { self.emit(format!("clear_screen {:?}", a0)); }
    fn clear_tabs(&mut self, a0: TabulationClearMode) { self.emit(format!("clear_tabs {:?}", a0)); }
    fn set_tabs(&mut self, a0: u16) { self.emit(format!("set_tabs {:?}", a0)); }
    fn reset_state(&mut self) { self.emit(format!("reset_state")); }
    fn reverse_index(&mut self) { self.emit(format!("reverse_index")); }
    fn terminal_attribute(&mut self, a0: Attr) { self.emit(format!("terminal_attribute {:?}", a0)); }
    fn set_mode(&mut self, a0: Mode) { self.emit(format!("set_mode {:?}", a0)); }
    fn unset_mode(&mut self, a0: Mode) { self.emit(format!("unset_mode {:?}", a0)); }
    fn report_mode(&mut self, a0: Mode) { self.emit(format!("report_mode {:?}", a0)); }
    fn set_private_mode(&mut self, a0: PrivateMode) { self.emit(format!("set_private_mode {:?}", a0)); }
    fn unset_private_mode(&mut self, a0: PrivateMode) { self.emit(format!("unset_private_mode {:?}", a0)); }
    fn report_private_mode(&mut self, a0: PrivateMode) { self.emit(format!("report_private_mode {:?}", a0)); }
    fn set_scrolling_region(&mut self, a0: usize, a1: Option<usize>) { self.emit(format!("set_scrolling_region {:?} {:?}", a0, a1)); }
    fn set_keypad_application_mode(&mut self) { self.emit(format!("set_keypad_application_mode")); }
    fn unset_keypad_application_mode(&mut self) { self.emit(format!("unset_keypad_application_mode")); }
    fn set_active_charset(&mut self, a0: CharsetIndex) { self.emit(format!("set_active_charset {:?}", a0)); }
    fn configure_charset(&mut self, a0: CharsetIndex, a1: StandardCharset) { self.emit(format!("configure_charset {:?} {:?}", a0, a1)); }
    fn set_color(&mut self, a0: usize, a1: Rgb) { self.emit(format!("set_color {:?} {:?}", a0, a1)); }
    fn dynamic_color_sequence(&mut self, a0: String, a1: usize, a2: &str) { self.emit(format!("dynamic_color_sequence {:?} {:?} {:?}", a0, a1, a2)); }
    fn reset_color(&mut self, a0: usize) { self.emit(format!("reset_color {:?}", a0)); }
    fn clipboard_store(&mut self, a0: u8, a1: &[u8]) { self.emit(format!("clipboard_store {:?} {:?}", a0, Short(a1))); }
    fn clipboard_load(&mut self, a0: u8, a1: &str) { self.emit(format!("clipboard_load {:?} {:?}", a0, a1)); }
    fn decaln(&mut self) { self.emit(format!("decaln")); }
    fn push_title(&mut self) { self.emit(format!("push_title")); }
    fn pop_title(&mut self) { self.emit(format!("pop_title")); }
    fn text_area_size_pixels(&mut self) { self.emit(format!("text_area_size_pixels")); }
    fn text_area_size_chars(&mut self) { self.emit(format!("text_area_size_chars")); }
    fn set_hyperlink(&mut self, a0: Option<Hyperlink>) { self.emit(format!("set_hyperlink {:?}", a0)); }
    fn set_mouse_cursor_icon(&mut self, a0: vte::ansi::cursor_icon::CursorIcon) { self.emit(format!("set_mouse_cursor_icon {:?}", a0)); }
    fn report_keyboard_mode(&mut self) { self.emit(format!("report_keyboard_mode")); }
    fn push_keyboard_mode(&mut self, a0: KeyboardModes) { self.emit(format!("push_keyboard_mode {:?}", a0)); }
    fn pop_keyboard_modes(&mut self, a0: u16) { self.emit(format!("pop_keyboard_modes {:?}", a0)); }
    fn set_keyboard_mode(&mut self, a0: KeyboardModes, a1: KeyboardModesApplyBehavior) { let b = match a1 { KeyboardModesApplyBehavior::Replace => 0, KeyboardModesApplyBehavior::Union => 1, KeyboardModesApplyBehavior::Difference => 2 }; self.emit(format!("set_keyboard_mode {:?} {}", a0, b)); }
    fn set_modify_other_keys(&mut self, a0: ModifyOtherKeys) { self.emit(format!("set_modify_other_keys {:?}", a0)); }
    fn report_modify_other_keys(&mut self) { self.emit(format!("report_modify_other_keys")); }
    fn set_scp(&mut self, a0: ScpCharPath, a1: ScpUpdateMode) { self.emit(format!("set_scp {:?} {:?}", a0, a1)); }
    fn set_cwd(&mut self, a0: Option<&str>) { self.emit(format!("set_cwd {:?}", a0)); }
}


#[derive(Default)]
struct Null;
impl Handler for Null {}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let path = args.first().expect("usage: replay <capture> [--bytewise|--chunk N|--random SEED] [--bench N]");
    let data = std::fs::read(path).expect("read capture");

    let mut chunk = data.len().max(1);
    let mut random = None;
    let mut bench = None;
    let mut i = 1;
    while i < args.len() {
        match args[i].as_str() {
            "--bytewise" => chunk = 1,
            "--chunk" => {
                i += 1;
                chunk = args[i].parse().expect("chunk size");
            },
            "--random" => {
                i += 1;
                random = Some(args[i].parse::<u64>().expect("seed"));
            },
            "--bench" => {
                i += 1;
                bench = Some(args[i].parse::<usize>().expect("repetitions"));
            },
            other => panic!("unknown argument {other}"),
        }
        i += 1;
    }

    let reads = split(&data, chunk, random);

    if let Some(reps) = bench {
        let start = cpu_time();
        for _ in 0..reps {
            let mut processor = Processor::<Sync>::new();
            let mut handler = Null;
            for read in &reads {
                processor.advance(&mut handler, read);
            }
        }
        let secs = (cpu_time() - start).as_secs_f64();
        let mib = (data.len() * reps) as f64 / (1024. * 1024.);
        println!("{} reads, {:.1} MiB in {:.3}s cpu = {:.1} MiB/s", reads.len(), mib, secs, mib / secs);
        return;
    }

    let mut processor = Processor::<Sync>::new();
    let mut handler = Log { out: Vec::new() };
    for read in &reads {
        processor.advance(&mut handler, read);
    }
    for line in handler.out {
        println!("{line}");
    }
}

fn split(data: &[u8], chunk: usize, random: Option<u64>) -> Vec<&[u8]> {
    let mut reads = Vec::new();
    let mut pos = 0;
    let mut state = random.unwrap_or(0).wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
    while pos < data.len() {
        let len = match random {
            Some(_) => {
                state = state.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
                1 + (state >> 33) as usize % 4096
            },
            None => chunk,
        };
        let end = (pos + len).min(data.len());
        reads.push(&data[pos..end]);
        pos = end;
    }
    reads
}

fn cpu_time() -> Duration {
    // Process CPU time via `getrusage`-equivalent from std is not available,
    // fall back to `ps`-free measurement using the monotonic clock.
    let mut usage = std::mem::MaybeUninit::<[i64; 32]>::zeroed();
    unsafe extern "C" {
        fn getrusage(who: i32, usage: *mut [i64; 32]) -> i32;
    }
    unsafe { getrusage(0, usage.as_mut_ptr()) };
    let raw = unsafe { usage.assume_init() };
    // `ru_utime` and `ru_stime` are the first two `timeval`s.
    let user = Duration::new(raw[0] as u64, 0) + Duration::from_micros(raw[1] as u64 & 0xffff_ffff);
    let sys = Duration::new(raw[2] as u64, 0) + Duration::from_micros(raw[3] as u64 & 0xffff_ffff);
    user + sys
}
