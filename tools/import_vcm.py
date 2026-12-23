#!/usr/bin/env python3
"""Import user-supplied Symbian S60v3 Vocalizer Mobile 5 SISX voice packages.

Extracts ``vcm_*.sisx`` and ``vcm3rd_*.sisx`` packages (16 kHz ``bet2f16`` /
``bet3f16`` / ``bet2op1``) into a Classic Voices ``vcm/`` folder so they can
run natively on Apple's ``ios3``, ``ios5``, and ``ios70`` ``voiced`` engines
at their true 16,000 Hz sample rate.

Contains no copyrighted voice data: users supply their own ``.sisx`` files.

Version mapping:
  - 5.0.x  (bet2op1) -> ios3  (paired with matching 5.22.x frontend if present)
  - 5.22.x (bet2f16) -> ios3
  - 5.42.x (bet2f16) -> ios5
  - 5.60.x / 5.61.x (bet3f16) -> ios70 (uses ios70's CLC files + VCM select_*.dat)

Usage:
  python3 tools/import_vcm.py --voices-dir /path/to/Voices /path/to/sisx_dir_or_files...
"""
from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import struct
import sys
import zlib
from typing import Dict, List, Optional, Tuple

SISX_UID1 = 0x10201A7A

# Nuance 3-letter langcode -> (BCP-47 locale, English language name)
LANG_INFO: Dict[str, Tuple[str, str]] = {
    "ARW": ("ar-SA", "Arabic"),
    "CAE": ("ca-ES", "Catalan"),
    "CAH": ("zh-HK", "Cantonese"),
    "CZC": ("cs-CZ", "Czech"),
    "DAD": ("da-DK", "Danish"),
    "DUN": ("nl-NL", "Dutch"),
    "ENA": ("en-AU", "Australian English"),
    "ENE": ("en-IE", "Irish English"),
    "ENG": ("en-GB", "British English"),
    "ENI": ("en-IN", "Indian English"),
    "ENU": ("en-US", "American English"),
    "ENZ": ("en-ZA", "South African English"),
    "FIF": ("fi-FI", "Finnish"),
    "FRC": ("fr-CA", "Canadian French"),
    "FRF": ("fr-FR", "French"),
    "GED": ("de-DE", "German"),
    "GRG": ("el-GR", "Greek"),
    "HEI": ("he-IL", "Hebrew"),
    "HII": ("hi-IN", "Hindi"),
    "HUH": ("hu-HU", "Hungarian"),
    "IDI": ("id-ID", "Indonesian"),
    "ITI": ("it-IT", "Italian"),
    "JPJ": ("ja-JP", "Japanese"),
    "KOK": ("ko-KR", "Korean"),
    "MNC": ("zh-CN", "Mandarin China"),
    "MNT": ("zh-TW", "Mandarin Taiwan"),
    "NON": ("nb-NO", "Norwegian"),
    "PLP": ("pl-PL", "Polish"),
    "PTB": ("pt-BR", "Brazilian Portuguese"),
    "PTP": ("pt-PT", "Portuguese"),
    "ROR": ("ro-RO", "Romanian"),
    "RUR": ("ru-RU", "Russian"),
    "SKS": ("sk-SK", "Slovak"),
    "SPC": ("es-AR", "Argentinian Spanish"),
    "SPE": ("es-ES", "Spanish"),
    "SPM": ("es-MX", "Mexican Spanish"),
    "SWS": ("sv-SE", "Swedish"),
    "THT": ("th-TH", "Thai"),
    "TRT": ("tr-TR", "Turkish"),
}


# ---------------------------------------------------------------------------
# Pure-Python Symbian S60v3 SISX (0x10201A7A) parser
# ---------------------------------------------------------------------------

def _parse_tlv(buf: bytes) -> List[Tuple[int, bytes]]:
    pos = 0
    out: List[Tuple[int, bytes]] = []
    n = len(buf)
    while pos + 8 <= n:
        ft, fl = struct.unpack_from("<II", buf, pos)
        pos += 8
        if fl & 0x80000000:
            if pos + 4 > n:
                break
            hi = struct.unpack_from("<I", buf, pos)[0]
            pos += 4
            fl = (fl & 0x7FFFFFFF) | (hi << 31)
        if pos + fl > n:
            break
        pl = buf[pos : pos + fl]
        pos += fl + ((4 - (fl % 4)) % 4)
        out.append((ft, pl))
    return out


