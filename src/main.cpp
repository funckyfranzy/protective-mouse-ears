// Protective Mouse Ears – Firmware für ESP32-C3 Super Mini + WS2812B
//
// Liest die Muster aus data/muster.json (Format: MUSTER.md) und spielt sie ab.
// Bedienung zum Testen:
//   - BOOT-Knopf: nächstes Muster
//   - Serielle Konsole (115200): "hilfe" eintippen
// Später dazu: Bluetooth-Steuerung vom Handy, Bewegungssensor.

#include <Arduino.h>
#include <ArduinoJson.h>
#include <FastLED.h>
#include <Preferences.h>
#include <NimBLEDevice.h>
#include <Wire.h>

#include <algorithm>
#include <vector>

#if __has_include("geheim.h")
#include "geheim.h"
#else
#error "src/geheim.h fehlt: src/geheim.beispiel.h nach src/geheim.h kopieren und eine PIN eintragen"
#endif

#define BLE_NAME "Mausohren"
#define SERVICE_UUID "6d6f7573-6565-6172-7300-000000000001"
#define CMD_UUID "6d6f7573-6565-6172-7300-000000000002"     // Handy -> Ohren: Befehle als Text
#define STATUS_UUID "6d6f7573-6565-6172-7300-000000000003"  // Ohren -> Handy: Status als JSON

#define LED_PIN 4
#define KNOPF_PIN 9  // BOOT-Knopf auf der Platine
#define SDA_PIN 8    // MPU-6050 (GPIO 8 = auch blaue LED auf der Platine)
#define SCL_PIN 7
#define MPU_ADDR 0x68
#define MAX_LEDS 300  // so viele werden immer angesteuert (Messmodus zeigt alle)
#define FRAME_MS 16   // ca. 60 Bilder pro Sekunde
#define SENSOR_MS 20  // Sensor 50x pro Sekunde lesen

extern const char muster_json[] asm("_binary_data_muster_json_start");

// ---------------------------------------------------------------- Datentypen

struct Farbe {
  float r, g, b;  // linear (gamma-korrigiert), 0..1
};

struct Stuetzpunkt {
  float t;  // ms
  float v;  // 0..1
};

struct Strang {
  int von, bis;  // inklusive; von > bis heißt rückwärts
};

enum Effekt { FLAECHE, WELLE, FUNKELN, REGENBOGEN, BLASE };

struct Ebene {
  std::vector<Strang> straenge;
  std::vector<Farbe> farben;  // 1 Farbe = einfarbig, mehr = Verlauf entlang des Strangs
  std::vector<Stuetzpunkt> kurve;
  Effekt effekt = FLAECHE;
  bool rueckwaerts = false;
  float versatz = 0;  // ms, nur für welle
  float dichte = 0;   // nur für funkeln: Wahrscheinlichkeit pro LED und Bild
  uint8_t abklingen = 225;      // nur für funkeln: wie schnell ein Funke verglimmt (größer = langsamer)
  uint8_t einblenden = 0;       // nur für funkeln: 0 = sofort an, sonst Helligkeitsschritt pro Bild beim Aufglimmen
  float wiederholungen = 1;     // nur für regenbogen: wie oft der Regenbogen auf den Strang passt
  bool addieren = false;        // true = auf die Ebenen darunter addieren statt sie zu ersetzen
  bool abdunkeln = false;       // true = Ebenen darunter abdunkeln (100 % = schwarz), Farbe egal
  std::vector<float> ruhe;      // nur für blase: LED-Nummern, an denen die Blasen bei geradem Kopf sitzen
  float breite = 5;             // nur für blase: Größe einer Blase in LEDs
  float ledsProGrad = 0.5;      // nur für blase: wie weit die Blasen pro Grad Neigung wandern
  float folgen = 0.15;          // nur für blase: wie schnell sie folgen (1 = sofort, kleiner = träger)
  mutable std::vector<float> pos;  // nur für blase: aktuelle Lage der Blasen
};

struct Muster {
  String name;
  float dauer = 1000;
  bool einmalig = false;
  float laenge = 1000;  // bei einmalig: wie lange es insgesamt läuft (dauer + Wellen-Versatz)
  std::vector<Ebene> ebenen;
};

// ---------------------------------------------------------------- Zustand

CRGB leds[MAX_LEDS];
uint8_t funken[MAX_LEDS];
uint8_t funkenFarbe[MAX_LEDS];  // bei bunten Funken: welche Farbe aus der Liste
bool funkenSteigt[MAX_LEDS];    // Funke glimmt gerade auf (bei einblenden > 0)
int anzahl = 0;

std::vector<Muster> alleMuster;
int aktuell = -1;     // Index des laufenden Musters
int einmal = -1;      // Index eines gerade ausgelösten einmaligen Musters, sonst -1
uint32_t startAktuell = 0, startEinmal = 0;
uint8_t helligkeit = 60;  // Prozent
bool gestoppt = false;    // "stopp": LEDs aus, bis wieder ein Muster gewählt wird

// Freie Farbwahl ("farbe #RRGGBB"): eigenes Muster, das ganze Band in einer Farbe
int farbeIdx = -1;
String farbeHex = "#EB6F83";
std::vector<std::pair<String, String>> palette;  // Farbnamen aus muster.json

// Bluetooth
QueueHandle_t befehlsQueue;  // Befehle vom Handy, abgearbeitet in loop()
NimBLECharacteristic* statusChar = nullptr;

// Messmodus zum Abzählen der LEDs
int testModus = 0;  // 0 = aus, 1 = zaehlen, 2 = einzelne LED / Bereich
int testSchritt = 5, testVon = 0, testBis = 0;
std::vector<int> testListe;  // Modus 3: einzelne LEDs, z. B. "led 23,52"
Preferences prefs;

// Automatik (Bewegungssensor)
struct Automatik {
  bool an = true;
  int ruhig = -1, bewegung = -1, drehung = -1, nicken = -1, schuetteln = -1;  // Muster-Indizes
  float schwelleBewegung = 0.04f;   // g, geglättete Abweichung von der Schwerkraft (Gehen)
  float schwelleDrehung = 250;      // Grad/s um die Dreh-Achse: ruckartige Kopfdrehung
  float schwelleSchuetteln = 80;    // Grad/s, 3 Richtungswechsel in 1,2 s
  float schwelleNicken = 80;        // Grad/s um die Nick-Achse
  float neigungNull = -152.6;       // Lage der Schwerkraft (Winkel in der y-z-Ebene) bei geradem Kopf
  float ruhigNachMs = 8000;         // so lange keine Bewegung, bis es wieder "ruhig" ist
  int achseDrehen = 1, achseNicken = 2;  // 0 = x, 1 = y, 2 = z (hängt vom Einbau des Sensors ab)
  std::vector<int> ruhigListe, bewegungListe;  // zur Auswahl in der App ("ruhig <name>")
  std::vector<int> schritt;         // einmalige Muster pro Schritt, abwechselnd der Reihe nach
  float schwelleSchritt = 0.15f;    // g, Stoß nach oben bei jedem Schritt
  int schrittZaehler = 0;
} autom;

