#!/usr/bin/env python3
"""Wertet die Aufnahmen in messungen/ aus (ohne Zusatzpakete).

    .venv/bin/python tools/auswertung.py              # alle Aufnahmen
    .venv/bin/python tools/auswertung.py messungen/*nicken*.csv

Zeigt pro Aufnahme: Lage der Schwerkraft, welche Drehachse dominiert, Spitzenwerte,
und was die aktuelle Firmware-Logik daraus machen würde.
"""

import csv
import math
import pathlib
import sys

ORDNER = pathlib.Path(__file__).resolve().parent.parent / "messungen"

# Werte wie in data/muster.json
SCHWELLE_BEWEGUNG = 0.02
SCHWELLE_DREHUNG = 150


def lade(datei):
    with open(datei) as f:
        zeilen = [[float(x) for x in z] for z in list(csv.reader(f))[1:] if len(z) == 7]
    return zeilen


def mittel(werte):
    return sum(werte) / len(werte) if werte else 0.0


def gyro_versatz(dateien):
    """Gyro-Nullpunkt aus der Still-Aufnahme (der MPU-6050 zeigt in Ruhe nie genau 0)."""
    still = [d for d in dateien if "still" in d.name and len(lade(d)) > 50]
    if not still:
        return [0.0, 0.0, 0.0]
    z = lade(still[-1])
    return [mittel([r[4 + i] for r in z]) for i in range(3)]


def simuliere_firmware(z, versatz):
    """Rechnet die aktuelle Logik aus src/main.cpp nach."""
    grund, aktiv = -1.0, 0.0
    aktiv_max, ueber = 0.0, 0
    drehungen, letzte = 0, -1e9
    for r in z[25:]:
        t = r[0]
        betrag = math.sqrt(r[1] ** 2 + r[2] ** 2 + r[3] ** 2)
        if grund < 0:
            grund = betrag
        grund = 0.99 * grund + 0.01 * betrag
        aktiv = 0.95 * aktiv + 0.05 * abs(betrag - grund)
        aktiv_max = max(aktiv_max, aktiv)
        ueber += aktiv > SCHWELLE_BEWEGUNG
        dreh = math.sqrt(sum((r[4 + i]) ** 2 for i in range(3)))  # Firmware zieht den Versatz (noch) nicht ab
        if dreh > SCHWELLE_DREHUNG and t - letzte > 1500:
            drehungen += 1
            letzte = t
    n = max(1, len(z) - 25)
    return aktiv_max, 100 * ueber / n, drehungen


def nulldurchgaenge(werte, mindest):
    """Wie oft wechselt das Vorzeichen bei deutlicher Drehung (Hin-und-her-Bewegungen)."""
    zaehler, vorher = 0, 0
    for w in werte:
        if abs(w) < mindest:
            continue
        s = 1 if w > 0 else -1
        if vorher and s != vorher:
            zaehler += 1
        vorher = s
    return zaehler


def main():
    dateien = [pathlib.Path(p) for p in sys.argv[1:]] or sorted(ORDNER.glob("*.csv"))
    versatz = gyro_versatz(dateien)
    print(f"Gyro-Nullpunkt (aus still sitzen): x {versatz[0]:+.1f}  y {versatz[1]:+.1f}  z {versatz[2]:+.1f} Grad/s\n")
    print(f"{'Aufnahme':24} {'Hz':>3} {'Schwerkraft x/y/z':>18} {'Achse':>5} "
          f"{'RMS x/y/z (°/s)':>17} {'max°/s':>6} {'Wechsel':>7} {'aktiv max':>9} {'%Bew':>5} {'Zuck':>4}")
    for d in dateien:
        z = lade(d)
        if len(z) < 50:
            continue
        name = d.stem.split("_", 1)[1] if "_" in d.stem else d.stem
        dauer = (z[-1][0] - z[0][0]) / 1000
        hz = len(z) / dauer if dauer else 0
        a = [mittel([r[1 + i] for r in z]) for i in range(3)]
        g = [[r[4 + i] - versatz[i] for r in z] for i in range(3)]
        rms = [math.sqrt(mittel([w * w for w in achse])) for achse in g]
        haupt = max(range(3), key=lambda i: rms[i])
        spitze = max(math.sqrt(sum(g[i][k] ** 2 for i in range(3))) for k in range(len(z)))
        wechsel = nulldurchgaenge(g[haupt], 40)
        aktiv_max, prozent, zuck = simuliere_firmware(z, versatz)
        print(f"{name:24} {hz:3.0f} {a[0]:+5.2f}/{a[1]:+5.2f}/{a[2]:+5.2f} {'xyz'[haupt]:>5} "
              f"{rms[0]:5.0f}/{rms[1]:5.0f}/{rms[2]:5.0f} {spitze:6.0f} {wechsel:7d} "
              f"{aktiv_max:9.3f} {prozent:5.0f} {zuck:4d}")
    print("\nAchse = Drehachse mit der meisten Bewegung. Wechsel = Richtungswechsel über 40 °/s.")
    print(f"aktiv max / %Bew = Bewegungs-Wert der Firmware (Schwelle {SCHWELLE_BEWEGUNG} g) und Anteil der Zeit darüber.")
    print(f"Zuck = wie oft die Firmware das Ohrenzucken ausgelöst hätte (Schwelle {SCHWELLE_DREHUNG} °/s).")


if __name__ == "__main__":
    main()
