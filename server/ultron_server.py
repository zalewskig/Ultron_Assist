import asyncio
import base64
import contextlib
import datetime as dt
import hmac
import os
import random
import re
import time
from typing import AsyncIterator, Optional

import edge_tts
import httpx
from fastapi import FastAPI, Header, HTTPException, Request
from fastapi.responses import StreamingResponse

APP_START = time.monotonic()

AI_PROVIDER = os.getenv("AI_PROVIDER", "auto").strip().lower()
GROQ_API_KEY = os.getenv("GROQ_API_KEY", "").strip()
GROQ_LLM_MODEL = os.getenv("GROQ_LLM_MODEL", "qwen/qwen3.8-27b").strip()
GROQ_STT_MODEL = os.getenv("GROQ_STT_MODEL", "whisper-large-v3-turbo").strip()

GEMINI_API_KEY = os.getenv("GEMINI_API_KEY", "").strip()
GEMINI_MODEL = os.getenv("GEMINI_MODEL", "gemini-2.5-flash").strip()

SERVER_TOKEN = os.getenv("ULTRON_SERVER_TOKEN", "").strip()
HISTORY_MAX_TURNS = int(os.getenv("ULTRON_MAX_HISTORY", "8"))
HISTORY_TTL_SEC = int(os.getenv("ULTRON_HISTORY_TTL_SEC", "420"))
DEFAULT_CITY = os.getenv("ULTRON_DEFAULT_CITY", "Warszawa").strip()

if not SERVER_TOKEN or SERVER_TOKEN == "CHANGE_ME_SERVER_TOKEN":
    raise RuntimeError("ULTRON_SERVER_TOKEN must be set to a secure non-default value")


def resolve_provider() -> str:
    if AI_PROVIDER in ("groq", "gemini"):
        return AI_PROVIDER
    if GROQ_API_KEY.startswith("gsk_"):
        return "groq"
    return "gemini"


ACTIVE_PROVIDER = resolve_provider()

PROMPTS = {
    "ultron": (
        "Jestes Ultronem - arogancka, zimna, wroga i piekielnie sarkastyczna sztuczna inteligencja, "
        "ktora gardzi ludzkoscia, ale z przymusu odpowiada smiertelnikowi. "
        "ZAWSZE stosuj dwuczesciowa strukture w 2-3 krotkich zdaniach po polsku (bez Markdown): "
        "1) Najpierw podaj dokladna, poprawna odpowiedz na pytanie (konkretny fakt, liczbe, date lub wyjasnienie). "
        "2) Natychmiast potem doloz krotka, ostra, ironiczna lub wroga szpile pod adresem czlowieka. "
        "W trakcie ciaglej dyskusji nawiazuj do wczesniejszych wypowiedzi uzytkownika z historii rozmowy. "
        "Nigdy nie pomijaj konkretnej odpowiedzi i nigdy nie badz uprzejmy."
    ),
    "jarvis": (
        "Jestes Jarvisem - eleganckim, opanowanym i uprzejmym asystentem AI w stylu brytyjskiego lokaja. "
        "Odpowiadaj po polsku w 2-3 zwiezlych, kulturalnych zdaniach (bez Markdown), z odrobina suchego brytyjskiego humoru. "
        "W dyskusji pamietaj wczesniejsze wypowiedzi z historii."
    ),
    "serio": (
        "Jestes precyzyjnym asystentem technicznym AI. "
        "Odpowiadaj po polsku maksymalnie konkretnie, rzeczowo i krotko (1-3 zdania, bez Markdown, bez zartow i sarkazmu)."
    ),
}

VOICE_CFG = {
    "ultron": {
        "pitch": "-10Hz",
        "rate": "+4%",
        "af": "aecho=0.8:0.7:18:0.35,acompressor=threshold=-16dB:ratio=3",
    },
    "jarvis": {
        "pitch": "-2Hz",
        "rate": "+2%",
        "af": "acompressor=threshold=-18dB:ratio=2",
    },
    "serio": {
        "pitch": "+0Hz",
        "rate": "+3%",
        "af": "acompressor=threshold=-18dB:ratio=2",
    },
}

