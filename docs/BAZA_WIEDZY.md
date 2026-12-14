# Baza wiedzy projektu ULTRON

> **Projekt:** Ultron Assist (`Ultron_Assist`)  
> **Wersja:** `v0.2.4` (`v0.2.4-ULTRON`)  
> **Autor:** `zalewskig` (`zalewskig@tlen.pl`)  
> **Ostatnia modyfikacja:** `2026-12-14`

**Platforma docelowa:** Xmini-C3 (ESP32-C3)

---

## 1. Koncepcja i osobowosc Ultrona
- **Rola:** sarkastyczny, uszczypliwy, lekko zlosliwy i ironiczny asystent glosowy AI w stylu Jarvis / Ultron.
- **Jezyk i styl:** zawsze po polsku, bez formatowania Markdown (pod OLED i TTS), krotkie i tresciwe odpowiedzi — merytorycznie pomocny, ale z przekasem wobec czlowieka.
- **HUD OLED 128x64 (Yellow-Blue):**
  - Zolty pasek (`Y=0..15`): nazwa aktywnej tozsamosci (`ULTRON` / `JARVIS` / `SERIO`), badge stanu (`IDLE`, `REC`, `THINK`, `SPEAK`, `ECHO`, `INFO`, `ERR`), tryb (`DIR`/`SRV`), zegar `HH:MM` lub minutnik `MM:SS`, flaga `M` (mute), kontrolka Wi-Fi.
  - Niebieski obszar (`Y=16..63`): obracajacy sie rdzen (Arc Reactor / Ultron Core), 16-slupkowy oscyloskop RMS w czasie nagrywania, animacja obliczen w `THINKING` oraz stronicowana odpowiedz tekstowa (ASCII bez polskich ogonkow dla fontu U8g2).

---

## 2. Sprzet: Xmini-C3 (ESP32-C3)
| Podzespol | Parametry / Pinout |
| :--- | :--- |
| **MCU** | ESP32-C3 QFN32 (1 rdzen RISC-V 160 MHz, brak PSRAM) |
| **Audio kodek** | `ES8311` (`ID=0x83 0x11`), I2C `0x18`, `MCLK = GPIO 10`, `BCLK = GPIO 8`, `WS = GPIO 6`, `DOUT = GPIO 5`, `DIN = GPIO 7` |
| **Flagi kompilacji** | `esp32:esp32:esp32c3:CDCOnBoot=cdc,FlashFreq=40,FlashMode=dio,FlashSize=4M,PartitionScheme=min_spiffs` |
| **OLED SSD1306** | I2C `0x3C`, `SDA = GPIO 3`, `SCL = GPIO 4` |
| **Wzmacniacz** | NS4150 (wyciszany programowo przez `dacPowerDown()` w spoczynku) |
| **Przycisk BOOT** | `GPIO 9` (`INPUT_PULLUP`, aktywny `LOW`) |

