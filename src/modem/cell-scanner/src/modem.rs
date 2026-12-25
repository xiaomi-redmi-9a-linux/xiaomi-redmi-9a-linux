use std::ffi::c_int;
use std::fs::OpenOptions;
use std::io::{Read, Write};
use std::os::unix::io::AsRawFd;
use std::path::Path;
use std::process::Command;
use std::thread;
use std::time::{Duration, Instant};

use crate::operators::lookup_operator;

#[repr(C)]
#[derive(Clone, Copy)]
struct Termios {
    c_iflag: u32,
    c_oflag: u32,
    c_cflag: u32,
    c_lflag: u32,
    c_line: u8,
    c_cc: [u8; 32],
    c_ispeed: u32,
    c_ospeed: u32,
}

const F_SETFL: c_int = 4;
const O_NONBLOCK: c_int = 0o4000;
const TCSANOW: c_int = 0;

extern "C" {
    fn tcgetattr(fd: c_int, termios_p: *mut Termios) -> c_int;
    fn tcsetattr(fd: c_int, optional_actions: c_int, termios_p: *const Termios) -> c_int;
    fn cfmakeraw(termios_p: *mut Termios);
    fn fcntl(fd: c_int, cmd: c_int, ...) -> c_int;
}

#[derive(Clone, Debug)]
pub struct CellInfo {
    pub rat: String,
    pub cid: String,
    pub lac: String,
    pub mcc: u16,
    pub mnc: u16,
    pub operator: String,
    pub dbm: Option<i32>,
}

#[derive(Clone, Debug)]
pub struct ScanResult {
    pub rf_on: bool,
    pub cells: Vec<CellInfo>,
    pub status_note: String,
}

fn send_at(cmd: &str, timeout_ms: u64) -> Result<String, String> {
    let dev = "/dev/radio/pttycmd1";
    if !Path::new(dev).exists() {
        return Err("Modem device /dev/radio/pttycmd1 not ready".to_string());
    }
    let mut file = OpenOptions::new()
        .read(true)
        .write(true)
        .open(dev)
        .map_err(|e| format!("Failed to open {dev}: {e}"))?;

    let fd = file.as_raw_fd();
    unsafe {
        let mut tio = std::mem::zeroed::<Termios>();
        if tcgetattr(fd, &mut tio) == 0 {
            cfmakeraw(&mut tio);
            tcsetattr(fd, TCSANOW, &tio);
        }
        fcntl(fd, F_SETFL, O_NONBLOCK);
    }

    let wire = format!("{cmd}\r\n");
    file.write_all(wire.as_bytes())
        .map_err(|e| format!("AT write error: {e}"))?;

    let mut out = String::new();
    let mut buf = [0u8; 2048];
    let start = Instant::now();
    while start.elapsed() < Duration::from_millis(timeout_ms) {
        match file.read(&mut buf) {
            Ok(n) if n > 0 => {
                out.push_str(&String::from_utf8_lossy(&buf[..n]));
                if out.contains("\nOK") || out.contains("OK\r") || out.contains("ERROR") {
                    break;
                }
            }
            _ => thread::sleep(Duration::from_millis(50)),
        }
    }
    Ok(out)
}

fn rat_label(act: &str) -> String {
    match act.trim() {
        "0" | "1" => "2G GSM".to_string(),
        "2" | "3" | "4" | "5" | "6" => "3G UMTS".to_string(),
        "7" => "4G LTE".to_string(),
        other if !other.is_empty() => format!("RAT {other}"),
        _ => "Unknown".to_string(),
    }
}

fn parse_ecell_lines(resp: &str) -> Vec<CellInfo> {
    let mut cells = Vec::new();
    for line in resp.lines() {
        let line = line.trim();
        let Some(rest) = line.strip_prefix("+ECELL:") else {
            continue;
        };
        let parts: Vec<&str> = rest.split(',').map(|s| s.trim().trim_matches('"')).collect();
        if parts.len() < 6 {
            continue;
        }
        let mcc: u16 = match parts[4].parse() {
            Ok(v) if v > 0 => v,
            _ => continue,
        };
        let mnc: u16 = match parts[5].parse() {
            Ok(v) => v,
            _ => continue,
        };
        let cid = if parts[2].is_empty() { "-".to_string() } else { parts[2].to_string() };
        let lac = if parts[3].is_empty() { "-".to_string() } else { parts[3].to_string() };

        // Field 9 in MTK +ECELL is quarter-dBm (e.g., -324 => -81 dBm)
        let dbm = parts
            .get(9)
            .and_then(|s| s.parse::<i32>().ok())
            .map(|raw| if raw < -150 { raw / 4 } else { raw });

        cells.push(CellInfo {
            rat: rat_label(parts[1]),
            cid,
            lac,
            mcc,
            mnc,
            operator: lookup_operator(mcc, mnc),
            dbm,
        });
    }
    cells
}

pub fn scan_towers() -> ScanResult {
    if !Path::new("/dev/radio/pttycmd1").exists() {
        return ScanResult {
            rf_on: false,
            cells: Vec::new(),
            status_note: "Modem is off. Tap RF: ON to boot MD1.".to_string(),
        };
    }

    let cfun = send_at("AT+CFUN?", 1500).unwrap_or_default();
    let rf_on = cfun.contains("+CFUN: 1");
    if !rf_on {
        return ScanResult {
            rf_on: false,
            cells: Vec::new(),
            status_note: "RF radio is off (AT+CFUN=0). Tap RF: ON to scan.".to_string(),
        };
    }

    match send_at("AT+ECELL", 2000) {
        Ok(resp) => {
            let cells = parse_ecell_lines(&resp);
            let status_note = if cells.is_empty() {
                "RF ON — searching for nearby towers...".to_string()
            } else {
                format!("Found {} visible cell(s) (No SIM required)", cells.len())
            };
            ScanResult {
                rf_on: true,
                cells,
                status_note,
            }
        }
        Err(e) => ScanResult {
            rf_on: true,
            cells: Vec::new(),
            status_note: e,
        },
    }
}

pub fn set_rf(enable: bool) -> Result<(), String> {
    let arg = if enable { "on" } else { "off" };
    let status = Command::new("doas")
        .args(["/usr/local/bin/modem-toggle.sh", arg])
        .status()
        .map_err(|e| format!("Failed to run modem-toggle.sh: {e}"))?;
    if status.success() {
        Ok(())
    } else {
        Err(format!("modem-toggle.sh {arg} exited with {status}"))
    }
}