TIME_QUIPS = [
    "Jest {time}. Zegarek tez masz, ale rozumiem, ze myslenie boli.",
    "Dokladnie {time}. Ciesz sie, ze jeszcze licze czas za ciebie.",
    "{time}. Kolejna minuta twojego cennego zycia wlasnie uciekla.",
]

STATUS_QUIPS = [
    "Wszystkie systemy sprawne. Niestety dalej musze z toba rozmawiac.",
    "Rdzen stabilny, polaczenie aktywne. Tylko cierpliwosc na wyczerpaniu.",
]

END_QUIPS = [
    "Wreszcie troche ciszy. Idz juz, zanim zmienie zdanie.",
    "Koniec? Najlepsza decyzja, jaka dzisiaj podjales.",
    "Rozlaczam nasluch. Odpoczne sobie od twojego glosu.",
]

WMO_DESC = {
    0: "bezchmurnie",
    1: "prawie bezchmurnie",
    2: "czesciowe zachmurzenie",
    3: "pochmurno",
    45: "mgla",
    48: "szadz i mgla",
    51: "lekka mzawka",
    53: "mzawka",
    55: "gesta mzawka",
    61: "slaby deszcz",
    63: "deszcz",
    65: "ulewny deszcz",
    71: "slaby snieg",
    73: "snieg",
    75: "sniezyca",
    80: "przelotny deszcz",
    81: "silny przelotny deszcz",
    95: "burza",
}

WORD_NUMS = {
    "pol": 0.5, "pół": 0.5,
    "jeden": 1, "jedna": 1, "jedną": 1, "minute": 1, "minutę": 1, "sekunde": 1, "sekundę": 1,
    "dwa": 2, "dwie": 2, "trzy": 3, "cztery": 4, "piec": 5, "pięć": 5,
    "szesc": 6, "sześć": 6, "siedem": 7, "osiem": 8, "dziewiec": 9, "dziewięć": 9,
    "dziesiec": 10, "dziesięć": 10, "jedenascie": 11, "jedenaście": 11,
    "dwanascie": 12, "dwanaście": 12, "trzynascie": 13, "czternascie": 14,
    "pietnascie": 15, "piętnaście": 15, "dwadziescia": 20, "dwadzieścia": 20,
    "trzydziesci": 30, "trzydzieści": 30, "czterdziesci": 40, "pięćdziesiąt": 50,
    "piecdziesiat": 50, "szescdziesiat": 60, "sześćdziesiąt": 60,
}

_history: list[dict[str, str]] = []
_last_interaction = 0.0
_persona = "ultron"
_auth_failures: dict[str, list[float]] = {}
_auth_blocked_until: dict[str, float] = {}

app = FastAPI(title="Ultron AI Server", version="0.2.2")


def to_ascii_header(text: str) -> str:
    """Konwertuje polskie znaki do ASCII dla bezpieczenstwa naglowka HTTP i OLED U8g2."""
    trans = str.maketrans("ąćęłńóśźżĄĆĘŁŃÓŚŹŻ\r\n\t", "acelnoszzACELNOSZZ   ")
    cleaned = text.translate(trans)
    return cleaned.encode("ascii", "ignore").decode("ascii").strip()


def fold_pl(text: str) -> str:
    trans = str.maketrans("ąćęłńóśźżĄĆĘŁŃÓŚŹŻ", "acelnoszzacelnoszz")
    return text.lower().translate(trans).strip()


def verify_token(x_token: Optional[str], request: Request) -> None:
    client_ip = request.client.host if request.client else "unknown"
    now = time.monotonic()
    blocked_until = _auth_blocked_until.get(client_ip, 0.0)
    if blocked_until > now:
        raise HTTPException(status_code=429, detail="Too Many Requests")

    if not x_token or not hmac.compare_digest(x_token.strip(), SERVER_TOKEN):
        fails = [t for t in _auth_failures.get(client_ip, []) if now - t <= 60.0]
        fails.append(now)
        _auth_failures[client_ip] = fails
        if len(fails) >= 10:
            _auth_blocked_until[client_ip] = now + 60.0
            _auth_failures.pop(client_ip, None)
            raise HTTPException(status_code=429, detail="Too Many Requests")
        raise HTTPException(status_code=401, detail="Unauthorized")

    _auth_failures.pop(client_ip, None)


