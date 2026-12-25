use std::process::Command;

use crate::modem::CellInfo;

#[derive(Clone, Debug)]
pub struct GeoFix {
    pub lat: f64,
    pub lng: f64,
    pub accuracy_m: f64,
}

fn radio_type(rat: &str) -> &'static str {
    if rat.contains("LTE") {
        "lte"
    } else if rat.contains("UMTS") || rat.contains("3G") {
        "wcdma"
    } else {
        "gsm"
    }
}

fn build_beacondb_payload(cells: &[CellInfo]) -> Option<String> {
    let mut entries = Vec::new();
    for c in cells {
        if c.mcc == 0 {
            continue;
        }
        let Ok(cid) = u64::from_str_radix(&c.cid, 16) else {
            continue;
        };
        let Ok(lac) = u32::from_str_radix(&c.lac, 16) else {
            continue;
        };
        let mut obj = format!(
            "{{\"radioType\":\"{}\",\"mobileCountryCode\":{},\"mobileNetworkCode\":{},\"locationAreaCode\":{},\"cellId\":{}",
            radio_type(&c.rat),
            c.mcc,
            c.mnc,
            lac,
            cid
        );
        if let Some(dbm) = c.dbm {
            obj.push_str(&format!(",\"signalStrength\":{dbm}"));
        }
        obj.push('}');
        entries.push(obj);
    }
    if entries.is_empty() {
        return None;
    }
    Some(format!(
        "{{\"considerIp\":false,\"cellTowers\":[{}]}}",
        entries.join(",")
    ))
}

fn extract_json_number(json: &str, key: &str) -> Option<f64> {
    let needle = format!("\"{key}\"");
    let idx = json.find(&needle)?;
    let after = &json[idx + needle.len()..];
    let colon = after.find(':')?;
    let rest = after[colon + 1..].trim_start();
    let end = rest
        .find(|c: char| !c.is_ascii_digit() && c != '-' && c != '+' && c != '.' && c != 'e' && c != 'E')
        .unwrap_or(rest.len());
    rest[..end].parse::<f64>().ok()
}

pub fn geolocate_cells(cells: &[CellInfo]) -> Result<GeoFix, String> {
    let payload = build_beacondb_payload(cells)
        .ok_or_else(|| "No valid MCC/MNC/LAC/CID cell to locate".to_string())?;

    let out = Command::new("curl")
        .args([
            "-sS",
            "--max-time",
            "8",
            "-X",
            "POST",
            "-H",
            "Content-Type: application/json",
            "-d",
            &payload,
            "https://api.beacondb.net/v1/geolocate",
        ])
        .output()
        .map_err(|e| format!("Failed to run curl: {e}"))?;

    if !out.status.success() {
        let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
        return Err(if err.is_empty() {
            format!("BeaconDB request failed ({})", out.status)
        } else {
            err
        });
    }

    let body = String::from_utf8_lossy(&out.stdout);
    if body.contains("\"error\"") {
        return Err("Cell tower not found in BeaconDB".to_string());
    }

    let lat = extract_json_number(&body, "lat")
        .ok_or_else(|| "BeaconDB response missing lat".to_string())?;
    let lng = extract_json_number(&body, "lng")
        .ok_or_else(|| "BeaconDB response missing lng".to_string())?;
    let accuracy_m = extract_json_number(&body, "accuracy").unwrap_or(0.0);

    Ok(GeoFix {
        lat,
        lng,
        accuracy_m,
    })
}