bool sensorDa = false;
bool sensorAusgabe = false;  // Messwerte auf der Konsole zeigen
uint32_t sensorAusgabeStart = 0;
bool rohAusgabe = false;  // "aufnahme": Rohdaten 50x pro Sekunde (für tools/aufnahme.py)
float aktivitaet = 0, drehrate = 0, gierRate = 0, nickRate = 0;
float neigung = 0;  // seitliche Neigung des Kopfes in Grad, 0 = gerade
float lageWinkel = 0;  // Winkel der Schwerkraft in der y-z-Ebene (geglättet), für den Befehl gerade
float gyroNull[3] = {0, 0, 0};  // Nullpunkt des Gyros, wird in Ruhe nachgeführt
bool inBewegung = false;
uint32_t letzteBewegung = 0, letzteDrehung = 0, letztesSchuetteln = 0, letztesNicken = 0;

// ---------------------------------------------------------------- Laden

static float gamma(float x) { return powf(x, 2.2f); }

static bool leseFarbe(const char* hex, Farbe& f) {
  if (!hex || hex[0] != '#' || strlen(hex) != 7) return false;
  long v = strtol(hex + 1, nullptr, 16);
  f = {gamma(((v >> 16) & 0xFF) / 255.0f), gamma(((v >> 8) & 0xFF) / 255.0f),
       gamma((v & 0xFF) / 255.0f)};
  return true;
}

static void sammleStraenge(JsonVariantConst v, JsonObjectConst zonen, std::vector<Strang>& out,
                           int tiefe = 0) {
  if (tiefe > 8) return;
  if (v.is<const char*>()) {
    JsonVariantConst z = zonen[v.as<const char*>()];
    if (z.isNull()) {
      Serial.printf("! Zone '%s' gibt es nicht\n", v.as<const char*>());
      return;
    }
    sammleStraenge(z, zonen, out, tiefe + 1);
  } else if (v.is<JsonArrayConst>()) {
    JsonArrayConst a = v.as<JsonArrayConst>();
    if (a.size() == 2 && a[0].is<int>() && a[1].is<int>()) {
      int von = constrain(a[0].as<int>(), 0, anzahl - 1);
      int bis = constrain(a[1].as<int>(), 0, anzahl - 1);
      out.push_back({von, bis});
    } else {
      for (JsonVariantConst e : a) sammleStraenge(e, zonen, out, tiefe + 1);
    }
  }
}