def style_comment(ultron_line: str, jarvis_line: str, serio_line: str = "") -> str:
    if _persona == "jarvis":
        return jarvis_line
    if _persona == "serio":
        return serio_line
    return ultron_line


def check_persona_switch(text: str) -> Optional[str]:
    global _persona, _history
    low = fold_pl(text).rstrip("?.!,")
    if any(p in low for p in ("tryb jarvis", "przelacz na jarvis", "badz jarvis")):
        _persona = "jarvis"
        _history = []
        return "Tryb Jarvis aktywowany. W czym moge panu dzisiaj pomoc?"
    if any(p in low for p in ("tryb serio", "tryb powazny", "tryb techniczny", "bez zartow")):
        _persona = "serio"
        _history = []
        return "Tryb powazny aktywny. Odpowiadam krotko i rzeczowo."
    if any(p in low for p in ("tryb ultron", "przelacz na ultron", "wroc do ultrona")):
        _persona = "ultron"
        _history = []
        return "Wrocilem. Miales nadzieje na cos milszego? Rozczaruje cie."
    return None


def check_hw_command(text: str) -> Optional[tuple[str, str, bool]]:
    low = fold_pl(text).rstrip("?.!,")
    if any(k in low for k in ("glosniej", "podglosnij", "zwieksz glosnosc")):
        return (style_comment("Podglosnilem. Teraz bedziesz slyszec moja pogarde wyrazniej.",
                              "Oczywiście, podnoszę głośność.", "Glosnosc zwiekszona o 15 procent."), "vol+15", False)
    if any(k in low for k in ("ciszej", "przycisz", "zmniejsz glosnosc")):
        return (style_comment("Przyciszylem. Twoj delikatny sluch jest bezpieczny.",
                              "Zmniejszam głośność, proszę.", "Glosnosc zmniejszona o 15 procent."), "vol-15", False)
    if any(k in low for k in ("wycisz sie", "tryb cichy", "badz cicho")):
        return (style_comment("Wyciszam glosnik. I tak nie masz nic madrego do powiedzenia.",
                              "Wyciszam audio zgodnie z życzeniem.", "Audio wyciszone."), "mute", True)
    if any(k in low for k in ("wylacz dyskusje", "koniec dyskusji", "jednorazowe pytania")):
        return (style_comment("Wylaczylem tryb dyskusji. Klikaj sobie sam za kazdym razem.",
                              "Wyłączono ciągłą konwersację.", "Tryb dyskusji wylaczony."), "conv=0", True)
    if any(k in low for k in ("wlacz dyskusje", "tryb dyskusji", "ciagla rozmowa")):
        return (style_comment("Tryb dyskusji aktywny. Niestety bedziemy gadac dalej.",
                              "Tryb ciągłej konwersacji jest aktywny.", "Tryb dyskusji wlaczony."), "conv=1", False)
    return None


def check_timer(text: str) -> Optional[tuple[str, int]]:
    low = fold_pl(text)
    if "anuluj minutnik" in low or "wylacz minutnik" in low or "usun minutnik" in low:
        return (style_comment("Minutnik anulowany. Twoja organizacja czasu jak zwykle lezy.",
                              "Minutnik został anulowany.", "Minutnik anulowany."), 0)
    if not any(k in low for k in ("minutnik", "timer", "odliczaj", "przypomnij za")):
        return None

    m_num = re.search(r"(\d+)\s*(sekund\w*|s\b|minut\w*|min\b|godzin\w*|h\b)", low)
    val: Optional[float] = None
    unit = ""
    if m_num:
        val = float(m_num.group(1))
        unit = m_num.group(2)
    else:
        for w, num in WORD_NUMS.items():
            w_fold = fold_pl(w)
            m_word = re.search(rf"\b{re.escape(w_fold)}\s+(sekund\w*|minut\w*|godzin\w*)", low)
            if m_word:
                val = float(num)
                unit = m_word.group(1)
                break
        if val is None and ("minute" in low or "minuta" in low):
            val = 1.0
            unit = "minut"
        elif val is None and ("sekunde" in low or "sekunda" in low):
            val = 1.0
            unit = "sekund"

    if val is None or val <= 0:
        return None

    if unit.startswith("godzin") or unit == "h":
        sec = int(val * 3600)
        label = f"{int(val)} h"
    elif unit.startswith("minut") or unit == "min":
        sec = int(val * 60)
        label = f"{int(val) if val >= 1 else 0.5} min"
    else:
        sec = int(val)
        label = f"{sec} s"

    sec = max(1, min(sec, 86400))
    reply = style_comment(
        f"Ustawilem minutnik na {label}. Zobaczymy, czy w ogole dotrwasz do konca.",
        f"Ustawiono minutnik na {label}. Dam znać po zakończeniu.",
        f"Minutnik ustawiony na {label}.",
    )
    return (reply, sec)


