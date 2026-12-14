# ULTRON — Sarkastyczny Asystent Glosowy AI na Xmini-C3 (ESP32-C3)

> **Projekt:** Ultron Assist (`Ultron_Assist`)  
> **Wersja:** `v0.2.4` (`v0.2.4-ULTRON`)  
> **Autor:** `zalewskig` (`zalewskig@tlen.pl`)  
> **Ostatnia modyfikacja:** `2026-12-14`

Kieszonkowy asystent glosowy w stylu **Jarvis / Ultron** dla plytki **Xmini-C3** (ESP32-C3 + OLED SSD1306 128x64 Yellow-Blue + kodek audio ES8311 + wzmacniacz NS4150).

Projekt dziala w dwoch trybach:
1. **Tryb `SERVER` (domyslny — pelny glos Ultrona i pamiec rozmowy):** ESP32 laczy sie po HTTPS/HTTP z lekkim serwerem Python (`server/ultron_server.py` / Docker), ktory laczy lokalny router komend (0 tokenow), **Groq API** (`whisper-large-v3-turbo` STT + `qwen/qwen3.8-27b` LLM) lub **Gemini API** oraz strumieniowy **Edge-TTS (`pl-PL-MarekNeural`)** z metalicznym filtrem glosu Ultrona, 3 osobowosciami (`ultron`, `jarvis`, `serio`), pogoda na zywo, kursami NBP, minutnikiem glosowym, zegarem NTP i trybem ciaglej dyskusji.
2. **Tryb `DIRECT` (bez serwera):** ESP32 wysyla nagrany glos (WAV Base64) bezposrednio do **Google Gemini 2.5 Flash API** i wyswietla odpowiedzi Ultrona na ekranie HUD z syntetycznymi efektami dzwiekowymi.

---

## 1. Sprzet (Xmini-C3)

| Podzespol | Pinout / Adres |
| :--- | :--- |
| **OLED SSD1306 128x64** | I2C `0x3C`, `SDA = GPIO 3`, `SCL = GPIO 4` |
| **Kodek ES8311** | I2C `0x18`, `MCLK = GPIO 10`, `BCLK = GPIO 8`, `WS = GPIO 6`, `DOUT = GPIO 5`, `DIN = GPIO 7` |
| **Wzmacniacz** | NS4150 (wyciszany programowo w spoczynku) |
| **Przycisk BOOT** | `GPIO 9` (`INPUT_PULLUP`, aktywny `LOW`) |

**Flagi kompilacji (`arduino-cli`):**
`esp32:esp32:esp32c3:CDCOnBoot=cdc,FlashFreq=40,FlashMode=dio,FlashSize=4M,PartitionScheme=min_spiffs`

---

## 2. Szybki start (Firmware ESP32-C3)

### Krok 1: Sekrety i kompilacja
1. Skopiuj `firmware/ultron/secrets.example.h` jako `firmware/ultron/secrets.h` i uzupelnij wlasne klucze/tokeny (lub pozostaw placeholdery i skonfiguruj je pozniej przez panel WWW).
2. Podlacz plytke do USB i sprawdz jej port COM (np. `COM5`).
3. W razie potrzeby zrob kopie zapasowa oryginalnego flasha plytki:
   ```powershell
   .\backup_flash.ps1 -Port COM5
   ```
4. Skompiluj i wgraj firmware na plytke:
   ```powershell
   .\compile_and_flash.ps1 -Port COM5
   ```