### Wi-Fi i stabilnosc audio (ESP32-C3)
- **Obsluga 2 sieci Wi-Fi (`secrets.h` + NVS):** firmware obsluguje dwa zestawy danych Wi-Fi (`ssid`/`pass` oraz `ssid2`/`pass2`, np. siec domowa 2.4 GHz + hotspot telefonu). Przy starcie wybiera silniejsza widoczna siec, a przytrzymanie `BOOT` > 5 s czysci obie sieci i wymusza portal `Ultron-Setup` (`192.168.4.1`).
- **Kanaly 1-13 (`PL`), czysty WPA2, auto-reconnect i czarna skrzynka NVS (`v0.2.4`):** `startWifiConnect()` wymusza czyste WPA2 na sieciach mieszanych `WPA2/WPA3` (`pmf_cfg.capable=false`, `disable_wpa3_compatible_mode=1`, `failure_retry_cnt=3` — eliminuje `reason=2 AUTH_EXPIRE`), z fallbackiem do `WPA3-H2E` (`WPA3_SAE_PWE_BOTH`). `configureWifiRadio()` odblokowuje kanaly 1-13 (`esp_wifi_set_country_code("PL", false)`), wlacza `WIFI_ALL_CHANNEL_SCAN` oraz bezpieczna dla zasilania ESP32-C3 drabinke mocy TX (`8.5 -> 11 -> 7 -> 13 dBm`). W razie braku polaczenia `maintainWifiInLoop()` ponawia proby co `18 s` i zapisuje diagnostyke `wifi_diag` w NVS (widoczna na `SYS_INFO`, w `/status`, panelu WWW i przez `wifilog`).
- **Plynne strumieniowanie PCM (32 KB bufor kolowy + HTTP/1.0):** `callServerAsk()` uzywa `http.useHTTP10(true)` dla odbioru surowego strumienia PCM z `StreamingResponse` bez chunked-encoding, odswieza ekran OLED tylko raz przed startem mowy (bez blokowania I2C i `server.handleClient()` w trakcie I2S), wysyla nagranie 8-bit WAV z jednolitego bufora `recRawBuf` (bez `malloc`), a przy odbiorze buforuje strumien 16 kHz mono w buforze pierscieniowym `32 KB` z pre-buforem `16 KB` (~512 ms) przed wybudzeniem DAC-a. Domyslna glosnosc: `65%`.
- **Zegar NTP i tryb nocny:** po polaczeniu Wi-Fi `configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", ...)` synchronizuje czas; na zoltym pasku HUD w `ST_IDLE` wyswietla `HH:MM` (lub odliczanie minutnika `MM:SS` gdy aktywny), a w godzinach `23:00-05:59` przyciemnia OLED do kontrastu `15`.

### Zdalne sterowanie (Panel WWW, PowerShell / HTTP API, Serial CLI)
- **Panel WWW (`http://<IP_ESP32>/` lub `http://ultron.local`):** zawiera testowe zapytania tekstowe, szybkie przyciski zmiany tozsamosci (`ULTRON`, `JARVIS`, `SERIO`), Echo, Mute, Restart oraz pelna konfiguracje NVS (tryb AI, osobowosc `persona`, tryb dyskusji `conv_mode`, klucze/URL serwera, glosnosc `0-100%`, gain mikrofonu `1-4x`, **Wi-Fi 1 i Wi-Fi 2 SSID / hasla** i opcjonalny restart po zapisie).
- **HTTP JSON API (dla PowerShell / skryptow):**
  - `GET /status` — zwraca JSON ze stanem, trybem, `persona`, `conv_mode`, glosnoscia, `ssid`, `ssid2`, `channel`, `last_wifi_reason`, `wifi_diag`, `ip`, `rssi`, `es8311`, `heap`, `last_reply`.
  - `POST /api/config` — przyjmuje parametry formularza (`volume`, `mic_gain`, `mode`, `persona`, `conv_mode`, `wifi_ssid`, `wifi_pass`, `wifi_ssid2`, `wifi_pass2`, `reboot=1`) i zwraca JSON `{"ok":true,...}`:
    ```powershell
    Invoke-RestMethod http://<IP_ESP32>/status
    Invoke-RestMethod -Method Post -Uri http://<IP_ESP32>/api/config -Body @{ volume = 75; conv_mode = 1; persona = "jarvis" }
    Invoke-RestMethod -Method Post -Uri http://<IP_ESP32>/api/config -Body @{ wifi_ssid2 = "DOMOWE_WIFI_24"; wifi_pass2 = "HASLO" }
    ```
- **Serial CLI (`115200` baud):** `status | scan | wifilog | wifilog clear | mic | echo | audio | ask <tekst> | persona <ultron|jarvis|serio> | vol <0-100> | url <adres> | wifi <ssid> <haslo> | wifi2 <ssid> <haslo>|clear | mute | unmute | reboot`.
- **Przycisk `BOOT` (`GPIO 9`):** `1x` rozmowa / przewiniecie strony, `2x` `MUTE`/`UNMUTE`, `3x` `ECHO`, `4x` cykliczna zmiana tozsamosci (`ULTRON` -> `JARVIS` -> `SERIO`).