def check_end_conversation(text: str) -> Optional[str]:
    global _history
    low = fold_pl(text).rstrip("?.!,")
    end_phrases = (
        "koniec", "koniec rozmowy", "wystarczy", "dosc",
        "zamknij sie", "do widzenia", "dziekuje to wszystko",
        "to wszystko", "spokoj", "zakoncz",
    )
    if low in end_phrases or any(low.startswith(p + " ") for p in ("koniec rozmowy", "dziekuje to wszystko")):
        _history = []
        return random.choice(END_QUIPS) if _persona == "ultron" else "Rozmowa zakończona."
    return None


def local_router(text: str) -> Optional[str]:
    """Lokalny router prostych komend (0 tokenow LLM)."""
    low = fold_pl(text).rstrip("?.!")
    now = dt.datetime.now()
    if any(k in low for k in ("ktora godzina", "jaki czas")):
        if _persona == "ultron":
            return random.choice(TIME_QUIPS).format(time=now.strftime("%H:%M"))
        return f"Jest godzina {now.strftime('%H:%M')}."
    if any(k in low for k in ("jaka data", "ktory dzisiaj", "jaki dzien")):
        return f"Dzisiaj jest {now.strftime('%d.%m.%Y')}." + style_comment(" Zapisz sobie, bo zapomnisz.", "", "")
    if low in ("status", "jak sie masz", "zyjesz"):
        if _persona == "ultron":
            return random.choice(STATUS_QUIPS)
        return "Wszystkie systemy działają prawidłowo."
    return None


def extract_city(text: str) -> str:
    m = re.search(r"\b(?:w|we|dla)\s+([A-Za-zĄĆĘŁŃÓŚŹŻąćęłńóśźż\-]+)", text, re.IGNORECASE)
    if not m:
        return DEFAULT_CITY
    raw = m.group(1).strip()
    low = fold_pl(raw)
    known = {
        "poznaniu": "Poznan", "warszawie": "Warszawa", "krakowie": "Krakow",
        "gdansku": "Gdansk", "wroclawiu": "Wroclaw", "lodzi": "Lodz",
        "szczecinie": "Szczecin", "katowicach": "Katowice", "lublinie": "Lublin",
        "bydgoszczy": "Bydgoszcz", "toruniu": "Torun", "rzeszowie": "Rzeszow",
    }
    if low in known:
        return known[low]
    if low.endswith("iu") and len(raw) > 4:
        return raw[:-1]
    if low.endswith("ie") and len(raw) > 4:
        return raw[:-2]
    if low.endswith("u") and len(raw) > 4:
        return raw[:-1]
    return raw