def _parse_array(pl: bytes) -> Tuple[int, List[bytes]]:
    if len(pl) < 4:
        return 0, []
    et = struct.unpack_from("<I", pl, 0)[0]
    p = 4
    elems: List[bytes] = []
    n = len(pl)
    while p + 4 <= n:
        fl = struct.unpack_from("<I", pl, p)[0]
        p += 4
        if fl & 0x80000000:
            if p + 4 > n:
                break
            hi = struct.unpack_from("<I", pl, p)[0]
            p += 4
            fl = (fl & 0x7FFFFFFF) | (hi << 31)
        if p + fl > n:
            break
        elems.append(pl[p : p + fl])
        p += fl + ((4 - (fl % 4)) % 4)
    return et, elems


def _parse_file_desc(pl: bytes) -> Dict[str, object]:
    pos = 0
    strings: List[str] = []
    n = len(pl)
    while pos + 8 <= n:
        ft = struct.unpack_from("<I", pl, pos)[0]
        if ft not in (1, 25, 41, 37):
            break
        fl = struct.unpack_from("<I", pl, pos + 4)[0]
        pos += 8
        if fl & 0x80000000:
            if pos + 4 > n:
                break
            hi = struct.unpack_from("<I", pl, pos)[0]
            pos += 4
            fl = (fl & 0x7FFFFFFF) | (hi << 31)
        sub = pl[pos : pos + fl]
        pos += fl + ((4 - (fl % 4)) % 4)
        if ft == 1:
            strings.append(sub.decode("utf-16le", errors="replace"))
    target = strings[0] if strings else ""
    tail_pos = pos if n - pos >= 28 else max(0, n - 28)
    op, _opopt, clen, ulen, fidx = struct.unpack_from("<IIQQI", pl, tail_pos)
    return {"target": target, "op": op, "clen": clen, "ulen": ulen, "fidx": fidx}


def _decompress_field(pl: bytes) -> bytes:
    if len(pl) < 12:
        raise ValueError("truncated SISX compressed field")
    algo = struct.unpack_from("<I", pl, 0)[0]
    raw = pl[12:]
    if algo == 0:
        return raw
    if algo == 1:
        return zlib.decompress(raw)
    raise ValueError(f"unsupported SISX compression algorithm {algo}")


def parse_sisx(data: bytes) -> List[Tuple[str, bytes]]:
    """Parse a Symbian S60v3 SISX archive into a list of (target_path, bytes)."""
    if len(data) < 16:
        raise ValueError("SISX file too small")
    uid1 = struct.unpack_from("<I", data, 0)[0]
    if uid1 != SISX_UID1:
        raise ValueError(f"not a valid SISX archive (uid1={uid1:#x})")

    files: List[Dict[str, object]] = []
    data_units: List[List[bytes]] = []

    def walk_ctrl(buf: bytes, cur_du: int = 0) -> None:
        tlvs = _parse_tlv(buf)
        for ft, pl in tlvs:
            if ft == 40 and len(pl) >= 4:
                cur_du = struct.unpack_from("<I", pl, 0)[0]
        for ft, pl in tlvs:
            if ft == 3:
                walk_ctrl(_decompress_field(pl), cur_du)
            elif ft in (12, 13, 14, 26, 27, 28):
                walk_ctrl(pl, cur_du)
            elif ft == 2:
                et, elems = _parse_array(pl)
                if et == 24:
                    for e in elems:
                        fd = _parse_file_desc(e)
                        fd["du"] = cur_du
                        files.append(fd)
                elif et in (13, 26, 27, 28):
                    for e in elems:
                        walk_ctrl(e, cur_du)

    def walk_data(buf: bytes) -> None:
        for ft, pl in _parse_tlv(buf):
            if ft in (12, 30):
                walk_data(pl)
            elif ft == 2:
                et, elems = _parse_array(pl)
                if et == 31:
                    for du in elems:
                        unit: List[bytes] = []
                        for dft, dpl in _parse_tlv(du):
                            if dft == 2:
                                det, delems = _parse_array(dpl)
                                if det == 32:
                                    for fd in delems:
                                        for cft, cpl in _parse_tlv(fd):
                                            if cft == 3:
                                                unit.append(_decompress_field(cpl))
                        data_units.append(unit)

    walk_ctrl(data[16:])
    walk_data(data[16:])

    out: List[Tuple[str, bytes]] = []
    for fi in files:
        du = int(fi["du"])
        idx = int(fi["fidx"])
        if du < len(data_units) and 0 <= idx < len(data_units[du]):
            out.append((str(fi["target"]), data_units[du][idx]))
    return out


