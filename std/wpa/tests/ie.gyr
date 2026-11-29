// std.wpa's parse of a beacon's WPA and RSN elements (docs/wifi.md §5.2),
// against elements written from IEEE 802.11-2020 §9.4.2.24 and the WPA
// element's layout (00-50-F2, type 1), and the station's own RSN element.
use std.wpa

#[test]
fn own_element() {
    // version 1, group CCMP, pairwise CCMP, AKM PSK, no capabilities
    let ie = wpa.parse_ie(&wpa.RSN_IE).unwrap()
    assert(ie.proto == 2)
    assert(ie.group == wpa.CIPHER_CCMP && ie.pairwise == wpa.CIPHER_CCMP)
    assert(ie.key_mgmt == wpa.AKM_PSK && ie.caps == 0 && ie.pmkids == 0)
}

#[test]
fn mixed_ap() {
    // group TKIP; pairwise TKIP and CCMP; AKMs PSK and PSK-SHA256;
    // capabilities 0x000C (16 replay counters); one PMKID; BIP-CMAC-128
    let e: [u8; 48] = [
        0x30, 46, 1, 0,
        0x00, 0x0F, 0xAC, 2,
        2, 0, 0x00, 0x0F, 0xAC, 2, 0x00, 0x0F, 0xAC, 4,
        2, 0, 0x00, 0x0F, 0xAC, 2, 0x00, 0x0F, 0xAC, 6,
        0x0C, 0x00,
        1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
    ]
    // the element above has no room for the group management cipher: 46
    // bytes of body end after the PMKID
    let ie = wpa.parse_ie(&e).unwrap()
    assert(ie.group == wpa.CIPHER_TKIP && ie.pairwise == wpa.CIPHER_TKIP_CCMP)
    assert(ie.key_mgmt == wpa.AKM_PSK | wpa.AKM_PSK_SHA256)
    assert(ie.caps == 0x000C && ie.pmkids == 1 && ie.pmkid_at == 32)
    assert(ie.mgmt_group == wpa.CIPHER_AES_CMAC128)
}

#[test]
fn wpa1_element() {
    // the vendor element: 00-50-F2 type 1, version 1, TKIP, TKIP, PSK
    let e: [u8; 24] = [
        0xDD, 22, 0x00, 0x50, 0xF2, 1, 1, 0,
        0x00, 0x50, 0xF2, 2,
        1, 0, 0x00, 0x50, 0xF2, 2,
        1, 0, 0x00, 0x50, 0xF2, 2,
    ]
    let ie = wpa.parse_ie(&e).unwrap()
    assert(ie.proto == 1 && ie.group == wpa.CIPHER_TKIP && ie.pairwise == wpa.CIPHER_TKIP)
    assert(ie.key_mgmt == wpa.AKM_PSK)
}

#[test]
fn sae_only() {
    let e: [u8; 22] = [0x30, 20, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 8, 0xC0, 0]
    let ie = wpa.parse_ie(&e).unwrap()
    assert(ie.key_mgmt == wpa.AKM_SAE && ie.caps == 0xC0)
}

#[test]
fn refused() {
    // cut short: the length says more than there is
    let a: [u8; 6] = [0x30, 20, 1, 0, 0x00, 0x0F]
    assert(wpa.parse_ie(&a).is_none())
    // version 2
    let b: [u8; 4] = [0x30, 2, 2, 0]
    assert(wpa.parse_ie(&b).is_none())
    // a pairwise count beyond the element
    let c: [u8; 12] = [0x30, 10, 1, 0, 0x00, 0x0F, 0xAC, 4, 3, 0, 0x00, 0x0F]
    assert(wpa.parse_ie(&c).is_none())
    // another vendor's element
    let d: [u8; 8] = [0xDD, 6, 0x00, 0x50, 0xF2, 4, 1, 0]
    assert(wpa.parse_ie(&d).is_none())
    // another element
    let f: [u8; 3] = [0x00, 1, 0x41]
    assert(wpa.parse_ie(&f).is_none())
}