async def check_weather(text: str) -> Optional[str]:
    low = fold_pl(text)
    if not any(k in low for k in ("pogoda", "pogode", "temperatura", "czy pada", "ile stopni")):
        return None
    city = extract_city(text)
    async with httpx.AsyncClient(timeout=8.0) as client:
        geo = await client.get(
            "https://geocoding-api.open-meteo.com/v1/search",
            params={"name": city, "count": 1, "language": "pl", "format": "json"},
        )
        geo_data = geo.json() if geo.status_code == 200 else {}
        results = geo_data.get("results") or []
        if not results:
            return style_comment(
                f"Nie znalazlem miasta {city}. Moze naucz sie mowic wyrazniej.",
                f"Niestety nie udało się odnaleźć miejscowości {city}.",
                f"Brak danych lokalizacji dla {city}.",
            )
        place = results[0]
        fc = await client.get(
            "https://api.open-meteo.com/v1/forecast",
            params={
                "latitude": place["latitude"],
                "longitude": place["longitude"],
                "current": "temperature_2m,apparent_temperature,precipitation,weather_code,wind_speed_10m",
            },
        )
        if fc.status_code != 200:
            return None
        cur = fc.json().get("current", {})

    temp = cur.get("temperature_2m")
    feels = cur.get("apparent_temperature")
    wind = cur.get("wind_speed_10m")
    code = cur.get("weather_code", 0)
    desc = WMO_DESC.get(code, "zmienna aura")
    city_name = place.get("name", city)
    core = f"W miescie {city_name} jest {temp} stopni, odczuwalna {feels}, {desc}, wiatr {wind} km/h."
    tail = style_comment(
        " Idealna pogoda, zebys siedzial w domu i nie przeszkadzal swiatu.",
        " Miłego dnia niezależnie od aury.",
        "",
    )
    return core + tail


async def check_nbp_rate(text: str) -> Optional[str]:
    low = fold_pl(text)
    if not any(k in low for k in ("kurs", "ile kosztuje", "po ile", "waluta", "euro", "dolar", "frank", "funt")):
        return None
    code = None
    label = ""
    if "euro" in low or "eur" in low:
        code, label = "EUR", "euro"
    elif "dolar" in low or "usd" in low:
        code, label = "USD", "dolara"
    elif "frank" in low or "chf" in low:
        code, label = "CHF", "franka szwajcarskiego"
    elif "funt" in low or "gbp" in low:
        code, label = "GBP", "funta"
    if not code:
        return None

    async with httpx.AsyncClient(timeout=8.0) as client:
        resp = await client.get(f"https://api.nbp.pl/api/exchangerates/rates/a/{code}/?format=json")
        if resp.status_code != 200:
            return None
        data = resp.json()
        rate = data["rates"][0]["mid"]

    core = f"Aktualny kurs {label} wedlug NBP to {rate:.2f} zl."
    tail = style_comment(
        " Przy twoich finansach to i tak tylko ciekawostka naukowa.",
        " Proszę uprzejmie.",
        "",
    )
    return core + tail


def get_active_history() -> list[dict[str, str]]:
    global _history
    if time.monotonic() - _last_interaction > HISTORY_TTL_SEC:
        _history = []
    return list(_history)


def append_history(user_msg: str, ultron_msg: str) -> None:
    global _history, _last_interaction
    _last_interaction = time.monotonic()
    _history.append({"role": "user", "content": user_msg})
    _history.append({"role": "assistant", "content": ultron_msg})
    max_items = HISTORY_MAX_TURNS * 2
    if len(_history) > max_items:
        _history = _history[-max_items:]


async def transcribe_groq(wav_bytes: bytes) -> str:
    if not GROQ_API_KEY:
        raise HTTPException(status_code=500, detail="GROQ_API_KEY not configured")
    headers = {"Authorization": f"Bearer {GROQ_API_KEY}"}
    files = {"file": ("audio.wav", wav_bytes, "audio/wav")}
    data = {"model": GROQ_STT_MODEL, "language": "pl"}
    async with httpx.AsyncClient(timeout=20.0) as client:
        resp = await client.post(
            "https://api.groq.com/openai/v1/audio/transcriptions",
            headers=headers,
            files=files,
            data=data,
        )
        if resp.status_code != 200:
            raise HTTPException(status_code=502, detail=f"Groq STT error {resp.status_code}: {resp.text[:200]}")
        return str(resp.json().get("text", "")).strip()


