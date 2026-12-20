"""Build the native Jade dialog's shared Chromium string table."""
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

root = Path(__file__).resolve().parents[1]
src = root / "chromium/src"
sys.path.insert(0, str(src / "tools/grit"))
from grit.extern.tclib import GenerateMessageId

ids = {
    "IDS_CONTENT_CONTEXT_PRINT": "Print",
    "IDS_FIND": "Find",
    "IDS_CONTENT_CONTEXT_INSPECTELEMENT": "Inspect",
    "IDS_SETTINGS_APPEARANCE": "Appearance",
    "IDS_SETTINGS_CLEAR_BROWSING_DATA": "DeleteData",
    "IDS_NTP_CUSTOMIZE_CHROME_COLOR_SCHEME_MODE_LIGHT_LABEL": "Light",
    "IDS_NTP_CUSTOMIZE_CHROME_COLOR_SCHEME_MODE_DARK_LABEL": "Dark",
    "IDS_SETTINGS_SITE_SETTINGS": "SiteSettings",
    "IDS_SETTINGS_RESET_TO_DEFAULT": "Reset",
}
permission_ids = {
    "IDS_GEOLOCATION_INFOBAR_TEXT": "Location",
    "IDS_NOTIFICATIONS_INFOBAR_TEXT": "Notifications",
    "IDS_CLIPBOARD_INFOBAR_TEXT": "Clipboard",
    "IDS_MIDI_SYSEX_INFOBAR_TEXT": "MidiSysEx",
    "IDS_IDLE_DETECTION_INFOBAR_TEXT": "IdleDetection",
    "IDS_WINDOW_MANAGEMENT_INFOBAR_TEXT": "WindowManagement",
    "IDS_MEDIA_CAPTURE_AUDIO_ONLY_INFOBAR_TEXT": "Mic",
    "IDS_MEDIA_CAPTURE_VIDEO_ONLY_INFOBAR_TEXT": "Camera",
    "IDS_MEDIA_CAPTURE_AUDIO_AND_VIDEO_INFOBAR_TEXT": "Both",
    "IDS_PERMISSION_ALLOW": "Allow",
    "IDS_PERMISSION_DENY": "Block",
    "IDS_DESKTOP_MEDIA_PICKER_TEXT": "Screen",
    "IDS_DESKTOP_MEDIA_PICKER_SINGLE_SCREEN_NAME": "EntireScreen",
    "IDS_MEDIA_SCREEN_CAPTURE_NOTIFICATION_STOP": "Stop",
}
ids.update(permission_ids)

def message(node, source=False):
    # GRIT fingerprints use the placeholder name, excluding its sample text.
    parts = [node.text or ""]
    for child in node:
        if child.tag == "ph":
            parts.append(child.get("name") if source else "%ORIGIN%")
        else:
            parts.extend(child.itertext())
        parts.append(child.tail or "")
    return "".join(parts).strip()

lookup = {}
english = {}
app = src / "chrome/app"
for name in ["generated_resources.grd", "settings_strings.grdp", "../../components/permissions_strings.grdp"]:
    for node in ET.parse(app / name).iter("message"):
        key = ids.get(node.get("name"))
        if key:
            label = message(node, True)
            lookup[GenerateMessageId(label, node.get("meaning", ""))] = key
            english[key] = message(node)
assert set(english) == set(ids.values())
rows = []
def add(tag, entries):
    for key, label in sorted(entries.items()):
        rows.append("\t".join((tag, key, label.replace("\n", " ").replace("\t", " "))))
add("en-US", english)
translations = {}
for directory, prefix in [(app / "resources", "generated_resources_"),
                          (src / "components/strings", "components_strings_")]:
    for file in sorted(directory.glob(prefix + "*.xtb")):
        tag = file.stem.removeprefix(prefix)
        translated = translations.setdefault(tag, {})
        for node in ET.parse(file).iter("translation"):
            key = lookup.get(node.get("id"))
            if key:
                translated[key] = message(node)
for tag, entries in sorted(translations.items()):
    add(tag, entries)
for key in permission_ids.values():
    print(key, sum(key in row for row in translations.values()), "translations")
data = ("\n".join(rows) + "\n").encode("utf-8")
out = root / "host/JadeChromiumLocales.tsv"
if not out.exists() or out.read_bytes() != data:
    out.write_bytes(data)
print(f"Jade Chromium UI: {len(rows)} localized entries")