static bool ladeMuster(const char* text, String& fehler) {
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, text);
  if (err) {
    fehler = String("JSON-Fehler: ") + err.c_str();
    return false;
  }

  anzahl = constrain(doc["leds"] | 30, 1, MAX_LEDS);
  JsonObjectConst farbenJ = doc["farben"];
  JsonObjectConst zonen = doc["zonen"];

  alleMuster.clear();
  for (JsonPairConst p : doc["muster"].as<JsonObjectConst>()) {
    Muster m;
    m.name = p.key().c_str();
    JsonObjectConst mj = p.value();
    m.dauer = max(1.0f, mj["dauer"] | 1000.0f);
    m.einmalig = mj["einmalig"] | false;
    m.laenge = m.dauer;

    for (JsonObjectConst ej : mj["ebenen"].as<JsonArrayConst>()) {
      Ebene e;
      sammleStraenge(ej["zone"], zonen, e.straenge);

      JsonVariantConst fj = ej["farbe"];
      auto nimmFarbe = [&](const char* name) {
        Farbe f;
        const char* hex = farbenJ[name] | name;  // Name aus der Palette oder direkt "#RRGGBB"
        if (leseFarbe(hex, f)) e.farben.push_back(f);
        else Serial.printf("! Farbe '%s' unbekannt (Muster %s)\n", name, m.name.c_str());
      };
      if (fj.is<const char*>()) nimmFarbe(fj.as<const char*>());
      else for (JsonVariantConst f : fj.as<JsonArrayConst>()) nimmFarbe(f | "");
      if (e.farben.empty()) e.farben.push_back({1, 1, 1});

      for (JsonArrayConst k : ej["helligkeit"].as<JsonArrayConst>()) {
        e.kurve.push_back({k[0] | 0.0f, constrain((k[1] | 0.0f) / 100.0f, 0.0f, 1.0f)});
      }
      if (e.kurve.empty()) e.kurve.push_back({0, 1});

      const char* eff = ej["effekt"] | "flaeche";
      e.effekt = !strcmp(eff, "welle")        ? WELLE
                 : !strcmp(eff, "funkeln")    ? FUNKELN
                 : !strcmp(eff, "regenbogen") ? REGENBOGEN
                 : !strcmp(eff, "blase")      ? BLASE
                                              : FLAECHE;
      const char* r = ej["richtung"] | "zur_spitze";
      e.rueckwaerts = !strcmp(r, "zur_mitte") || !strcmp(r, "rueckwaerts");
      e.versatz = ej["versatz"] | (m.einmalig ? m.dauer / 2 : m.dauer);
      e.dichte = ej["dichte"] | 0.01f;
      e.abklingen = constrain(ej["abklingen"] | 225, 1, 254);
      e.einblenden = constrain(ej["einblenden"] | 0, 0, 255);
      e.wiederholungen = ej["wiederholungen"] | 1.0f;
      e.addieren = ej["addieren"] | false;
      e.abdunkeln = ej["abdunkeln"] | false;
      for (JsonVariantConst r : ej["ruhe"].as<JsonArrayConst>()) e.ruhe.push_back(r | 0.0f);
      if (e.effekt == BLASE && e.ruhe.empty()) e.ruhe.push_back(anzahl / 2);
      e.pos = e.ruhe;
      e.breite = max(1.0f, ej["breite"] | 5.0f);
      e.ledsProGrad = ej["leds_pro_grad"] | 0.5f;
      e.folgen = constrain(ej["folgen"] | 0.15f, 0.01f, 1.0f);

      if (e.effekt == WELLE) m.laenge = max(m.laenge, m.dauer + e.versatz);
      m.ebenen.push_back(e);
    }
    alleMuster.push_back(m);
  }
  if (alleMuster.empty()) {
    fehler = "keine Muster gefunden";
    return false;
  }

  palette.clear();
  for (JsonPairConst p : farbenJ) palette.push_back({p.key().c_str(), p.value().as<String>()});

  // Muster "farbe" für die freie Farbwahl
  {
    Muster m;
    m.name = "farbe";
    Ebene e;
    e.straenge.push_back({0, anzahl - 1});
    Farbe f;
    farbeHex = prefs.getString("farbe", farbeHex);
    if (!leseFarbe(farbeHex.c_str(), f)) leseFarbe("#EB6F83", f);
    e.farben.push_back(f);
    e.kurve.push_back({0, 1});
    m.ebenen.push_back(e);
    farbeIdx = alleMuster.size();
    alleMuster.push_back(m);
  }

  JsonObjectConst a = doc["automatik"];
  auto index = [](const char* name) {
    for (size_t i = 0; i < alleMuster.size(); i++)
      if (alleMuster[i].name == name) return (int)i;
    if (name[0]) Serial.printf("! Automatik: Muster '%s' gibt es nicht\n", name);
    return -1;
  };
  // "ruhig" und "bewegung": ein Muster oder eine Liste zur Auswahl. Gewählt wird in der App,
  // die Wahl bleibt gespeichert. Ohne Wahl gilt das erste aus der Liste.
  auto liste = [&](JsonVariantConst v, std::vector<int>& out, const char* prefName) {
    out.clear();
    if (v.is<const char*>()) {
      int i = index(v.as<const char*>());
      if (i >= 0) out.push_back(i);
    } else {
      for (JsonVariantConst n : v.as<JsonArrayConst>()) {
        int i = index(n | "");
        if (i >= 0) out.push_back(i);
      }
    }
    int gewaehlt = out.empty() ? -1 : out[0];
    int gespeichert = index(prefs.getString(prefName, "").c_str());
    for (int i : out)
      if (i == gespeichert) gewaehlt = i;
    return gewaehlt;
  };
  autom.ruhig = liste(a["ruhig"], autom.ruhigListe, "ruhig");
  autom.bewegung = liste(a["bewegung"], autom.bewegungListe, "bewegung");
  autom.drehung = index(a["kopfdrehung"] | "");
  autom.nicken = index(a["nicken"] | "");
  autom.schuetteln = index(a["kopfschuetteln"] | "");
  autom.schritt.clear();
  if (a["schritt"].is<const char*>()) {
    int i = index(a["schritt"].as<const char*>());
    if (i >= 0) autom.schritt.push_back(i);
  } else {
    for (JsonVariantConst n : a["schritt"].as<JsonArrayConst>()) {
      int i = index(n | "");
      if (i >= 0) autom.schritt.push_back(i);
    }
  }
  autom.schwelleSchritt = a["schwelle_schritt"] | 0.15f;
  autom.schwelleBewegung = a["schwelle_bewegung"] | 0.04f;
  autom.schwelleDrehung = a["schwelle_drehung"] | 250.0f;
  autom.schwelleSchuetteln = a["schwelle_schuetteln"] | 80.0f;
  autom.schwelleNicken = a["schwelle_nicken"] | 80.0f;
  autom.ruhigNachMs = (a["ruhig_nach_s"] | 8.0f) * 1000;
  auto achse = [](const char* n, int standard) {
    return n[0] == 'x' ? 0 : n[0] == 'y' ? 1 : n[0] == 'z' ? 2 : standard;
  };
  autom.achseDrehen = achse(a["achse_drehen"] | "y", 1);
  autom.achseNicken = achse(a["achse_nicken"] | "z", 2);
  autom.neigungNull = prefs.getFloat("neigung0", a["neigung_null"] | -152.6f);
  return true;
}

// ---------------------------------------------------------------- Bewegungssensor (MPU-6050)

static bool mpuSchreibe(uint8_t reg, uint8_t wert) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(reg);
  Wire.write(wert);
  return Wire.endTransmission() == 0;
}

static bool mpuStart() {
  Wire.begin(SDA_PIN, SCL_PIN, 400000);
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(0x75);  // WHO_AM_I
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)1) != 1) return false;
  Serial.printf("Bewegungssensor gefunden (Kennung 0x%02X)\n", Wire.read());
  return mpuSchreibe(0x6B, 0x01)     // aufwecken, Takt vom Gyro
         && mpuSchreibe(0x1A, 0x03)  // Tiefpass ca. 44 Hz gegen Zittern
         && mpuSchreibe(0x1B, 0x08)  // Gyro ±500 °/s
         && mpuSchreibe(0x1C, 0x00); // Beschleunigung ±2 g
}

static bool mpuLese(float a[3], float g[3]) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)14) != 14) return false;
  int16_t v[7];
  for (int i = 0; i < 7; i++) v[i] = (Wire.read() << 8) | Wire.read();
  for (int i = 0; i < 3; i++) {
    a[i] = v[i] / 16384.0f;    // in g
    g[i] = v[i + 4] / 65.5f;   // in Grad pro Sekunde (v[3] ist die Temperatur)
  }
  return true;
}

// ---------------------------------------------------------------- Abspielen

static float werteKurve(const std::vector<Stuetzpunkt>& k, float t) {
  if (t <= k.front().t) return k.front().v;
  for (size_t i = 1; i < k.size(); i++) {
    if (t < k[i].t) {
      float x = (t - k[i - 1].t) / (k[i].t - k[i - 1].t);
      x = x * x * (3 - 2 * x);  // weich ein- und ausblenden
      return k[i - 1].v + (k[i].v - k[i - 1].v) * x;
    }
  }
  return k.back().v;
}

static Farbe farbeBei(const Ebene& e, float p) {
  if (e.farben.size() == 1) return e.farben[0];
  float pos = p * (e.farben.size() - 1);
  int i = min((int)pos, (int)e.farben.size() - 2);
  float x = pos - i;
  const Farbe &a = e.farben[i], &b = e.farben[i + 1];
  return {a.r + (b.r - a.r) * x, a.g + (b.g - a.g) * x, a.b + (b.b - a.b) * x};
}