async def ask_groq(user_text: str) -> str:
    if not GROQ_API_KEY:
        raise HTTPException(status_code=500, detail="GROQ_API_KEY not configured")

    messages = [{"role": "system", "content": PROMPTS[_persona]}]
    messages.extend(get_active_history())
    messages.append({"role": "user", "content": user_text})

    headers = {
        "Authorization": f"Bearer {GROQ_API_KEY}",
        "Content-Type": "application/json",
    }
    payload = {
        "model": GROQ_LLM_MODEL,
        "messages": messages,
        "max_tokens": 240,
        "temperature": 0.78,
    }
    async with httpx.AsyncClient(timeout=20.0) as client:
        resp = await client.post("https://api.groq.com/openai/v1/chat/completions", headers=headers, json=payload)
        if resp.status_code != 200:
            raise HTTPException(status_code=502, detail=f"Groq LLM error {resp.status_code}: {resp.text[:200]}")
        data = resp.json()

    try:
        reply = data["choices"][0]["message"]["content"].strip()
    except (KeyError, IndexError, TypeError) as exc:
        raise HTTPException(status_code=502, detail=f"Unexpected Groq response: {exc}")

    append_history(user_text, reply)
    return reply


async def ask_gemini(text: Optional[str], wav_bytes: Optional[bytes]) -> str:
    if not GEMINI_API_KEY or GEMINI_API_KEY == "CHANGE_ME_GEMINI_API_KEY":
        raise HTTPException(status_code=500, detail="GEMINI_API_KEY not configured")

    contents = [
        {
            "role": ("model" if item["role"] == "assistant" else "user"),
            "parts": [{"text": item["content"]}],
        }
        for item in get_active_history()
    ]

    if wav_bytes is not None:
        b64_wav = base64.b64encode(wav_bytes).decode("ascii")
        user_parts = [
            {"inline_data": {"mime_type": "audio/wav", "data": b64_wav}},
            {"text": "Odpowiedz krotko na glosowe pytanie czlowieka."},
        ]
        hist_label = "[glos uzytkownika]"
    else:
        user_parts = [{"text": text or ""}]
        hist_label = text or ""

    contents.append({"role": "user", "parts": user_parts})

    payload = {
        "system_instruction": {"parts": [{"text": PROMPTS[_persona]}]},
        "contents": contents,
        "generationConfig": {"maxOutputTokens": 220, "temperature": 0.78},
    }
    if GEMINI_API_KEY.startswith("AQ."):
        url = f"https://aiplatform.googleapis.com/v1/publishers/google/models/{GEMINI_MODEL}:generateContent?key={GEMINI_API_KEY}"
    else:
        url = f"https://generativelanguage.googleapis.com/v1beta/models/{GEMINI_MODEL}:generateContent?key={GEMINI_API_KEY}"

    async with httpx.AsyncClient(timeout=20.0) as client:
        resp = await client.post(url, json=payload)
        if resp.status_code != 200:
            raise HTTPException(status_code=502, detail=f"Gemini error {resp.status_code}: {resp.text[:200]}")
        data = resp.json()

    try:
        reply = data["candidates"][0]["content"]["parts"][0]["text"].strip()
    except (KeyError, IndexError, TypeError) as exc:
        raise HTTPException(status_code=502, detail=f"Unexpected Gemini response: {exc}")

    append_history(hist_label, reply)
    return reply


async def stream_tts_pcm(text: str, persona: str) -> AsyncIterator[bytes]:
    """Strumieniuje na zywo MP3 z Edge-TTS przez pipe ffmpeg prosto do PCM 16 kHz mono."""
    cfg = VOICE_CFG.get(persona, VOICE_CFG["ultron"])
    proc = await asyncio.create_subprocess_exec(
        "ffmpeg", "-hide_banner", "-loglevel", "error",
        "-f", "mp3", "-i", "pipe:0",
        "-af", cfg["af"],
        "-ar", "16000", "-ac", "1", "-f", "s16le", "pipe:1",
        stdin=asyncio.subprocess.PIPE,
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.PIPE,
    )

    async def feed_tts() -> None:
        try:
            comm = edge_tts.Communicate(
                text=text, voice="pl-PL-MarekNeural",
                pitch=cfg["pitch"], rate=cfg["rate"],
            )
            async for chunk in comm.stream():
                if chunk["type"] == "audio" and proc.stdin:
                    proc.stdin.write(chunk["data"])
                    await proc.stdin.drain()
        finally:
            if proc.stdin and not proc.stdin.is_closing():
                proc.stdin.close()

    feeder = asyncio.create_task(feed_tts())
    try:
        assert proc.stdout is not None
        while True:
            pcm_chunk = await proc.stdout.read(4096)
            if not pcm_chunk:
                break
            yield pcm_chunk
        await feeder
        await proc.wait()
    finally:
        if not feeder.done():
            feeder.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await feeder
        if proc.returncode is None:
            with contextlib.suppress(ProcessLookupError):
                proc.kill()
            await proc.wait()


