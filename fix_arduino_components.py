Import("env")
import os
import sys

arduino_dir = os.path.join(env.subst("$PROJECT_PACKAGES_DIR"), "framework-arduinoespressif32")
for name in ("FS", "LittleFS", "WiFiClientSecure"):
    path = os.path.join(arduino_dir, "libraries", name, "src")
    env.Append(CPPPATH=[path])
    env.BuildSources(os.path.join("$BUILD_DIR", name + "_src"), path)

env.Replace(
    LINKFLAGS=[f for f in env.get("LINKFLAGS", []) if f not in ("-lFS", "-lLittleFS", "-lWiFiClientSecure")],
    LIBS=[lib for lib in env.get("LIBS", []) if str(lib) not in ("FS", "LittleFS", "WiFiClientSecure")],
)

# ── Ensure esp-sr model partition binary exists and is flashed to 0x190000 ──
project_dir = env.subst("$PROJECT_DIR")
build_dir = env.subst("$BUILD_DIR")
model_dir = os.path.join(build_dir, "srmodels")
model_bin = os.path.join(model_dir, "srmodels.bin")

def ensure_model_bin():
    if os.path.exists(model_bin) and os.path.getsize(model_bin) > 0:
        return
    import shutil
    sr_model_pkg = os.path.join(project_dir, "managed_components", "espressif__esp-sr", "model")
    if not os.path.exists(sr_model_pkg):
        return
    sys.path.append(sr_model_pkg)
    from pack_model import pack_models

    os.makedirs(model_dir, exist_ok=True)
    wn_src = os.path.join(sr_model_pkg, "wakenet_model", "wn9_hilili_tts")
    mn_src = os.path.join(sr_model_pkg, "multinet_model", "mn5q8_en")
    wn_dst = os.path.join(model_dir, "wn9_hilili_tts")
    mn_dst = os.path.join(model_dir, "mn5q8_en")
    if not os.path.exists(wn_dst) and os.path.exists(wn_src):
        shutil.copytree(wn_src, wn_dst)
    if not os.path.exists(mn_dst) and os.path.exists(mn_src):
        shutil.copytree(mn_src, mn_dst)
    pack_models(model_dir, model_bin)
    print(f"Packed speech models into {model_bin} ({os.path.getsize(model_bin)} bytes)")

ensure_model_bin()

if os.path.exists(model_bin):
    env.Append(FLASH_EXTRA_IMAGES=[("0x190000", model_bin)])