static void maleMuster(const Muster& m, float t, bool addieren) {
  for (const Ebene& e : m.ebenen) {
    if (e.effekt == BLASE) {  // Blasen wandern mit der Neigung, leicht träge
      for (size_t b = 0; b < e.pos.size(); b++) {
        float ziel = constrain(e.ruhe[b] + neigung * e.ledsProGrad, 0.0f, (float)(anzahl - 1));
        e.pos[b] += (ziel - e.pos[b]) * e.folgen;
      }
    }
    for (const Strang& s : e.straenge) {
      int n = abs(s.bis - s.von) + 1;
      for (int i = 0; i < n; i++) {
        int idx = s.von <= s.bis ? s.von + i : s.von - i;
        float p = n > 1 ? (float)i / (n - 1) : 0;
        if (e.rueckwaerts) p = 1 - p;

        float tt = t;
        if (e.effekt == WELLE) tt -= p * e.versatz;
        if (!m.einmalig) {
          tt = fmodf(tt, m.dauer);
          if (tt < 0) tt += m.dauer;
        }
        float h = werteKurve(e.kurve, tt);

        if (e.effekt == BLASE) {  // weicher Buckel um jede Blase
          float naechste = 1e9;
          for (float bp : e.pos) naechste = min(naechste, fabsf(idx - bp));
          float x = naechste / (e.breite / 2);
          if (x >= 1) continue;
          h *= 0.5f * (1 + cosf(PI * x));
        }

        if (e.effekt == FUNKELN) {
          if (funkenSteigt[idx]) {
            funken[idx] = qadd8(funken[idx], e.einblenden);
            if (funken[idx] == 255) funkenSteigt[idx] = false;
          } else if (funken[idx] < 8 && random(10000) < e.dichte * 10000) {  // neuer Funke
            funkenFarbe[idx] = random(e.farben.size());
            if (e.einblenden) {
              funken[idx] = 1;
              funkenSteigt[idx] = true;
            } else {
              funken[idx] = 255;
            }
          } else {
            funken[idx] = scale8(funken[idx], e.abklingen);
          }
          h = max(h, funken[idx] / 255.0f);
        }

        if (e.abdunkeln) {  // dunkler Schatten über dem, was schon da ist
          leds[idx].nscale8(255 - (uint8_t)(h * 255));
          continue;
        }

        h = h * h;  // Helligkeit fürs Auge gleichmäßiger machen
        CRGB px;
        if (e.effekt == REGENBOGEN) {
          // Farbton wandert einmal pro "dauer" über den Strang
          float ton = p * e.wiederholungen - t / m.dauer;
          ton -= floorf(ton);  // immer 0..1, auch wenn der Wert negativ wird
          CRGB c = CHSV((uint8_t)(ton * 255), 255, 255);
          px = CRGB(c.r * h + 0.5f, c.g * h + 0.5f, c.b * h + 0.5f);
        } else {
          Farbe f = (e.effekt == FUNKELN && e.farben.size() > 1) ? e.farben[funkenFarbe[idx] % e.farben.size()]
                                                                 : farbeBei(e, p);
          px = CRGB(f.r * h * 255 + 0.5f, f.g * h * 255 + 0.5f, f.b * h * 255 + 0.5f);
        }
        if (addieren || e.addieren) leds[idx] += px;
        else leds[idx] = px;
      }
    }
  }
}

// ---------------------------------------------------------------- Bedienung

static int findeMuster(const String& name) {
  for (size_t i = 0; i < alleMuster.size(); i++)
    if (alleMuster[i].name == name) return i;
  return -1;
}

static void setzeMuster(int i, bool speichern = true) {
  if (i < 0 || i >= (int)alleMuster.size()) return;
  if (alleMuster[i].einmalig) {
    einmal = i;
    startEinmal = millis();
    if (!alleMuster[i].name.startsWith("schritt")) Serial.printf("> %s (einmalig)\n", alleMuster[i].name.c_str());
    return;
  }
  aktuell = i;
  startAktuell = millis();
  memset(funken, 0, sizeof(funken));
  memset(funkenSteigt, 0, sizeof(funkenSteigt));
  Serial.printf("> Muster: %s\n", alleMuster[i].name.c_str());
  if (speichern) prefs.putString("muster", alleMuster[i].name);
}

static void testAus() {
  if (!testModus) return;
  testModus = 0;
  Serial.println("> Messmodus aus");
}

static void maleTest() {
  if (testModus == 1) {
    for (int i = 0; i < MAX_LEDS; i++) {
      if (i == 0) leds[i] = CRGB(255, 0, 90);                     // pink: LED 0 (Anfang)
      else if (i % 50 == 0) leds[i] = CRGB(255, 90, 0);           // orange: 50, 100, 150 ...
      else if (i % 10 == 0) leds[i] = CRGB(0, 255, 0);            // gruen: 10, 20, 30 ...
      else if (i % testSchritt == 0) leds[i] = CRGB(0, 70, 255);  // blau: dazwischen
    }
  } else if (testModus == 3) {
    for (int i : testListe) leds[i] = CRGB(255, 255, 255);
  } else {
    for (int i = testVon; i <= testBis; i++) leds[i] = CRGB(255, 255, 255);
  }
}

static void zaehlen(int schritt) {
  testSchritt = constrain(schritt > 0 ? schritt : 5, 1, 50);
  testModus = 1;
  Serial.printf("> Messmodus: LED 0 pink, alle 50 orange, alle 10 gruen, alle %d blau.\n",
                testSchritt);
  Serial.println("  Beenden mit einem Musternamen, weiter, start oder stopp");
}

static void zeigeBereich(int von, int bis) {
  if (bis < von) std::swap(von, bis);
  testVon = constrain(von, 0, MAX_LEDS - 1);
  testBis = constrain(bis, 0, MAX_LEDS - 1);
  testModus = 2;
  if (testVon == testBis) Serial.printf("> LED %d leuchtet weiss\n", testVon);
  else Serial.printf("> LEDs %d bis %d leuchten weiss (%d Stueck)\n", testVon, testBis,
                     testBis - testVon + 1);
}

static void stopp() {
  testAus();
  gestoppt = true;
  einmal = -1;
  Serial.println("> Gestoppt, LEDs aus. Weiter mit: start, weiter oder einem Musternamen");
}

static void weiterNachStopp() {
  if (!gestoppt) return;
  gestoppt = false;
  Serial.println("> LEDs wieder an");
}