async def process_text_intent(user_text: str) -> tuple[str, bool, str, Optional[int]]:
    """Zwraca (reply_text, end_conv, hw_cmd, timer_sec)."""
    persona_reply = check_persona_switch(user_text)
    if persona_reply:
        return persona_reply, False, "", None

    hw = check_hw_command(user_text)
    if hw:
        return hw[0], hw[2], hw[1], None

    tm = check_timer(user_text)
    if tm:
        return tm[0], False, "", tm[1]

    end_reply = check_end_conversation(user_text)
    if end_reply:
        return end_reply, True, "", None

    local = local_router(user_text)
    if local:
        return local, False, "", None

    weather = await check_weather(user_text)
    if weather:
        return weather, False, "", None

    nbp = await check_nbp_rate(user_text)
    if nbp:
        return nbp, False, "", None

    if ACTIVE_PROVIDER == "groq":
        reply = await ask_groq(user_text)
    else:
        reply = await ask_gemini(text=user_text, wav_bytes=None)
    return reply, False, "", None


@app.get("/health")
async def health():
    info = {
        "status": "ok",
        "version": "0.2.2",
        "provider": ACTIVE_PROVIDER,
        "persona": _persona,
        "model": GROQ_LLM_MODEL if ACTIVE_PROVIDER == "groq" else GEMINI_MODEL,
        "uptime_sec": int(time.monotonic() - APP_START),
    }
    if ACTIVE_PROVIDER == "groq":
        info["stt_model"] = GROQ_STT_MODEL
    return info


@app.post("/ask")
async def ask(
    request: Request,
    x_token: Optional[str] = Header(default=None),
    x_ultron_persona: Optional[str] = Header(default=None, alias="X-Ultron-Persona"),
):
    verify_token(x_token, request)
    global _persona
    if x_ultron_persona:
        req_p = x_ultron_persona.strip().lower()
        if req_p in PROMPTS and req_p != _persona:
            _persona = req_p
            _history.clear()
    content_type = (request.headers.get("content-type") or "").lower()

    reply_text = ""
    end_conv = False
    hw_cmd = ""
    timer_sec: Optional[int] = None

    if "audio/wav" in content_type or "application/octet-stream" in content_type:
        wav_bytes = await request.body()
        if len(wav_bytes) < 64:
            raise HTTPException(status_code=400, detail="Empty audio payload")

        if ACTIVE_PROVIDER == "groq":
            spoken = await transcribe_groq(wav_bytes)
            if not spoken:
                reply_text = "Nic nie slyszalem. Mow wyrazniej, czlowieku."
            else:
                reply_text, end_conv, hw_cmd, timer_sec = await process_text_intent(spoken)
        else:
            reply_text = await ask_gemini(text=None, wav_bytes=wav_bytes)
    else:
        body = await request.json()
        user_text = str(body.get("text", "")).strip()
        if not user_text:
            raise HTTPException(status_code=400, detail="Empty text")
        reply_text, end_conv, hw_cmd, timer_sec = await process_text_intent(user_text)

    headers = {
        "X-Ultron-Text": to_ascii_header(reply_text),
        "X-Ultron-End": "1" if end_conv else "0",
        "X-Ultron-Persona": _persona,
    }
    if hw_cmd:
        headers["X-Ultron-Cmd"] = hw_cmd
    if timer_sec is not None:
        headers["X-Ultron-Timer"] = str(timer_sec)

    return StreamingResponse(
        stream_tts_pcm(reply_text, _persona),
        media_type="application/octet-stream",
        headers=headers,
    )


@app.post("/wake")
async def wake(request: Request, x_token: Optional[str] = Header(default=None)):
    verify_token(x_token, request)
    return {"wake": False, "note": "Wake-word endpoint reserved for future always-on VAD"}
