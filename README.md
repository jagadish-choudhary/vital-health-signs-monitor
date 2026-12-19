# Vital Signs Monitoring System

![Live Vital Signs Webflow Dashboard](assets/hero-dashboard.png)

*Watch the [full video demonstration here](YOUR_VIDEO_LINK) · View the [live dashboard here](https://medical-vital-signs-monitor.webflow.io).*

## Overview

This project is an ESP32-based IoT patient monitoring system that tracks real-time Heart Rate (BPM), Blood Oxygen Saturation (SpO₂), and proximity-gated thermal screening with automated emergency escalation. It addresses the gap between expensive bedside clinical monitors and basic offline finger oximeters by combining local OLED feedback, hardware SOS alarms, and a live cloud web dashboard on low-cost embedded hardware. To prevent network latency from dropping pulse samples, the firmware runs an asynchronous FreeRTOS dual-core architecture—dedicating Core 1 to real-time optical sampling and display rendering while Core 0 handles Wi-Fi, ThingSpeak telemetry, and Telegram/Twilio alerts.

## Hardware Components (BOM)

- ESP32 Development Board (Dual-Core Wi-Fi MCU)
- MAX30102 Optical Pulse Oximeter & Heart-Rate Sensor (I2C `0x57`)
- VL53L0X Time-of-Flight (ToF) Laser Distance Sensor (I2C `0x29`)
- 0.96" SSD1306 Monochrome OLED Display (I2C `0x3C`)
- Tactile Pushbutton (Hardware Manual SOS Interrupt on `GPIO 19`) & Active Buzzer (`GPIO 5`)
- Power & Bus Stabilization: `0.1 µF` Ceramic + `47 µF` Electrolytic Decoupling Capacitors (`3.3V` rail) and `2 × 4.7 kΩ` I2C Pull-Up Resistors (`SDA`/`SCL`)

## Circuit & Physical Build

![Hardware Circuit and Breadboard Assembly](assets/circuit-build.png)

*Shared 100 kHz I2C bus layout (`GPIO 21` SDA / `GPIO 22` SCL) with `0.1 µF` + `47 µF` rail decoupling to prevent MAX30102 brownouts during ESP32 Wi-Fi TX bursts, plus non-blocking peripheral health flags so a disconnected sensor never halts SOS or network tasks.*

## Software & Libraries

- **Firmware:** C++ (Arduino Framework on ESP32 FreeRTOS)
- **Libraries:** `Wire`, `MAX30105` & `heartRate` (SparkFun), `Adafruit_GFX`, `Adafruit_SSD1306`, `Adafruit_VL53L0X`, `WiFi`, `HTTPClient`, `WiFiClientSecure`
- **Cloud & Alerting:** ThingSpeak REST API, Telegram Bot API, Twilio Programmable SMS API
- **Frontend Dashboard:** Webflow with custom vanilla JavaScript telemetry polling and interactive SVG/Canvas charting

## How It Works

1. **Dual-Core Boot & Fault Isolation:** On startup, the ESP32 initializes the OLED (`0x3C`), MAX30102 (`0x57`), and VL53L0X (`0x29`) on a locked 100 kHz I2C bus with a 50 ms timeout and individual health flags—ensuring Wi-Fi and emergency alerts still launch even if a peripheral disconnects—then pins the networking task to Core 0.
2. **Real-Time Cardiac Acquisition (Core 1):** Core 1 polls the MAX30102 FIFO every 15 ms (preventing I2C saturation). When a finger is detected (`IR > 30000`), it computes a 4-beat moving average BPM via `checkForBeat()` and derives SpO₂ every 100 samples from the Red/IR AC-to-DC absorption ratio.
3. **Proximity-Gated Thermal Screening:** When idle (no finger on the oximeter), the VL53L0X polls at ~3 Hz. Bringing a hand/forehead within `<= 5 cm` triggers an animated 2–3 second scan on the OLED followed by a progressive thermal readout sequence (implemented with a simulated 33–36 °C profile as a drop-in stub for an MLX90614 IR sensor) before auto-returning to Cardiac mode.
4. **Clinical Threshold & SOS Escalation:** Sustained abnormal readings (`HR < 40` or `> 130 BPM`, or `SpO₂ < 85%`) held for a 10-second confidence window—or a hardware interrupt press on the SOS button—activate the OLED `ALARM` banner, chirp the buzzer, and trigger HTTPS alerts via Telegram and Twilio SMS on Core 0.
5. **Cloud Telemetry & Monotonic Web Dashboard:** Core 0 publishes valid HR and SpO₂ readings to ThingSpeak every 20 seconds. The Webflow frontend polls ThingSpeak on a 20-second cadence using cache-busted requests, entry-ID gating, and a same-day monotonicity guard to plot live timelines smoothly without stale-cache rollbacks.
