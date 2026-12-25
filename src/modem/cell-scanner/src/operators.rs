/// Maps (MCC, MNC) to a human-readable carrier / operator name.
/// Covers Indian circles (404/405) plus common global carriers.
pub fn lookup_operator(mcc: u16, mnc: u16) -> String {
    let name = match (mcc, mnc) {
        // India - Airtel (404 / 405)
        (404, 2 | 3 | 10 | 16 | 31 | 40 | 45 | 49 | 70 | 90 | 92 | 93 | 94 | 95 | 96 | 97 | 98)
        | (405, 51 | 52 | 53 | 54 | 55 | 56) => Some("Airtel"),

        // India - Vodafone Idea (Vi)
        (404, 1 | 4 | 5 | 7 | 11 | 12 | 13 | 14 | 15 | 19 | 20 | 22 | 24 | 27 | 30 | 43 | 46 | 56 | 60 | 78 | 82 | 84 | 86 | 87 | 88 | 89)
        | (405, 66 | 67 | 70 | 750 | 751 | 752 | 753 | 754 | 755 | 756 | 799) => Some("Vodafone Idea (Vi)"),

        // India - Reliance Jio
        (405, 840 | 854 | 855 | 856 | 857 | 858 | 859 | 860 | 861 | 862 | 863 | 864 | 865 | 866 | 867 | 868 | 869 | 870 | 871 | 872 | 873 | 874) => Some("Jio"),

        // India - BSNL
        (404, 34 | 38 | 51 | 53 | 54 | 55 | 57 | 58 | 59 | 62 | 64 | 66 | 71 | 72 | 73 | 74 | 75 | 76 | 77 | 80 | 81) => Some("BSNL"),

        // India - MTNL
        (404, 68 | 69) => Some("MTNL"),

        // India - Tata / Reliance / Aircel legacy
        (404, 0) | (405, 25..=47) => Some("Tata"),
        (404, 9 | 18 | 36 | 50 | 52 | 83 | 85) => Some("Reliance"),
        (404, 17 | 25 | 28 | 29 | 33 | 37 | 41 | 42 | 91) => Some("Aircel"),

        // Common International
        (310, 410) | (310, 150) | (310, 170) => Some("AT&T"),
        (310, 260) | (310, 240) => Some("T-Mobile US"),
        (311, 480) => Some("Verizon"),
        (234, 10) => Some("O2 UK"),
        (234, 15) => Some("Vodafone UK"),
        (234, 20) => Some("Three UK"),
        (234, 30 | 33) => Some("EE UK"),
        (262, 1) => Some("Telekom DE"),
        (262, 2) => Some("Vodafone DE"),
        (262, 3 | 7) => Some("O2 DE"),
        _ => None,
    };

    match name {
        Some(n) => format!("{n} ({mcc}-{mnc:02})"),
        None => format!("MCC {mcc} / MNC {mnc:02}"),
    }
}