# ---------------------------------------------------------------------------
# Broker header generation (LF line endings for vxengine.c xml_tag parsing)
# ---------------------------------------------------------------------------

def write_common_broker(common_dir: str, common_dats: set) -> None:
    blocks = [
        """<?xml version="1.0"?>
<NUANCE>
<VERSION>NUAN_1.0</VERSION>
<HEADER>
  <BROKERSTRING>logging</BROKERSTRING>
  <LOG.DIAGNOSTIC>false</LOG.DIAGNOSTIC>
  <LOG.DIAGNOSTIC.TOSTDOUT>false</LOG.DIAGNOSTIC.TOSTDOUT>
  <LOG.DIAGNOSTIC.DIR></LOG.DIAGNOSTIC.DIR>
  <LOG.DIAGNOSTIC.FILEMAXSIZEMB>50</LOG.DIAGNOSTIC.FILEMAXSIZEMB>
  <LOG.DIAGNOSTIC.LEVEL>2</LOG.DIAGNOSTIC.LEVEL>
  <LOG.DIAGNOSTIC.FILEMIMETYPE>text/plain;charset=iso-8859-1</LOG.DIAGNOSTIC.FILEMIMETYPE>
  <LOG.TSO>false</LOG.TSO>
  <LOG.TSO.FILENAME>vocalizer_tso</LOG.TSO.FILENAME>
</HEADER>
</NUANCE>"""
    ]
    for fn in sorted(common_dats):
        if fn == "pp.dat":
            bs = "pp"
        elif fn.startswith("synth_med_fxd_") and fn.endswith(".dat"):
            tag = fn[len("synth_med_fxd_"):-4]
            bs = f"synth/med/fxd/{tag}"
        else:
            continue
        blocks.append(
            f"""<?xml version="1.0"?>
<NUANCE>
<VERSION>NUAN_1.0</VERSION>
<HEADER>
  <BROKERSTRING>{bs}</BROKERSTRING>
  <VERSION>5.2.0.0000</VERSION>
  <COMPONENT>../components/{fn}</COMPONENT>
</HEADER>
</NUANCE>"""
        )
    with open(os.path.join(common_dir, "broker.hdr"), "w", encoding="latin1", newline="\n") as f:
        f.write("\n".join(blocks).replace("\r\n", "\n") + "\n")