### Krok 2: Pierwsza konfiguracja Wi-Fi i test plytki
1. Przy pierwszym starcie (jesli nie podano Wi-Fi w `secrets.h`) plytka uruchomi punkt dostepowy **`Ultron-Setup`** (`192.168.4.1`). Podaj dane glownej sieci Wi-Fi (2.4 GHz, kanaly 1-13 PL), opcjonalnie drugiej sieci zapasowej (`Wi-Fi 2`) oraz adres serwera / klucz API.
2. **Test mikrofonu:** kliknij **3x przycisk BOOT** (tryb Echo — nagra 2.5 s i odtworzy z glosnika) lub w Monitorze Serial wpisz `mic`.
3. **Rozmowa z Ultronem:** kliknij **1x przycisk BOOT**, powiedz pytanie (do 10 s, adaptacyjny VAD automatycznie wykrywa poczatek i koniec mowy) i poczekaj na odpowiedz glosowa oraz tekst na HUD! W trybie ciaglej dyskusji po odpowiedzi Ultron otwiera kolejne okno nasluchu (max 10 tur).

---

## 3. Uruchomienie serwera (`server/ultron_server.py`)

### Docker (lokalnie lub na VPS)
```bash
cd server
cp .env.example .env
# Uzupelnij GROQ_API_KEY (lub GEMINI_API_KEY) oraz wygeneruj silny ULTRON_SERVER_TOKEN w .env
docker build -t ultron-server .
docker run -d -p 8000:8000 --env-file .env --name ultron-server ultron-server
```

### Uvicorn + opcjonalny HTTPS (ECDSA P-256, zalecane na VPS)
ESP32-C3 z ograniczona pamiecia RAM najlepiej wspolpracuje z lekkim certyfikatem **ECDSA P-256**:
```bash
cd server
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt
cp .env.example .env

# Opcjonalnie: samopodpisany certyfikat ECDSA P-256 (10 lat)
openssl ecparam -name prime256v1 -genkey -noout -out key.pem
chmod 600 key.pem
openssl req -new -x509 -key key.pem -out cert.pem -days 3650 -subj "/CN=ultron"

# Uruchomienie z HTTPS (lub bez flag --ssl-* dla HTTP w sieci lokalnej)
set -a && source .env && set +a
uvicorn ultron_server:app --host 0.0.0.0 --port 8000 --ssl-keyfile key.pem --ssl-certfile cert.pem
```
Nastepnie otworz panel WWW plytki (`http://<IP_ESP32>/` lub `http://ultron.local/`), upewnij sie ze tryb to **`SERVER`**, i wpisz adres (`https://...`) oraz `ULTRON_SERVER_TOKEN`.

---

## 4. Funkcje i obsluga przycisku `BOOT` (`GPIO 9`)

| Sekwencja | Dzialanie |
| :--- | :--- |
| **1x klik** *(w spoczynku)* | Nagrywanie pytania glosowego (do 10 s, VAD) -> wysylka do serwera / Gemini |
| **1x klik** *(w trakcie odpowiedzi / dyskusji)* | Przewiniecie strony tekstu lub przerwanie / powrot do `IDLE` |
| **2x klik** | Wyciszenie (`MUTE` / `UNMUTE`) |
| **3x klik** | Lokalny test mikrofonu `ECHO` (2.5 s nagrywania -> odtworzenie) |
| **4x klik** | Cykliczna zmiana tozsamosci (`ULTRON` -> `JARVIS` -> `SERIO`, zapis w NVS) |
| **Przytrzymanie 2-4 s** | Ekran `SYS_INFO` (IP, RSSI, heap, ES8311, tryb, klucz) |
| **Przytrzymanie > 5 s** | Reset Wi-Fi w NVS i uruchomienie portalu `Ultron-Setup` |

### Funkcje glosowe serwera (0 tokenow LLM + AI)
- **3 osobowosci:** powiedz *„tryb ultron”*, *„tryb jarvis”* albo *„tryb serio”* (lub przelaczaj 4x klik / panelem WWW / Serialem).
- **Pogoda na zywo (Open-Meteo):** *„jaka pogoda w [miescie]?”*.
- **Kursy walut (API NBP):** `EUR`, `USD`, `CHF`, `GBP`.
- **Minutnik glosowy:** *„ustaw minutnik na 5 minut”*, *„anuluj minutnik”* (odliczanie `MM:SS` na zoltym pasku HUD + alarm).
- **Komendy sprzetowe:** *„glosniej”*, *„ciszej”*, *„wycisz sie”*, *„wylacz dyskusje”* / *„wlacz dyskusje”*.
- **Zegar NTP i tryb nocny:** automatyczne przyciemnienie ekranu OLED w godzinach `23:00-05:59`.

