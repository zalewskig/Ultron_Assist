# Historia zmian (CHANGELOG)

> **Projekt:** Ultron Assist (`Ultron_Assist`)  
> **Wersja:** `v0.2.4` (`v0.2.4-ULTRON`)  
> **Autor:** `zalewskig` (`zalewskig@tlen.pl`)  
> **Ostatnia modyfikacja:** `2026-12-14`

## [v0.2.4] (`v0.2.4-ULTRON`) — 2026-12-14
### Naprawiono i dodano
- **Naprawa handshake WPA2/WPA3 (`reason=2 AUTH_EXPIRE` na `ENC=7`):** `startWifiConnect()` na Arduino Core 4.0.0 domyslnie wymusza czysty WPA2 (`pmf_cfg.capable=false`, `disable_wpa3_compatible_mode=1`, `failure_retry_cnt=3`) z automatycznym fallbackiem do trybu WPA3-H2E (`WPA3_SAE_PWE_BOTH`) dla AP wymagajacych WPA3.
- **Bezpieczna drabinka mocy TX dla ESP32-C3 (`WIFI_TX_LADDER`):** `8.5 -> 11 -> 7 -> 13 dBm` (zamiast `15 dBm`), interwal reconnect w tle `18 s`.
- **Czarna skrzynka Wi-Fi w NVS (`wifi_diag`):** zapis skanu i przyczyny rozlaczenia w NVS z ograniczona czestotliwoscia, dostepny na ekranie `SYS_INFO`, w panelu WWW, `GET /status` (`wifi_diag`) oraz przez Serial `wifilog` / `wifilog clear`.

## [v0.2.3] (`v0.2.3-ULTRON`) — 2026-12-09
### Dodano i zmieniono
- **Niezawodne Wi-Fi (kanaly 1-13 PL, reconnect w tle, eskalacja TX, 2 sieci):**
  - Odblokowano kanaly **1-13 (`PL`)** przez `esp_wifi_set_country_code("PL", false)` oraz pelne skanowanie `WIFI_ALL_CHANNEL_SCAN`.
  - Dodano `maintainWifiInLoop()` w `loop()`: automatyczne ponawianie polaczenia co `12 s` z naprzemiennym sprawdzaniem `Wi-Fi 1` i `Wi-Fi 2` oraz eskalacja mocy nadawczej `11 dBm -> 15 dBm` (+ automatyczny start NTP i panelu WWW po odzyskaniu polaczenia).
  - Dodano obsluge drugiej sieci Wi-Fi (`DEFAULT_WIFI_SSID2` / `DEFAULT_WIFI_PASS2`, NVS `ssid2` / `pass2`): wybor silniejszej sieci przy starcie, pola w panelu WWW `/save`, `Ultron-Setup` i `/api/config` (`wifi_ssid2`, `wifi_pass2`) oraz komendy Serial `wifi2 <ssid> <haslo>` / `wifi2 clear` i `scan`.
  - Dodano diagnostyke `onWiFiEvent()` (`lastWifiReason`, `lastWifiChannel`) prezentowana na OLED `SYS_INFO`, w `/status` (`channel`, `last_wifi_reason`) oraz `status` w Serialu.

## [v0.2.2] (`v0.2.2-ULTRON`) — 2026-12-07
### Dodano i zmieniono
- **Przelaczanie tozsamosci (`ultron` / `jarvis` / `serio`) z poziomu przycisku, panelu WWW i Serial CLI:**
  - **4x klik `BOOT`:** cykliczne przelaczanie `ULTRON` -> `JARVIS` -> `SERIO` -> `ULTRON` z zapisem w NVS, krotkim komunikatem na OLED (`TOZSAMOSC:`) oraz sygnalem dzwiekowym (`3x klik` pozostaje dla `ECHO`).
  - **Panel WWW i HTTP API:** aktualna tozsamosc w pasku statusu, szybkie przyciski `ULTRON` / `JARVIS` / `SERIO`, pole `<select name='persona'>` w formularzu NVS oraz pole `persona` w `GET /status` i `POST /api/config`.
  - **HUD OLED i Serial CLI:** zolty pasek pokazuje nazwe aktywnej tozsamosci (`ULTRON` / `JARVIS` / `SERIO`), `status` raportuje `Persona=...`, a nowa komenda `persona <ultron|jarvis|serio>` zapisuje wybor w NVS.
  - **Synchronizacja ESP32 <-> `ultron_server.py`:** firmware wysyla naglowek `X-Ultron-Persona`, a serwer `v0.2.2` stosuje go (czyszczac historie przy zmianie osobowosci), zachowujac tez obsluge komend glosowych.