def build_bet2_lang_broker(
    voice_name: str,
    lang_dats: List[str],
    pipeline_xml: str,
    is_v509: bool = False,
    lang_label: Optional[str] = None,
) -> str:
    blocks = [f"defaultvoice:{voice_name}"]
    for fn in sorted(lang_dats):
        bs = None
        if fn.startswith("depes_") and fn.endswith(".dat"):
            parts = fn[len("depes_"):-4].split("_", 1)
            bs = f"depes/{parts[0]}" if len(parts) == 1 else f"depes/{parts[0]}/{parts[1]}"
        elif fn.startswith("sysdct_") and fn.endswith(".dat"):
            parts = fn[len("sysdct_"):-4].split("_", 1)
            bs = f"sysdct/{parts[0]}/{parts[1]}" if len(parts) == 2 else f"sysdct/{parts[0]}/cfg1"
        elif fn.startswith("tokentn_") and fn.endswith(".dat"):
            bs = f"tokentn/{fn[len('tokentn_'):-4]}"
        elif fn.startswith("phonmap_") and fn.endswith(".dat"):
            parts = fn[len("phonmap_"):-4].split("_", 1)
            bs = f"phonmap/{parts[0]}/{parts[1]}"
        elif fn.startswith("pp_") and fn.endswith(".dat"):
            bs = f"pp/{fn[len('pp_'):-4]}"
        elif fn.startswith("select_") and fn.endswith(".dat"):
            parts = fn[len("select_"):-4].split("_", 1)
            model = "bet2f16" if (is_v509 and parts[1] == "bet2op1") else parts[1]
            bs = f"select/{parts[0]}/{model}"
        if bs:
            blocks.append(
                f"""<?xml version="1.0"?>
<NUANCE>
<VERSION>NUAN_1.0</VERSION>
<HEADER>
  <BROKERSTRING>{bs}</BROKERSTRING>
  <VERSION>5.2.0.0000</VERSION>
  <COMPONENT>../components/{fn}</COMPONENT>
</HEADER>
</NUANCE>"""
            )

    if is_v509:
        lc_m = re.search(r"<langcode>([^<]+)</langcode>", pipeline_xml, re.I)
        lc = lc_m.group(1).strip().lower() if lc_m else "enu"
        lang_name = lang_label or "English"
        pipe = f"""<?xml version="1.0"?>
<NUANCE>
<VERSION>NUAN_1.0</VERSION>
<HEADER>
  <BROKERSTRING>pipeline/{lang_name}/{voice_name.lower()}/16/bet2/text/pcm</BROKERSTRING>
  <PRIORITY>3101</PRIORITY>
  <PARAMETERS>
    <language>{lang_name}</language>
    <langcode>{lc.upper()}</langcode>
    <nativetypeofchar>utf-16</nativetypeofchar>
    <voice>{voice_name}</voice>
    <gender>Female</gender>
    <age>Adult</age>
    <fecfg>cfg1</fecfg>
    <frequencyhz>16000</frequencyhz>
    <voicemodel>bet2</voicemodel>
    <audiooutputmimetype>audio/L16;rate=16000</audiooutputmimetype>
    <audiooutputsamplebits>16</audiooutputsamplebits>
  </PARAMETERS>
  <OBJECTS>
    <AUDIOFETCHER>audiofetch</AUDIOFETCHER>
    <DOMAINMNGR>domain_mngr</DOMAINMNGR>
    <FE_DCTLKP>fe/fe_dctlkp</FE_DCTLKP>
    <FE_DEPES>fe/fe_depes</FE_DEPES>
    <INET>inetspi</INET>
    <PHONMAP>phonmap</PHONMAP>
  </OBJECTS>
  <COMPONENTS>
    <COMPONENT>xcoder</COMPONENT>
    <COMPONENT>ttt/re</COMPONENT>
    <COMPONENT>pp/text</COMPONENT>
    <COMPONENT>fe/fe_udwl</COMPONENT>
    <COMPONENT>fe/fe_unixlit</COMPONENT>
    <COMPONENT>fe/fe_initlingdb</COMPONENT>
    <COMPONENT>fe/fe_promptorth</COMPONENT>
    <COMPONENT>fe/tokentn</COMPONENT>
    <COMPONENT>fe/fe_abbrtn</COMPONENT>
    <COMPONENT>fe/fe_puncsptn</COMPONENT>
    <COMPONENT>fe/fe_oneword</COMPONENT>
    <COMPONENT>fe/fe_pos</COMPONENT>
    <COMPONENT>fe/fe_hmogrph</COMPONENT>
    <COMPONENT>fe/fe_phrasing</COMPONENT>
    <COMPONENT>fe/fe_normout</COMPONENT>
    <COMPONENT>fe/fe_prompt</COMPONENT>
    <COMPONENT>fe/fe_global</COMPONENT>
    <COMPONENT>fe/fe_deinitlingdb</COMPONENT>
    <COMPONENT>select/bet2</COMPONENT>
    <COMPONENT>synth/bet2</COMPONENT>
    <COMPONENT>audioinserter</COMPONENT>
    <COMPONENT>phonmap/mrk</COMPONENT>
    <COMPONENT>xcoder/mrksync</COMPONENT>
  </COMPONENTS>
</HEADER>
</NUANCE>"""
        blocks.append(pipe)
    else:
        blocks.append(pipeline_xml.strip())

    return "\n".join(blocks).replace("\r\n", "\n") + "\n"