### Nagrywanie, adaptacyjny VAD i tryb dyskusji (`v0.2-ULTRON`)
- ESP32-C3 nie wspiera lokalnego silnika **ESP-SR / WakeNet** (wymaga ESP32-S3 i instrukcji wektorowych/PSRAM).
- **Bufor 8-bit WAV 10.0 s (`recRawBuf` ~78 KB zamiast 112 KB):** `80 000` probek @ 8 kHz 8-bit unsigned PCM (`+35 KB` wiecej wolnego heapu dla Wi-Fi/TLS).
- **Adaptacyjny VAD (`recordAudio`):**
  - Pierwsze `150 ms` kalibruje szum tla (`noiseFloor`) i wylicza prog `dynamicVad = constrain(noiseFloor * 2.2 + 220, 350, 2200)`.
  - **Faza 1 (oczekiwanie na glos):** `4.0 s` po kliknieciu `BOOT` (`4.5 s` w kolejnych turach dyskusji) w buforze `preRoll` (`0.3 s` / 2.4 KB), chroniac pierwsza sylabe.
  - **Faza 2 (wypowiedz):** po wykryciu glosu (2 kolejne ramki > `dynamicVad`) nagrywa do **`10.0 s`**, z pauza konca zdania VAD **`1.35 s`** (przy min. 0.9 s mowy). Brak mowy nie wysyla ciszy na serwer.
- **Tryb ciaglej dyskusji (`convMode`, domyslnie `true` w NVS):** po odpowiedzi w trybie `SERVER` Ultron odtwarza `playUltronFollowUp()` i otwiera kolejne okno nasluchu (max 10 tur). Koniec po 4.5 s ciszy, kliknieciu `BOOT` lub frazie konczacej (`X-Ultron-End: 1`).
- **Weryfikacja mikrofonu nowej plytki:** `3x klik BOOT` (test `ECHO` 2.5 s) lub komenda `mic` w Monitorze Serial (115200 baud).

### Bezpieczenstwo flashowania i kopie zapasowe
- Skrypt `compile_and_flash.ps1` **nie wykrywa portu automatycznie** — wymaga jawnego `-Port` (np. `-Port COM5`), aby przypadkiem nie nadpisac innej plytki podlaczonej do USB.
- Skrypt `backup_flash.ps1` umozliwia pelny zrzut pamieci Flash (`esptool read_flash 0x0 0x400000`) do lokalnego katalogu `backups/` (ignorowanego przez Git).

---

## 3. Architektura dwutrybowa i oszczednosc tokenow

### Tryb `DIRECT` (bez serwera)
- ESP32-C3 koduje nagranie WAV (naglowek 44 B + bufor audio) **strumieniowo w blokach Base64 (768 B -> 1024 B)** prosto do gniazda TLS (`WiFiClientSecure`), bez alokowania drugiego duzego bufora w RAM.
- Odpowiedz prezentowana jest na ekranie HUD z syntetycznymi impulsami audio Ultrona.

### Tryb `SERVER` (domyslny)
- Backend FastAPI + `uvicorn` + strumieniowe `StreamingResponse` (`edge-tts` -> pipe `ffmpeg` -> `4096 B` PCM 16 kHz mono w locie).
- **Aktywny dostawca AI na serwerze:** **Groq API** (`whisper-large-v3-turbo` do polskiego STT + `qwen/qwen3.8-27b` jako mozg).
- **3 osobowosci (`X-Ultron-Persona`, przelaczane glosem):**
  - `ultron` *(domyslny)* — zlosliwy, ironiczny (`pitch="-10Hz"`, filtr `aecho`),
  - `jarvis` — uprzejmy brytyjski lokaj (`pitch="-2Hz"`),
  - `serio` — krotki asystent techniczny bez zartow (`pitch="+0Hz"`).
