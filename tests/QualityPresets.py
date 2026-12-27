import json
from pathlib import Path


descriptor = Path(__file__).resolve().parents[1] / "jc2.graphics-options.jc2settings.json"
settings = json.loads(descriptor.read_text(encoding="utf-8"))["settings"]
presets = {choice["label"]: choice.get("sets") for choice in settings[0]["choices"]}
quality = {
    row["key"]: row for row in settings
    if row["group"] in {"Effects", "Textures", "Atmosphere", "Distance"}
    and row["key"] not in {"FilmGrain", "EdgeFade", "WaterTextures"}
}

assert presets["Custom"] is None
for label in ("Vanilla", "Recommended", "Extreme"):
    assert presets[label].keys() == quality.keys(), label
    for key, row in quality.items():
        value = presets[label][key]
        if row.get("control") == "slider":
            assert int(value) in range(row["min"], row["max"] + 1, row["step"]), (label, key)
        else:
            assert value in {choice["value"] for choice in row["choices"]}, (label, key)

for key, row in quality.items():
    assert presets["Vanilla"][key] == row["default"], key
    highest = str(row["max"]) if row.get("control") == "slider" else row["choices"][-1]["value"]
    assert presets["Extreme"][key] == highest, key

assert presets["Recommended"]["AntiAliasingMode"] == "304"
assert presets["Extreme"]["AntiAliasingMode"] == "401"

rows = {row["key"]: row["apply"] for row in settings}
for key in ("Preset", "Brightness", "Gamma", "Bokeh", "Sharpening", "HdrPaperWhite", "HdrPeak",
            "HdrContrast", "HdrSaturation", "HdrHighlights", "SoftLightGlow", "HeightFog", "SunShafts",
            "Precipitation", "VolumetricClouds", "CloudQuality", "BounceLight", "CloudShadows",
            "SkyAmbient", "WeatherGrade", "DistantGrass", "DistantLights", "FarTraffic", "TerrainDetail"):
    assert rows[key] == "immediate", key
for key in ("AntiAliasingMode", "Water", "Hdr", "RenderScale"):
    assert rows[key] == "restart", key