def _parse_vcm_filename(fn: str) -> Optional[Tuple[str, str, str, str]]:
    m = re.match(r"^(vcm(?:3rd)?)_([a-z]{3})_([A-Za-z0-9-]+)_(\d+)_(\d+)_(\d+)\.sisx$", fn, re.I)
    if not m:
        return None
    _, lc, voice, maj, mn, pat = m.groups()
    return lc.upper(), voice, f"{maj}.{mn}.{pat}", f"{maj}_{mn}"


def _collect_sisx_files(sources: List[str]) -> List[str]:
    found: List[str] = []
    seen_paths = set()
    for src in sources:
        if os.path.isfile(src):
            ap = os.path.abspath(src)
            if ap not in seen_paths:
                seen_paths.add(ap)
                found.append(ap)
        elif os.path.isdir(src):
            for dirpath, _dirnames, filenames in os.walk(src):
                for fn in sorted(filenames):
                    low = fn.lower()
                    if low.startswith("vcm") and low.endswith(".sisx"):
                        ap = os.path.abspath(os.path.join(dirpath, fn))
                        if ap not in seen_paths:
                            seen_paths.add(ap)
                            found.append(ap)
        else:
            print(f"WARNING: source not found, skipping: {src}", file=sys.stderr)
    found.sort(key=lambda p: (os.path.basename(p).lower(), p.lower()))
    return found