---

## 5. Komendy diagnostyczne Serial (`115200` baud) oraz HTTP API
- **Serial CLI:** `status`, `scan`, `wifilog`, `wifilog clear`, `mic`, `echo`, `audio`, `ask <pytanie>`, `persona <ultron|jarvis|serio>`, `vol <0-100>`, `url <adres>`, `wifi <ssid> <haslo>`, `wifi2 <ssid> <haslo>|clear`, `mute`, `unmute`, `reboot`
- **HTTP API plytki:** `GET /status` (`ssid`, `ssid2`, `channel`, `last_wifi_reason`, `wifi_diag`, ...), `POST /api/config` (`persona`, `mode`, `volume`, `conv_mode`, `wifi_ssid`, `wifi_ssid2`, ...), OTA `/update`


---

## 6. Licencja i autor
Projekt udostepniany jest jako open-source na licencji **MIT License** ([LICENSE](LICENSE)) — mozna z niego swobodnie korzystac, modyfikowac i rozpowszechniac pod warunkiem zachowania informacji o autorze oraz tresci licencji:
- **Autor:** `zalewskig` (`zalewskig@tlen.pl`)

---

## 7. Changelog
- **`v0.2.4` (`2026-12-14`):** wymuszenie czystego WPA2 na sieciach mieszanych `WPA2/WPA3` (`pmf_cfg.capable=false`, `disable_wpa3_compatible_mode=1` z fallbackiem `WPA3-H2E`), bezpieczna drabinka mocy TX (`8.5 -> 11 -> 7 -> 13 dBm`, reconnect `18 s`) oraz zapis diagnostyki Wi-Fi (`wifi_diag`, `wifilog`, `SYS_INFO`, `/status`) do NVS.
- **`v0.2.3` (`2026-12-09`):** odblokowanie kanalow Wi-Fi **1-13 (`PL`)**, automatyczny reconnect w tle co `12 s`, eskalacja mocy TX (`11 dBm -> 15 dBm`), obsluga dwoch sieci Wi-Fi (`wifi_ssid` / `wifi_ssid2`, `secrets.h`, `Ultron-Setup`, `wifi2`, `scan`) oraz diagnostyka `onWiFiEvent` (`channel`, `last_wifi_reason`).
- **`v0.2.2` (`2026-12-07`):** przelaczanie tozsamosci (`ULTRON` / `JARVIS` / `SERIO`) z poziomu 4x klik `BOOT`, szybkich przyciskow i formularza w panelu WWW, `/api/config`, Serial `persona <...>` oraz synchronizacja naglowka `X-Ultron-Persona` na serwerze i OLED HUD.
- **`v0.2.1` (`2026-12-04`):** obsluga HTTPS (`ECDSA P-256`) dla `ultron-server`, automatyczna migracja URL `http://` -> `https://` w NVS, rate-limiting `X-Token` (`429` po `10` blednych probach), komenda Serial `url <adres>`, publiczne wydanie na licencji MIT.
- **`v0.2.0` (`2026-12-04`):** strumieniowy pipe TTS po `HTTP/1.0`, tryb ciaglej dyskusji (`convMode`), 10 s nagrywanie 8-bit WAV + adaptacyjny VAD, 3 osobowosci (`ultron`, `jarvis`, `serio`), pogoda Open-Meteo, kursy NBP, minutnik glosowy, zegar NTP z trybem nocnym OLED.
- **`v0.1.0` (`2026-12-03`):** pierwsza wersja firmware dla Xmini-C3 (OLED HUD, ES8311 full-duplex, panel WWW, OTA) oraz backendu `ultron_server.py` (Groq + Edge-TTS).

Pelna historia zmian: [CHANGELOG.md](CHANGELOG.md).