static void naechstesMuster() {
  testAus();
  weiterNachStopp();
  int n = alleMuster.size();
  for (int k = 1; k <= n; k++) {
    int i = (aktuell + k) % n;
    if (!alleMuster[i].einmalig) return setzeMuster(i);
  }
}

static void setzeAutomatik(bool an) {
  autom.an = an;
  prefs.putBool("auto", an);
  Serial.printf("> Automatik: %s%s\n", an ? "an" : "aus",
                an && !sensorDa ? " (aber kein Sensor gefunden)" : "");
  if (an) setzeMuster(inBewegung ? autom.bewegung : autom.ruhig, false);
}

// Von Hand gewählt: Automatik aus, damit sie das Muster nicht gleich wieder ändert
static void manuell(int i) {
  testAus();
  weiterNachStopp();
  if (i >= 0 && !alleMuster[i].einmalig && autom.an) setzeAutomatik(false);
  setzeMuster(i);
}

// Verlauf der letzten ca. 1,6 s für die Gesten-Erkennung
struct Probe {
  uint32_t t;
  float gier, nick;  // Drehrate um die Dreh- und die Nick-Achse
};
static Probe verlauf[64];
static int verlaufPos = 0, verlaufAnz = 0;

// Gehen: Anteil "aktiv" in den letzten ca. 3 s
static bool bewFenster[128];
static int bewPos = 0, bewAnz = 0, bewSumme = 0;

static uint32_t nickBewegungen[4] = {0, 0, 0, 0};
static int nickPos = 0;
static uint32_t letzteNickBewegung = 0;

template <typename F>
static void fuerVerlauf(uint32_t jetzt, uint32_t fensterMs, F f) {  // älteste zuerst
  for (int k = verlaufAnz - 1; k >= 0; k--) {
    const Probe& p = verlauf[(verlaufPos - 1 - k + 64) % 64];
    if (jetzt - p.t <= fensterMs) f(p);
  }
}

static int richtungswechsel(bool gier, float schwelle, uint32_t jetzt, uint32_t fensterMs) {
  int wechsel = 0, vorher = 0;
  fuerVerlauf(jetzt, fensterMs, [&](const Probe& p) {
    float w = gier ? p.gier : p.nick;
    if (fabsf(w) < schwelle) return;
    int richtung = w > 0 ? 1 : -1;
    if (vorher && richtung != vorher) wechsel++;
    vorher = richtung;
  });
  return wechsel;
}

static void geste(const char* name, int muster) {
  Serial.printf("~ %s\n", name);
  if (autom.an) setzeMuster(muster, false);
}