def _ver_tuple(ver_full: str) -> Tuple[int, ...]:
    return tuple(int(x) for x in ver_full.split(".") if x.isdigit())


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Import Symbian S60v3 Vocalizer Mobile 5 (.sisx) voices into Classic Voices."
    )
    ap.add_argument(
        "sources",
        nargs="+",
        help="One or more vcm_*.sisx / vcm3rd_*.sisx files or directories to scan recursively.",
    )
    ap.add_argument(
        "--voices-dir",
        required=True,
        help="Path to the Classic Voices Voices/ directory containing ios3/, ios5/, and/or ios70/.",
    )
    ap.add_argument(
        "--out-dir",
        default=None,
        help="Destination vcm/ directory (default: <voices-dir>/vcm).",
    )
    ap.add_argument(
        "--keep-duplicates",
        action="store_true",
        help="Keep voices whose select_*.dat is byte-identical across VCM versions.",
    )
    args = ap.parse_args()

    voices_dir = os.path.abspath(args.voices_dir)
    if not os.path.isdir(voices_dir):
        print(f"ERROR: Voices directory not found: {voices_dir}", file=sys.stderr)
        return 1

    out_root = os.path.abspath(args.out_dir) if args.out_dir else os.path.join(voices_dir, "vcm")
    common_ios3 = os.path.join(out_root, "common_ios3")
    common_ios5 = os.path.join(out_root, "common_ios5")
    common_ios70 = os.path.join(out_root, "common_ios70")
    os.makedirs(common_ios3, exist_ok=True)
    os.makedirs(common_ios5, exist_ok=True)
    os.makedirs(common_ios70, exist_ok=True)

    ios3_c_files = set()
    ios5_c_files = set()

    # Pre-seed common_ios70/lid.dat when ios70 is installed.
    ios70_lid = os.path.join(voices_dir, "ios70", "TTSResources", "common", "lid.dat")
    if os.path.isfile(ios70_lid):
        shutil.copy2(ios70_lid, os.path.join(common_ios70, "lid.dat"))

    # Parse candidate packages first so deduplication prefers newer versions cleanly.
    candidates = []
    skipped: List[Tuple[str, str]] = []
    seen_select_sha: Dict[str, str] = {}

    for fp in _collect_sisx_files(args.sources):
        fn = os.path.basename(fp)
        meta = _parse_vcm_filename(fn)
        if not meta:
            skipped.append((fn, "unrecognized VCM filename"))
            continue
        lc, voice, ver_full, ver_short = meta
        if lc not in LANG_INFO:
            skipped.append((fn, f"unsupported langcode {lc}"))
            continue
        try:
            with open(fp, "rb") as f:
                data = f.read()
            items = parse_sisx(data)
        except Exception as exc:
            skipped.append((fn, f"corrupt/invalid SISX ({exc})"))
            continue
        if not items:
            skipped.append((fn, "empty SISX archive"))
            continue
        candidates.append((-_ver_tuple(ver_full)[0], -_ver_tuple(ver_full)[1], -_ver_tuple(ver_full)[2], fn, lc, voice, ver_full, ver_short, items))

    # Process newer versions first so e.g. 5.22.2 wins over identical 5.0.9,
    # and 5.61.2 wins over identical 5.60.1 when deduplicating.
    candidates.sort(key=lambda c: (c[0], c[1], c[2], c[3].lower()))

    imported = []
    v509_pending = []

    for _, _, _, fn, lc, voice, ver_full, ver_short, items in candidates:
        loc, lang_name = LANG_INFO[lc]

        if ver_full.startswith("5.0."):
            eng, label, is_bet3, is_v509 = "ios3", f"Symbian VCM {ver_full}", False, True
        elif ver_full.startswith("5.22."):
            eng, label, is_bet3, is_v509 = "ios3", f"Symbian VCM {ver_full}", False, False
        elif ver_full.startswith("5.42."):
            eng, label, is_bet3, is_v509 = "ios5", f"Symbian VCM {ver_full}", False, False
        else:
            eng, label, is_bet3, is_v509 = "ios70", f"Symbian VCM {ver_full}", True, False

        # Hash select_*.dat to optionally skip byte-identical repackaged voices.
        sel_hash = None
        for rel, blob in items:
            bn = os.path.basename(rel).lower()
            if bn.startswith("select_") and bn.endswith(".dat"):
                sel_hash = hashlib.sha256(blob).hexdigest()
                break
        if not args.keep_duplicates and sel_hash is not None:
            prev = seen_select_sha.get(sel_hash)
            if prev is not None:
                skipped.append((fn, f"duplicate select_*.dat (identical to {prev})"))
                continue
            seen_select_sha[sel_hash] = f"{voice}_{ver_short}"

        # Ensure ios70 reference locale exists before writing bet3f16 voice.
        ref_dir = None
        if is_bet3:
            candidate_ref = os.path.join(voices_dir, "ios70", "TTSResources", loc)
            if not os.path.isfile(os.path.join(candidate_ref, "broker.hdr")):
                skipped.append((fn, f"missing ios70 reference locale {loc}"))
                continue
            ref_dir = candidate_ref

        folder = f"{voice}_{ver_short}"
        out_dir = os.path.join(out_root, folder)
        os.makedirs(out_dir, exist_ok=True)

        lang_dats: List[str] = []
        pipeline_xml = ""
        extracted_voice_name = voice

        for rel, blob in items:
            low = rel.replace("/", "\\").lower()
            bn = os.path.basename(low)
            if bn.endswith(".dat"):
                if "\\common\\" in low:
                    if eng == "ios3" and bn in ("pp.dat", "synth_med_fxd_bet2f16.dat"):
                        dst = os.path.join(common_ios3, bn)
                        if not os.path.exists(dst):
                            with open(dst, "wb") as o:
                                o.write(blob)
                        ios3_c_files.add(bn)
                    elif eng == "ios5" and bn in ("pp.dat", "synth_med_fxd_bet2f16.dat"):
                        dst = os.path.join(common_ios5, bn)
                        if not os.path.exists(dst):
                            with open(dst, "wb") as o:
                                o.write(blob)
                        ios5_c_files.add(bn)
                    elif eng == "ios70" and bn == "synth_med_fxd_bet3f16.dat":
                        dst = os.path.join(common_ios70, bn)
                        if not os.path.exists(dst):
                            with open(dst, "wb") as o:
                                o.write(blob)
                else:
                    if not is_bet3:
                        with open(os.path.join(out_dir, bn), "wb") as o:
                            o.write(blob)
                        lang_dats.append(bn)
                    elif bn.startswith("select_") and bn.endswith("_bet3f16.dat"):
                        with open(os.path.join(out_dir, bn), "wb") as o:
                            o.write(blob)
                        lang_dats.append(bn)
            elif bn.endswith(".hdr"):
                txt = blob.decode("latin1", errors="replace")
                if "pipeline_" in bn or ("bet2op1" in bn and "<BROKERSTRING>pipeline/" in txt):
                    pipeline_xml = txt
                    mv = re.search(r"<voice>([^<]+)</voice>", txt, re.I)
                    if mv:
                        extracted_voice_name = mv.group(1).strip()

        if not is_bet3:
            broker_txt = build_bet2_lang_broker(
                extracted_voice_name,
                lang_dats,
                pipeline_xml,
                is_v509=is_v509,
                lang_label=lang_name,
            )
            with open(os.path.join(out_dir, "broker.hdr"), "w", encoding="latin1", newline="\n") as f:
                f.write(broker_txt)
            if is_v509:
                v509_pending.append((out_dir, extracted_voice_name))
        else:
            assert ref_dir is not None
            with open(os.path.join(ref_dir, "broker.hdr"), "r", encoding="latin1") as f:
                ref_hdr = f.read()
            ref_voice = ref_hdr.splitlines()[0].split(":", 1)[1].strip()
            ref_vl = ref_voice.lower()

            for rfn in os.listdir(ref_dir):
                if rfn.startswith("clc_") and rfn.endswith(".dat"):
                    shutil.copy2(os.path.join(ref_dir, rfn), os.path.join(out_dir, rfn))

            vcm_sel = os.path.join(out_dir, f"select_{extracted_voice_name.lower()}_bet3f16.dat")
            dst_sel = os.path.join(out_dir, f"select_{ref_vl}_bet3f16.dat")
            if os.path.exists(vcm_sel) and vcm_sel != dst_sel:
                os.replace(vcm_sel, dst_sel)

            xml_part = ref_hdr.split("\n", 1)[1]
            xml_part = xml_part.replace("/22/bet3/", "/16/bet3/").replace("22050", "16000")
            xml_part = re.sub(r"\s*<RESOURCES>.*?</RESOURCES>", "", xml_part, flags=re.S | re.I)
            broker_txt = f"defaultvoice:{ref_voice}\n" + xml_part.replace("\r\n", "\n").strip() + "\n"
            with open(os.path.join(out_dir, "broker.hdr"), "w", encoding="latin1", newline="\n") as f:
                f.write(broker_txt)

        for sname, sval in (
            ("displayname", extracted_voice_name),
            ("engine", eng),
            ("locale", loc),
            ("label", label),
        ):
            with open(os.path.join(out_dir, sname), "w", encoding="utf-8", newline="\n") as f:
                f.write(sval + "\n")

        imported.append((folder, extracted_voice_name, loc, eng, label))

    # Pair any unique 5.0.x bet2op1 recording with the matching 5.22.x frontend if available.
    for v50_dir, vname in v509_pending:
        v522_dir = os.path.join(out_root, f"{vname}_5_22")
        sel_name = f"select_{vname.lower()}_bet2op1.dat"
        v50_sel = os.path.join(v50_dir, sel_name)
        if os.path.isdir(v522_dir) and os.path.isfile(v50_sel):
            with open(v50_sel, "rb") as f:
                sel_bytes = f.read()
            for old_f in os.listdir(v50_dir):
                if old_f not in ("engine", "locale", "label", "displayname"):
                    os.remove(os.path.join(v50_dir, old_f))
            for src_f in os.listdir(v522_dir):
                if src_f not in ("engine", "locale", "label", "displayname"):
                    shutil.copy2(os.path.join(v522_dir, src_f), os.path.join(v50_dir, src_f))
            with open(os.path.join(v50_dir, f"select_{vname.lower()}_bet2f16.dat"), "wb") as o:
                o.write(sel_bytes)

    # Ensure common_ios3 has pp.dat if ios3 is installed and 5.22.x packages lacked it.
    if "pp.dat" not in ios3_c_files:
        ios3_pp = os.path.join(voices_dir, "ios3", "TTSResources", "common", "pp.dat")
        if os.path.isfile(ios3_pp):
            shutil.copy2(ios3_pp, os.path.join(common_ios3, "pp.dat"))
            ios3_c_files.add("pp.dat")

    if ios3_c_files:
        write_common_broker(common_ios3, ios3_c_files)
    if ios5_c_files:
        write_common_broker(common_ios5, ios5_c_files)

    print(f"Imported {len(imported)} VCM5 voice(s) into {out_root}")
    for folder, name, loc, eng, label in sorted(imported):
        print(f"  {folder:20s} | {name:10s} | {loc:6s} | {eng:5s} | {label}")
    if skipped:
        print(f"\nSkipped {len(skipped)}:")
        for fn, reason in skipped:
            print(f"  {fn}: {reason}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