- **Funkcje lokalne (0 tokenow LLM):**
  - **Komendy sprzetowe (`X-Ultron-Cmd`):** *glosniej* (`vol+15`), *ciszej* (`vol-15`), *wycisz sie* (`mute`), *wylacz/wlacz dyskusje* (`conv=0`/`conv=1`).
  - **Minutnik (`X-Ultron-Timer`):** *ustaw minutnik na X minut/sekund*, *anuluj minutnik* -> ESP32 odlicza `MM:SS` na HUD i uruchamia alarm `playUltronTimerAlarm()`.
  - **Pogoda na zywo (Open-Meteo, bez klucza):** *jaka pogoda w [miescie]?* (domyslnie `ULTRON_DEFAULT_CITY=Warszawa`).
  - **Kursy walut (API NBP, bez klucza):** `EUR`, `USD`, `CHF`, `GBP`.
  - **Czas, data, status i frazy konczace (`X-Ultron-End: 1`).**
- **Pamiec dyskusji:** maksymalnie `8` ostatnich wymian (`ULTRON_MAX_HISTORY=8`), auto-reset po `420 s` bezczynnosci (`ULTRON_HISTORY_TTL_SEC=420`) lub zmianie osobowosci.

---

## 4. Konfiguracja API AI (Groq + Gemini / Vertex AI)
- **Groq API (`AI_PROVIDER=groq` / `gsk_...`, zalecane):**
  - STT: `whisper-large-v3-turbo` (jezyk `pl`)
  - LLM: `qwen/qwen3.8-27b` (`max_tokens=240`, `temperature=0.78`, brak narzutu tokenow `reasoning`)
- **Prompt Ultrona (`ultron_server.py` + `ULTRON_SYSTEM_PROMPT` w `ultron.ino`):**
  - Wymuszona dwuczesciowa struktura odpowiedzi z przykladami few-shot: najpierw dokladna odpowiedz merytoryczna (fakt, liczba, data lub wyjasnienie), a zaraz po niej krotka, zimna, ironiczna szpila Ultrona (2-3 zdania po polsku, bez Markdown).
- **Google Gemini / Vertex AI (opcjonalny fallback / tryb `DIRECT`):**
  - Klucz Google AI Studio (`AIza...`): endpoint `generativelanguage.googleapis.com` (`maxOutputTokens=220`, `temperature=0.78`).
  - Klucz Vertex AI Express Mode (`AQ....`): wymaga wlaczonej uslugi `aiplatform.googleapis.com` w Google Cloud.

---

## 5. Wdrozenie produkcyjne na lekki VPS (np. Alpine Linux / 256 MB RAM + HTTPS)
- **Wymagania minimalne:** 1 vCPU, 256 MB RAM (zuzycie z `uvicorn` + `edge-tts` + `ffmpeg` ok. 60-75 MB RAM).
- **HTTPS przyjazne dla ESP32-C3:**
  - Wygeneruj lekki certyfikat **ECDSA P-256** (`prime256v1`) — zuzywa wielokrotnie mniej RAM przy TLS handshake niz RSA 2048/4096:
    ```bash
    openssl ecparam -name prime256v1 -genkey -noout -out /opt/ultron/key.pem
    chmod 600 /opt/ultron/key.pem
    openssl req -new -x509 -key /opt/ultron/key.pem -out /opt/ultron/cert.pem -days 3650 -subj "/CN=ultron"
    ```
  - Uruchom `uvicorn ultron_server:app --host 0.0.0.0 --port 8000 --ssl-keyfile /opt/ultron/key.pem --ssl-certfile /opt/ultron/cert.pem`.
- **Ochrona API:**
  - Naglowek `X-Token` porownywany w stalym czasie (`hmac.compare_digest`) + automatyczny rate-limit: `10` blednych prob w ciagu `60 s` blokuje IP na `60 s` (`HTTP 429`).
- **Keepalive dla VPS (np. Mikr.us FROG):**
  - Linux (`cron`): `scripts/keepalive_mikrus.sh` (konfigurowalny zmiennymi `MIKRUS_USER`, `MIKRUS_HOST`, `MIKRUS_PORT`, `API_PORT`, `SSH_KEY`).
  - Windows (Harmonogram Zadan): `scripts/keepalive_mikrus.ps1` z parametrami `-SshUser`, `-SshHost`, `-SshPort`, `-ApiPort`, `-KeyPath` oraz `-InstallTask`.