static void sensorSchritt() {
  static uint32_t letzteMessung = 0, letzteAusgabe = 0;
  uint32_t jetzt = millis();
  if (!sensorDa || jetzt - letzteMessung < SENSOR_MS) return;
  letzteMessung = jetzt;

  float a[3], g[3];
  if (!mpuLese(a, g)) return;
  if (rohAusgabe)
    Serial.printf("R,%lu,%.4f,%.4f,%.4f,%.2f,%.2f,%.2f\n", (unsigned long)jetzt, a[0], a[1], a[2], g[0],
                  g[1], g[2]);

  // Erste Sekunde: Sensor einschwingen lassen und Gyro-Nullpunkt messen
  static int anlauf = 50;
  if (anlauf > 0) {
    if (anlauf <= 25)
      for (int i = 0; i < 3; i++) gyroNull[i] += g[i] / 25;
    anlauf--;
    return;
  }
  for (int i = 0; i < 3; i++) g[i] -= gyroNull[i];

  // Seitliche Neigung: Die x-Achse zeigt nach vorn, Neigen zur Seite dreht die Schwerkraft in der y-z-Ebene
  float winkel = atan2f(a[2], a[1]) * 180 / PI;
  float roh = winkel - autom.neigungNull;
  while (roh > 180) roh -= 360;
  while (roh < -180) roh += 360;
  neigung = 0.7f * neigung + 0.3f * roh;  // etwas glätten, sonst zittert es
  lageWinkel = autom.neigungNull + neigung;

  float betrag = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
  // Grundwert der Schwerkraft langsam mitführen (ca. 2 s). Je nach Lage misst der Sensor die
  // Schwerkraft ein paar Prozent daneben, das soll nicht als Bewegung zählen.
  static float grund = -1;
  if (grund < 0) grund = betrag;
  grund = 0.99f * grund + 0.01f * betrag;
  aktivitaet = 0.95f * aktivitaet + 0.05f * fabsf(betrag - grund);  // geglättet über ca. 0,4 s
  drehrate = sqrtf(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
  gierRate = g[autom.achseDrehen];
  nickRate = g[autom.achseNicken];

  // Gyro-Nullpunkt langsam nachführen, solange alles still ist (er wandert mit der Temperatur)
  if (aktivitaet < 0.01f && drehrate < 15)
    for (int i = 0; i < 3; i++) gyroNull[i] += 0.002f * g[i];

  verlauf[verlaufPos] = {jetzt, gierRate, nickRate};
  verlaufPos = (verlaufPos + 1) % 64;
  if (verlaufAnz < 64) verlaufAnz++;

  // Gehen: Beschleunigung deutlich, aber der Kopf dreht sich dabei wenig.
  // "Bewegung", wenn das in den letzten 3 s mehr als 60 % der Zeit so war.
  bool aktivJetzt = aktivitaet > autom.schwelleBewegung && drehrate < 60;
  if (bewAnz == 128) bewSumme -= bewFenster[bewPos];
  else bewAnz++;
  bewFenster[bewPos] = aktivJetzt;
  bewSumme += aktivJetzt;
  bewPos = (bewPos + 1) % 128;
  if (bewAnz >= 40 && bewSumme > 0.6f * bewAnz) letzteBewegung = jetzt;

  bool jetztBewegung = letzteBewegung > 0 && jetzt - letzteBewegung < autom.ruhigNachMs;
  if (jetztBewegung != inBewegung) {
    inBewegung = jetztBewegung;
    Serial.printf("~ %s\n", inBewegung ? "Bewegung" : "ruhig");
    if (autom.an) setzeMuster(inBewegung ? autom.bewegung : autom.ruhig, false);
  }

  // Schritte: beim Gehen gibt jeder Schritt einen kurzen Stoß nach oben (ca. 0,25-0,45 g).
  // Spitze erkennen, höchstens alle 300 ms, und nur im Zustand "Bewegung".
  {
    static float schrittGrund = -1, v1 = 0, v2 = 0;
    static uint32_t letzterSchritt = 0;
    if (schrittGrund < 0) schrittGrund = betrag;
    schrittGrund = 0.98f * schrittGrund + 0.02f * betrag;
    float v = betrag - schrittGrund;
    if (v1 > autom.schwelleSchritt && v1 >= v2 && v1 >= v && jetzt - letzterSchritt > 300) {
      letzterSchritt = jetzt;
      // Ein laufendes anderes einmaliges Muster (z. B. Ohrenzucken) nicht unterbrechen
      bool frei = einmal < 0 || std::find(autom.schritt.begin(), autom.schritt.end(), einmal) != autom.schritt.end();
      if (inBewegung && autom.an && !autom.schritt.empty() && frei)
        setzeMuster(autom.schritt[autom.schrittZaehler++ % autom.schritt.size()], false);
    }
    v2 = v1;
    v1 = v;
  }

  // Kopfschütteln: mindestens 3 Richtungswechsel der Drehung in 1,2 s
  if (richtungswechsel(true, autom.schwelleSchuetteln, jetzt, 1200) >= 3 &&
      jetzt - letztesSchuetteln > 1500) {
    letztesSchuetteln = letzteDrehung = jetzt;
    geste("Kopfschuetteln", autom.schuetteln);
  }

  // Nicken: kräftig in eine Richtung, binnen 0,6 s zurück, dabei weniger Drehung als Nicken.
  // Zwei solche Nick-Bewegungen in 2,5 s = Nicken.
  {
    float spitze = 0, gierMax = 0;
    fuerVerlauf(jetzt, 600, [&](const Probe& p) {
      if (fabsf(p.nick) > fabsf(spitze)) spitze = p.nick;
      gierMax = max(gierMax, fabsf(p.gier));
    });
    if (fabsf(spitze) > autom.schwelleNicken && fabsf(nickRate) > autom.schwelleNicken / 2 &&
        (nickRate > 0) != (spitze > 0) && gierMax < fabsf(spitze) && jetzt - letzteNickBewegung > 400) {
      letzteNickBewegung = jetzt;
      nickBewegungen[nickPos] = jetzt;
      nickPos = (nickPos + 1) % 4;
    }
    int neue = 0;
    for (uint32_t t : nickBewegungen)
      if (t && jetzt - t < 2500) neue++;
    if (neue >= 2 && jetzt - letztesNicken > 2500 && jetzt - letztesSchuetteln > 1500) {
      letztesNicken = jetzt;
      geste("Nicken", autom.nicken);
    }
  }

  // Ruckartige Kopfdrehung -> Ohrenzucken (nicht direkt nach dem Schütteln)
  if (fabsf(gierRate) > autom.schwelleDrehung && jetzt - letzteDrehung > 1000 &&
      jetzt - letztesSchuetteln > 600) {
    letzteDrehung = jetzt;
    Serial.printf("~ Kopfdrehung (%.0f Grad/s)\n", fabsf(gierRate));
    if (autom.an) setzeMuster(autom.drehung, false);
  }

  if (sensorAusgabe && jetzt - sensorAusgabeStart > 60000) {
    sensorAusgabe = false;
    Serial.println("> Live-Werte aus (nach 60 s automatisch)");
  }
  if (sensorAusgabe && jetzt - letzteAusgabe > 500) {
    letzteAusgabe = jetzt;
    Serial.printf("aktiv %.3f g (%d%% von 3 s)  drehen %+5.0f  nicken %+5.0f Grad/s  neigung %+4.0f Grad  %s\n",
                  aktivitaet, bewAnz ? 100 * bewSumme / bewAnz : 0, gierRate, nickRate, neigung,
                  inBewegung ? "BEWEGUNG" : "ruhig");
  }
}

static void setzeFarbe(String wert) {
  wert.trim();
  for (auto& p : palette)
    if (p.first == wert) wert = p.second;  // Farbname aus dem Styleguide
  if (!wert.startsWith("#")) wert = "#" + wert;
  wert.toUpperCase();
  Farbe f;
  if (farbeIdx < 0 || !leseFarbe(wert.c_str(), f)) {
    Serial.printf("? Farbe '%s' verstehe ich nicht (Beispiel: farbe #EB6F83 oder farbe rosa)\n",
                  wert.c_str());
    return;
  }
  alleMuster[farbeIdx].ebenen[0].farben[0] = f;
  farbeHex = wert;
  prefs.putString("farbe", wert);
  manuell(farbeIdx);
}

// Welches Muster die Automatik für "ruhig" bzw. "Bewegung" nimmt
static void setzeAutomatikMuster(bool bewegung, String name) {
  name.trim();
  int i = findeMuster(name);
  if (i < 0 || alleMuster[i].einmalig) {
    Serial.printf("? Muster '%s' gibt es nicht (oder ist einmalig)\n", name.c_str());
    return;
  }
  (bewegung ? autom.bewegung : autom.ruhig) = i;
  prefs.putString(bewegung ? "bewegung" : "ruhig", name);
  Serial.printf("> Automatik %s: %s\n", bewegung ? "Bewegung" : "ruhig", name.c_str());
  if (autom.an && !gestoppt && inBewegung == bewegung) setzeMuster(i, false);
}

static void setzeHelligkeit(int prozent) {
  helligkeit = constrain(prozent, 0, 100);
  FastLED.setBrightness(helligkeit * 255 / 100);
  prefs.putUChar("hell", helligkeit);
  Serial.printf("> Helligkeit: %d %%\n", helligkeit);
}

static void hilfe() {
  Serial.println("Befehle:");
  Serial.println("  liste          alle Muster anzeigen");
  Serial.println("  <name>         Muster starten (einmalige Muster werden ausgeloest)");
  Serial.println("  weiter         naechstes Muster");
  Serial.println("  stopp          LEDs aus (start = wieder an)");
  Serial.println("  zaehlen [n]    Messmodus: jede n-te LED an (Standard 5), zum Abzaehlen");
  Serial.println("  led <n>        nur LED n anmachen");
  Serial.println("  led <a> <b>    LEDs a bis b anmachen");
  Serial.println("  led <a>,<b>,.. mehrere einzelne LEDs anmachen");
  Serial.println("  hell <0-100>   Helligkeit in Prozent");
  Serial.println("  farbe <wert>   eine Farbe, z. B. farbe #EB6F83 oder farbe rosa");
  Serial.println("  auto an|aus    Automatik per Bewegungssensor");
  Serial.println("  ruhig <name>   welches Muster die Automatik in Ruhe zeigt");
  Serial.println("  bewegung <n>   welches Muster die Automatik beim Gehen zeigt");
  Serial.println("  sensor         Messwerte live anzeigen (Enter = aus)");
  Serial.println("  aufnahme       Rohdaten fuer tools/aufnahme.py (Enter = aus)");
  Serial.println("  gerade         jetzige Kopfhaltung als 'gerade' speichern (fuer wasserwaage)");
  Serial.println("  info           Status");
}

static void befehl(String z) {
  z.trim();
  if (z.isEmpty()) return;
  if (z == "hilfe" || z == "?") return hilfe();
  if (z == "liste") {
    for (auto& m : alleMuster)
      Serial.printf("  %s%s\n", m.name.c_str(), m.einmalig ? "  (einmalig)" : "");
    return;
  }
  if (z == "stopp" || z == "stop" || z == "aus") return stopp();
  if (z.startsWith("zaehlen") || z.startsWith("zählen") || z.startsWith("zahlen")) {
    int leer = z.indexOf(' ');
    return zaehlen(leer > 0 ? z.substring(leer + 1).toInt() : 5);
  }
  if (z.startsWith("led ") || z.startsWith("bereich ")) {
    String rest = z.substring(z.indexOf(' ') + 1);
    rest.trim();
    if (rest.indexOf(',') >= 0) {
      testListe.clear();
      Serial.print("> Diese LEDs leuchten weiss:");
      while (rest.length() && testListe.size() < 32) {
        int n = constrain(rest.toInt(), 0, MAX_LEDS - 1);
        testListe.push_back(n);
        Serial.printf(" %d", n);
        int komma = rest.indexOf(',');
        if (komma < 0) break;
        rest = rest.substring(komma + 1);
        rest.trim();
      }
      Serial.println();
      testModus = 3;
      return;
    }
    int leer = rest.indexOf(' ');
    int a = rest.toInt();
    int b = leer > 0 ? rest.substring(leer + 1).toInt() : a;
    return zeigeBereich(a, b);
  }
  if (z == "start" || z == "an") {
    if (testModus) {
      testAus();
      return setzeMuster(aktuell, false);
    }
    if (!gestoppt) return (void)Serial.println("> Laeuft schon");
    weiterNachStopp();
    return setzeMuster(aktuell, false);
  }
  if (z == "weiter") {
    if (autom.an) setzeAutomatik(false);
    return naechstesMuster();
  }
  if (z.startsWith("hell")) return setzeHelligkeit(z.substring(4).toInt());
  if (z.startsWith("farbe ")) return setzeFarbe(z.substring(6));
  if (z.startsWith("ruhig ")) return setzeAutomatikMuster(false, z.substring(6));
  if (z.startsWith("bewegung ")) return setzeAutomatikMuster(true, z.substring(9));
  if (z == "auto an" || z == "auto") return setzeAutomatik(true);
  if (z == "auto aus") return setzeAutomatik(false);
  if (z == "sensor") {
    if (!sensorDa) return (void)Serial.println("! Kein Bewegungssensor gefunden (Verkabelung?)");
    sensorAusgabe = true;
    sensorAusgabeStart = millis();
    Serial.println("> Live-Werte an. Beenden: Enter druecken (oder nach 60 s automatisch)");
    return;
  }
  if (z == "aufnahme") {
    if (!sensorDa) return (void)Serial.println("! Kein Bewegungssensor gefunden (Verkabelung?)");
    Serial.println("> Aufnahme: R,Zeit_ms,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps (Enter = Ende)");
    rohAusgabe = true;
    return;
  }
  if (z == "gerade") {
    autom.neigungNull = lageWinkel;
    neigung = 0;
    prefs.putFloat("neigung0", lageWinkel);
    Serial.printf("> Kopf gerade gespeichert (%.1f Grad)\n", lageWinkel);
    return;
  }
  if (z == "info") {
    Serial.printf("LEDs: %d, Muster: %s, Helligkeit: %d %%, Muster gesamt: %d\n", anzahl,
                  aktuell >= 0 ? alleMuster[aktuell].name.c_str() : "-", helligkeit,
                  (int)alleMuster.size());
    if (gestoppt) Serial.println("LEDs: gestoppt (start = wieder an)");
  Serial.printf("Sensor: %s, Automatik: %s, Zustand: %s\n", sensorDa ? "ja" : "nein",
                  autom.an ? "an" : "aus", inBewegung ? "Bewegung" : "ruhig");
    return;
  }
  int i = findeMuster(z);
  if (i >= 0) return manuell(i);
  Serial.printf("? Unbekannt: '%s' (hilfe eintippen)\n", z.c_str());
}

// ---------------------------------------------------------------- Bluetooth

class BefehlCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c) override {
    char puffer[64] = {0};
    std::string wert = c->getValue();
    strncpy(puffer, wert.c_str(), sizeof(puffer) - 1);
    xQueueSend(befehlsQueue, puffer, 0);  // läuft im Bluetooth-Task, darum nur einreihen
  }
};

class VerbindungCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer*) override { Serial.println("~ Handy verbunden"); }
  void onDisconnect(NimBLEServer*) override { Serial.println("~ Handy getrennt"); }
  void onAuthenticationComplete(ble_gap_conn_desc* desc) override {
    if (desc->sec_state.encrypted) {
      Serial.println("~ Handy gekoppelt");
    } else {
      Serial.println("! Kopplung fehlgeschlagen (falsche PIN?)");
      NimBLEDevice::getServer()->disconnect(desc->conn_handle);
    }
  }
};

static void bleStart() {
  befehlsQueue = xQueueCreate(8, 64);
  NimBLEDevice::init(BLE_NAME);
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  // Nur gekoppelte Handys dürfen lesen und schreiben. Koppeln geht nur mit der PIN.
  NimBLEDevice::setSecurityAuth(true, true, true);  // Bonding, Schutz gegen Mithören, Secure Connections
  NimBLEDevice::setSecurityPasskey(BLE_PIN);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);

  NimBLEServer* server = NimBLEDevice::createServer();
  server->setCallbacks(new VerbindungCallbacks());
  NimBLEService* dienst = server->createService(SERVICE_UUID);
  NimBLECharacteristic* befehl = dienst->createCharacteristic(
      CMD_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::WRITE_AUTHEN);
  befehl->setCallbacks(new BefehlCallbacks());
  statusChar = dienst->createCharacteristic(
      STATUS_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::READ_AUTHEN |
                       NIMBLE_PROPERTY::NOTIFY);
  dienst->start();

  NimBLEAdvertising* werbung = NimBLEDevice::getAdvertising();
  werbung->addServiceUUID(SERVICE_UUID);
  werbung->setScanResponse(true);
  werbung->setName(BLE_NAME);
  werbung->start();
  Serial.println("Bluetooth bereit: " BLE_NAME);
}