## [v0.2.1] (`v0.2.1-ULTRON`) — 2026-12-04
### Dodano i zmieniono
- **HTTPS (ECDSA P-256) dla `ultron-server`:** obsluga certyfikatu `cert.pem` / `key.pem` (`prime256v1`) w `uvicorn` (`--ssl-keyfile`/`--ssl-certfile`) oraz automatyczna migracja `http://` -> `https://` w NVS w `setup()`.
- **Rate-limiting tokena w `ultron_server.py`:** blokada IP na `60 s` (`HTTP 429`) po `10` blednych probach autoryzacji `X-Token` w oknie `60 s`.
- **Keepalive i CLI:** zaktualizowane `scripts/keepalive_mikrus.sh` i `.ps1` (`curl -kfsS https://127.0.0.1:${API_PORT}/health`) oraz komenda Serial `url <adres>`.

## [v0.2.0] (`v0.2-ULTRON`) — 2026-12-04
### Dodano
- **Strumieniowy pipe TTS:** `StreamingResponse` w `server/ultron_server.py` (`edge-tts` -> `ffmpeg` -> bloki `4096 B` PCM 16 kHz mono) odbierany po `HTTP/1.0` (`http.useHTTP10(true)`).
- **Tryb ciaglej dyskusji (`convMode`):** wieloturowa rozmowa (max 10 tur na ESP32, `ULTRON_MAX_HISTORY=8`, TTL `420 s` na serwerze), frazy konczace (`X-Ultron-End: 1`), przelacznik `conv_mode` w panelu WWW i `/api/config`.
- **10 s okno nagrania (8-bit WAV) i adaptacyjny VAD:** jednolity bufor `recRawBuf` (`80 000` probek @ 8 kHz 8-bit = ~78 KB bez `malloc`), 150 ms kalibracja szumu tla, bufor `preRoll` `0.3 s` + 4 s czekania na glos + 1.35 s pauzy konca zdania (`+35,9 KB` wiecej wolnego heapu na ESP32-C3).
- **3 osobowosci (`X-Ultron-Persona`, 0 tokenow):** *tryb ultron*, *tryb jarvis*, *tryb serio*.
- **Lokalne funkcje serwera (0 tokenow):** pogoda na zywo (Open-Meteo), kursy walut NBP (`EUR`, `USD`, `CHF`, `GBP`), minutnik glosowy (`X-Ultron-Timer`), komendy glosowe (`X-Ultron-Cmd`: `vol+15`, `vol-15`, `mute`, `conv=0/1`).
- **Zegar NTP i tryb nocny:** synchronizacja `CET-1CEST`, wyswietlanie `HH:MM` lub odliczania minutnika `MM:SS` na zoltym pasku HUD, przyciemnienie OLED w godzinach `23:00-05:59`.
- **Diagnostyka Serial:** `[SRV]` w `callServerAsk()`, rozszerzony `status` (`Muted`, `Vol`, `Conv`), komendy `mute` / `unmute`.

## [v0.1.0] (`v0.1-ULTRON`) — 2026-12-03
### Dodano
- Pierwsza wersja firmware dla **Xmini-C3** (ESP32-C3, OLED SSD1306 128x64 HUD, kodek ES8311 full-duplex, bufor kolowy PCM 32 KB, Wi-Fi `WiFiManager` + `secrets.h`, panel WWW + `/api/config` + OTA).
- Backend `server/ultron_server.py` (FastAPI + Edge-TTS + Groq/Gemini) z obsluga **Groq API** (`whisper-large-v3-turbo` + `qwen/qwen3.8-27b`) i **Edge-TTS**.
- Skrypty `compile_and_flash.ps1`, `backup_flash.ps1` oraz `scripts/keepalive_mikrus.sh` / `.ps1`.