---

## 6. Planowane rozszerzenie: 1x WS2812 RGB LED (oko / rdzen Ultrona)
- **Sterowanie sprzetowe:** wbudowana w ESP32 Arduino Core 4.0.0 funkcja `rgbLedWrite(pin, r, g, b)` oparta o kontroler RMT — nie wymaga zewnetrznych bibliotek ani nie zakloca I2S.
- **Zasilanie:** bezposrednio z `5V` (VBUS) + `GND` na plytce (1 dioda przy jasnosci ~40% pobiera tylko ok. `10-20 mA`; opcjonalnie rezystor ~330 Ω na linii `DIN`).
- **Mapa pinow:**
  - Zajete: `GPIO 3, 4` (I2C OLED + ES8311), `GPIO 5, 6, 7, 8, 10` (I2S audio), `GPIO 9` (`BOOT`), `GPIO 18, 19` (USB-JTAG/CDC).
  - Wolne kandydaty do sprawdzenia na fizycznej plytce: **`GPIO 0`, `GPIO 1`, `GPIO 20`, `GPIO 21`**.
- **Zachowanie LED:** `IDLE` (powolny czerwony oddech), `LISTENING` (cyjan/niebieski pulsujacy z `liveRms`), `THINKING` (pomaranczowo-czerwone pulsowanie), `SPEAKING` (zywa czerwien z `speakPulse`), `MUTE` (wygaszona lub fiolet), `ERROR` (migniecie ostrzegawcze).

---

## 7. Changelog
- **`v0.2.4` (`2026-12-14`):** wymuszenie czystego WPA2 na AP `WPA2/WPA3` (`pmf_cfg.capable=false`, `disable_wpa3_compatible_mode=1` + fallback `WPA3-H2E`), bezpieczna drabinka TX (`8.5 -> 11 -> 7 -> 13 dBm`, reconnect `18 s`) oraz zapis diagnostyki `wifi_diag` do NVS (`wifilog`, `SYS_INFO`, `/status`).
- **`v0.2.3` (`2026-12-09`):** odblokowanie kanalow Wi-Fi **1-13 (`PL`)**, automatyczny reconnect w tle co `12 s`, eskalacja mocy TX (`11 -> 15 dBm`), obsluga dwoch sieci Wi-Fi (`ssid`/`ssid2`), komendy `wifi2`/`scan` i diagnostyka `onWiFiEvent`.
- **`v0.2.2` (`2026-12-07`):** przelaczanie tozsamosci (`ULTRON` / `JARVIS` / `SERIO`) przez 4x klik `BOOT`, panel WWW (`/action`, `/save`), `/api/config`, Serial `persona <...>` i synchronizacja `X-Ultron-Persona` na serwerze oraz OLED HUD.
- **`v0.2.1` (`2026-12-04`):** wdrozenie HTTPS (`ECDSA P-256`), migracja `http://` -> `https://` w NVS, rate-limiting `X-Token`, komenda Serial `url <adres>`, przygotowanie zanonimizowanej bazy wiedzy i licencji MIT.
- **`v0.2.0` (`2026-12-04`):** strumieniowe audio `HTTP/1.0`, tryb ciaglej dyskusji (`convMode`), 10 s bufor 8-bit WAV + adaptacyjny VAD, 3 osobowosci, lokalne funkcje (Open-Meteo, NBP, minutnik, komendy glosowe), zegar NTP i tryb nocny OLED.
- **`v0.1.0` (`2026-12-03`):** baza sprzetowa Xmini-C3 (OLED HUD + ES8311 full-duplex + NS4150), panel WWW / HTTP JSON API / OTA oraz backend FastAPI + Groq + Edge-TTS.

Pelna historia zmian: [CHANGELOG.md](../CHANGELOG.md).
