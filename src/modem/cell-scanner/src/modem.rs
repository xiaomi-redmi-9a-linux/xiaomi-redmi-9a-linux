use std::path::Path;
use std::process::Command;

use crate::operators::lookup_operator;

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

fn send_at(cmd: &str) -> Result<String, String> {
    // gsm0710muxd briefly unlinks and recreates /dev/radio/pttycmd1 after a client closes it
    for _ in 0..10 {
        if Path::new("/dev/radio/pttycmd1").exists() {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
    if !Path::new("/dev/radio/pttycmd1").exists() {
        return Err("Modem device /dev/radio/pttycmd1 not ready".to_string());
    }
    let out = Command::new("doas")
        .args(["/usr/local/bin/modem-at", cmd])
        .output()
        .map_err(|e| format!("Failed to run modem-at: {e}"))?;
    if !out.status.success() {
        let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
        return Err(if err.is_empty() {
            format!("modem-at exited with {}", out.status)
        } else {
            err
        });
    }
    Ok(String::from_utf8_lossy(&out.stdout).to_string())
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
        if parts.len() < 10 {
            continue;
        }
        // Format: +ECELL: <num_cells>,<act>,<cid>,<lac>,<mcc>,<mnc>,<bsic>,<arfcn>,<rxlev>,<sig_qdbm>,<rat>,... (13 fields/cell)
        for chunk in parts[1..].chunks(13) {
            if chunk.len() < 9 {
                break;
            }
            let mcc: u16 = match chunk[3].parse() {
                Ok(v) if v > 0 => v,
                _ => continue,
            };
            let mnc: u16 = match chunk[4].parse() {
                Ok(v) => v,
                _ => continue,
            };
            let cid = if chunk[1].is_empty() {
                "-".to_string()
            } else {
                chunk[1].to_string()
            };
            let lac = if chunk[2].is_empty() {
                "-".to_string()
            } else {
                chunk[2].to_string()
            };

            // Field 8 in each 13-field record is quarter-dBm (e.g., -344 => -86 dBm)
            let dbm = chunk
                .get(8)
                .and_then(|s| s.parse::<i32>().ok())
                .map(|raw| if raw < -150 { raw / 4 } else { raw });

            cells.push(CellInfo {
                rat: rat_label(chunk[0]),
                cid,
                lac,
                mcc,
                mnc,
                operator: lookup_operator(mcc, mnc),
                dbm,
            });
        }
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

    let cfun = match send_at("AT+CFUN?") {
        Ok(s) => s,
        Err(e) => {
            return ScanResult {
                rf_on: false,
                cells: Vec::new(),
                status_note: e,
            };
        }
    };
    let rf_on = cfun.contains("+CFUN: 1");
    if !rf_on {
        return ScanResult {
            rf_on: false,
            cells: Vec::new(),
            status_note: "RF radio is off (AT+CFUN=0). Tap RF: ON to scan.".to_string(),
        };
    }

    match send_at("AT+ECELL") {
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
