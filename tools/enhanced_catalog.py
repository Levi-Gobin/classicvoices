#!/usr/bin/env python3
"""The enhanced iOS voices Classic Voices downloads (ios/Shared/EnhancedCatalog.json, the same file in the NVDA
add-on), from Apple's own MobileAsset catalog: one posting per voice format, with its URL, sizes and SHA-1.
Format 3 = iOS 5, 4 = iOS 6, 5 = iOS 7, 6 = iOS 8, 7 = iOS 9 (and iOS 10, which used the same files; Apple's
later "named" postings of format 7 are left out). Usage: tools/enhanced_catalog.py [catalog.xml]"""
import json, plistlib, sys, urllib.request
URL = ("https://mesu.apple.com/assets/com_apple_MobileAsset_VoiceServicesVocalizerVoice/"
       "com_apple_MobileAsset_VoiceServicesVocalizerVoice.xml")
BUILDS = {"3": "ios5", "4": "ios6", "5": "ios70", "6": "ios8", "7": "ios9"}
data = open(sys.argv[1], "rb").read() if len(sys.argv) > 1 else urllib.request.urlopen(URL, timeout=60).read()
out = []
for a in plistlib.loads(data)["Assets"]:
    build = BUILDS.get(a.get("FormatVersion"))
    if not build or a.get("Name"):
        continue
    m = a.get("_Measurement")
    out.append({"build": build, "language": a["Language"], "url": a["__BaseURL"] + a["__RelativePath"],
                "size": a["_DownloadSize"], "unarchivedSize": a["_UnarchivedSize"],
                "sha1": m.hex() if isinstance(m, bytes) else m})
order = list(BUILDS.values())
out.sort(key=lambda e: (order.index(e["build"]), e["language"]))
for path in ("ios/Shared/EnhancedCatalog.json", "nvda/addon/synthDrivers/_classicvoices/EnhancedCatalog.json"):
    with open(path, "w") as f:
        json.dump(out, f, indent=1)
        f.write("\n")
print(len(out), "voices:", {b: sum(e["build"] == b for e in out) for b in order})