static String statusJson() {
  JsonDocument d;
  d["muster"] = aktuell >= 0 ? alleMuster[aktuell].name : String("");
  d["hell"] = helligkeit;
  d["an"] = !gestoppt;
  d["auto"] = autom.an;
  d["sensor"] = sensorDa;
  d["bewegung"] = inBewegung;
  d["farbe"] = farbeHex;
  d["mess"] = testModus != 0;
  d["ruhig"] = autom.ruhig >= 0 ? alleMuster[autom.ruhig].name : String("");
  d["bewegung_muster"] = autom.bewegung >= 0 ? alleMuster[autom.bewegung].name : String("");
  JsonArray rl = d["ruhig_liste"].to<JsonArray>();
  for (int i : autom.ruhigListe) rl.add(alleMuster[i].name);
  JsonArray bl = d["bewegung_liste"].to<JsonArray>();
  for (int i : autom.bewegungListe) bl.add(alleMuster[i].name);
  JsonArray liste = d["muster_liste"].to<JsonArray>();
  JsonArray einmalig = d["einmalig"].to<JsonArray>();
  for (int i = 0; i < (int)alleMuster.size(); i++) {
    if (i == farbeIdx) continue;
    if (alleMuster[i].einmalig) einmalig.add(alleMuster[i].name);
    else liste.add(alleMuster[i].name);
  }
  String s;
  serializeJson(d, s);
  return s;
}

// Status ans Handy, wenn sich etwas geändert hat (höchstens 4x pro Sekunde)
static void bleSchritt() {
  char puffer[64];
  while (xQueueReceive(befehlsQueue, puffer, 0) == pdTRUE) {
    Serial.printf("[Handy] %s\n", puffer);
    befehl(String(puffer));
  }
  static uint32_t zuletzt = 0;
  static String letzterStatus;
  if (millis() - zuletzt < 250) return;
  zuletzt = millis();
  String s = statusJson();
  if (s == letzterStatus) return;
  letzterStatus = s;
  statusChar->setValue((uint8_t*)s.c_str(), s.length());
  statusChar->notify();
}

// ---------------------------------------------------------------- Setup / Loop

void setup() {
  Serial.begin(115200);
  pinMode(KNOPF_PIN, INPUT_PULLUP);
  prefs.begin("ohren", false);

  String fehler;
  bool ok = ladeMuster(muster_json, fehler);
  if (!ok) anzahl = 10;

  FastLED.addLeds<WS2812B, LED_PIN, GRB>(leds, MAX_LEDS).setCorrection(TypicalLEDStrip);
  JsonDocument d;
  deserializeJson(d, muster_json);
  FastLED.setMaxPowerInVoltsAndMilliamps(5, d["strom_ma"] | 900);
  helligkeit = prefs.getUChar("hell", 60);
  FastLED.setBrightness(helligkeit * 255 / 100);

  if (!ok) {
    // Fehler: erste LEDs blinken rot, Meldung kommt alle 2 s auf der Konsole
    while (true) {
      Serial.println("! " + fehler);
      for (int k = 0; k < 4; k++) {
        fill_solid(leds, anzahl, k % 2 ? CRGB::Black : CRGB(80, 0, 0));
        FastLED.show();
        delay(500);
      }
    }
  }

  bleStart();
  sensorDa = mpuStart();
  if (!sensorDa) Serial.println("Kein Bewegungssensor gefunden, Automatik ruht.");
  autom.an = prefs.getBool("auto", true);

  int start = findeMuster(prefs.getString("muster", d["start"] | ""));
  if (autom.an && sensorDa && autom.ruhig >= 0) start = autom.ruhig;
  if (start < 0 || alleMuster[start].einmalig) start = 0;
  setzeMuster(start, false);
  Serial.printf("Protective Mouse Ears bereit: %d LEDs, %d Muster. 'hilfe' fuer Befehle.\n",
                anzahl, (int)alleMuster.size());
}

void loop() {
  static uint32_t letztesBild = 0;
  static String zeile;
  static bool knopfVorher = true;
  static uint32_t knopfZeit = 0;

  // Serielle Befehle
  while (Serial.available()) {
    char c = Serial.read();
    if (sensorAusgabe || rohAusgabe) {  // jede Taste beendet Live-Werte und Aufnahme
      sensorAusgabe = rohAusgabe = false;
      zeile = "";
      Serial.println("> Live-Werte aus");
      continue;
    }
    if (c == '\n' || c == '\r') {
      befehl(zeile);
      zeile = "";
    } else if (zeile.length() < 64) {
      zeile += c;
    }
  }

  // BOOT-Knopf: nächstes Muster
  bool knopf = digitalRead(KNOPF_PIN);
  if (!knopf && knopfVorher && millis() - knopfZeit > 200) {
    knopfZeit = millis();
    if (autom.an) setzeAutomatik(false);
    naechstesMuster();
  }
  knopfVorher = knopf;

  sensorSchritt();
  bleSchritt();

  // Bild malen
  uint32_t jetzt = millis();
  if (jetzt - letztesBild < FRAME_MS) return;
  letztesBild = jetzt;

  fill_solid(leds, MAX_LEDS, CRGB::Black);
  if (testModus) {
    // Messmodus: mindestens 30 % Helligkeit, damit man gut zaehlen kann
    FastLED.setBrightness(max(helligkeit, (uint8_t)30) * 255 / 100);
    maleTest();
    FastLED.show();
    FastLED.setBrightness(helligkeit * 255 / 100);
    return;
  }
  if (gestoppt) {
    FastLED.show();
    return;
  }
  if (aktuell >= 0) maleMuster(alleMuster[aktuell], jetzt - startAktuell, false);
  if (einmal >= 0) {
    float t = jetzt - startEinmal;
    if (t > alleMuster[einmal].laenge) einmal = -1;
    else maleMuster(alleMuster[einmal], t, true);
  }
  FastLED.show();
}
