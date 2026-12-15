# 🪟 Smart Curtain Robot V12 — ESP32-C3 Wi-Fi (EN / TR)

![ESP32-C3](https://img.shields.io/badge/MCU-ESP32--C3_SuperMini-0f766e?style=flat-square)
![Firmware](https://img.shields.io/badge/Firmware-V25_EN%2FTR_OTA-2563eb?style=flat-square)
![3D Print](https://img.shields.io/badge/3D_Print-PLA_No_Supports-f59e0b?style=flat-square)
![License](https://img.shields.io/badge/License-Non--Commercial-64748b?style=flat-square)

**DIY Wi-Fi Smart Curtain Robot** built with ultra-affordable off-the-shelf electronics (`ESP32-C3 SuperMini` + `6V Yellow TT Motor` + `DRV8833` + `18650 Battery`) and a **100% support-free, screwless snap-fit 3D-printed enclosure** for standard ceiling curtain tracks.

> **3D Printable Files (`.3mf` & `.stl`):[** Download on MakerWorld *(add your MakerWorld model link here)*](https://makerworld.com/tr/models/3818391-smart-curtain-robot-esp32-c3-wi-fi-no-support)

---

## 🇬🇧 English

### ✨ Features
- **Bilingual Built-in Web UI (EN / TR):** Auto-detects browser language with a 1-click **EN / TR** toggle and **Dark / Light** theme — no cloud, no external app required.
- **0–100% Live Position Control:** Real-time curtain graphic, slider, and `0% / 50% / 100%` quick presets with NVS flash position memory.
- **Easy Calibration & Motor Tuning:** Measure exact open/close travel times, tune PWM power, soft-start ramp (`ms`), safety timeout, and 1-click left/right direction invert.
- **Live 18650 Battery Monitor:** Displays real-time voltage & percentage via `100k / 100k` divider (`GPIO3`) + optional AP auto-off power save.
- **Wi-Fi OTA Updates:** Upload new `.bin` firmware wirelessly from the browser (`/firmware`).

### ⚡ Verified Wiring Diagram
![Verified Wiring Diagram](04_wiring_diagram_v12_final.png)

> **⚠️ CRITICAL SAFETY STEP:** Before soldering the ESP32-C3 or DRV8833, turn **ON** the `KCD1-101` switch and calibrate both boosters with a multimeter:
> - **`MT3608 #1 OUT+` = `6.0V`** (Motor power → `DRV8833 VM`)
> - **`MT3608 #2 OUT+` = `5.0V`** (ESP32 isolated power → `ESP32 5V`; **>5.5V can damage the board!**)
> - Always turn the `KCD1-101` switch **OFF** before plugging USB into the ESP32-C3.

### 📦 Electronics BOM
| Component | Specification / Notes |
|---|---|
| MCU | 1× ESP32-C3 SuperMini |
| Motor | 1× 6V 250 RPM Yellow TT Gear Motor (1:48 dual-flat shaft) |
| Motor Driver | 1× DRV8833 (Channel B: `BIN1=GPIO4`, `BIN2=GPIO5`, `STBY=GPIO6`, `BO1/BO2 -> Motor`) |
| Boost Converters | 2× MT3608 (`#1 = 6.0V`, `#2 = 5.0V`) |
| Charger & Battery | 1× TP4056 Type-C + 1× 18650 Li-Ion Cell & Holder |
| Power Switch | 1× KCD1-101 2-Pin Mini Rocker Switch |
| Capacitors | 1× `470 µF (10V/16V)` Electrolytic + 1× `100 nF (104)` Ceramic (across ESP32 `5V` & `GND`) |
| Resistors | 1× `5 kΩ` (4.7k–10kΩ) pull-down (`GPIO6/STBY -> GND`), 2× `100 kΩ` battery divider (`+BATT -> GPIO3 -> GND`) |
| Drive Line | `0.20 mm` braided fishing line + 1× swivel lobster clasp |

### 🚀 Flashing Firmware (`SmartCurtain_V25_EN_TR_OTA.ino`)
1. Open `SmartCurtain_V25_EN_TR_OTA.ino` in **Arduino IDE** (install *esp32 by Espressif*).
2. Select Board: **`ESP32C3 Dev Module`** → Set **`USB CDC On Boot: Enabled`**.
3. *(Optional)* Change default credentials at lines 22–26:
   - **Default AP Wi-Fi:** `SmartCurtain` / Password: `12345678` (`http://192.168.4.1`)
   - **Web UI & OTA Login (`http://curtain.local`):** User `admin` / Password `12345678`
4. Turn `KCD1-101` **OFF**, connect ESP32-C3 via USB, and click **Upload**.
5. Turn `KCD1-101` **ON**, connect to `SmartCurtain` Wi-Fi, enter your home Wi-Fi in the **Wi-Fi** tab, and run **Calibrate**.

---

## 🇹🇷 Türkçe

### ✨ Öne Çıkan Özellikler
- **Çift Dilli Web Arayüzü (TR / EN):** Tarayıcı dilini otomatik algılar; üst bardan tek tıkla **TR / EN** dil ve **Koyu / Açık** tema değiştirilebilir. Uygulama veya bulut gerektirmez.
- **%0–%100 Canlı Konum Kontrolü:** Canlı perde grafiği, sürgü, `%0 / %50 / %100` hazır butonlar ve elektrik kesilse bile konumu koruyan NVS hafıza.
- **Akıllı Kalibrasyon & Motor Ayarı:** Açılış/kapanış süre ölçümü, PWM güç, yumuşak kalkış (`ms`), güvenlik süresi ve sağ/sol montaj için tek tık yön tersleme.
- **Anlık 18650 Pil Takibi & Wi-Fi OTA:** `100k / 100k` gerilim bölücü ile canlı voltaj/yüzde ölçümü, isteğe bağlı AP kapatma ve tarayıcıdan kablosuz yazılım güncelleme (`/firmware`).

### 🚀 Kurulum Özeti
1. **Multimetre Kalibrasyonu (Kritik!):** ESP32 ve DRV8833'ü bağlamadan önce **`MT3608 #1 = 6.0V`** (Motor) ve **`MT3608 #2 = 5.0V`** (ESP32) olarak ayarlayın.
2. **Kod Yükleme:** `KCD1-101` anahtarını **KAPALI** konuma alın, `SmartCurtain_V25_EN_TR_OTA.ino` dosyasını Arduino IDE'de **`ESP32C3 Dev Module`** (`USB CDC On Boot: Enabled`) seçerek yükleyin.
3. **Varsayılan Giriş Bilgileri** *(kodun 22–26. satırlarından kolayca değiştirilebilir)*:
   - **AP Wi-Fi:** `SmartCurtain` / Şifre: `12345678` (`http://192.168.4.1`)
   - **Ev Ağı & OTA (`http://curtain.local`):** Kullanıcı `admin` / Şifre `12345678`

---

### 🤝 Feedback & Contributions / Birlikte Geliştirelim
Have a question, improvement idea, or issue? Open an **Issue** on GitHub or leave a comment on MakerWorld — let's make it even better together!
