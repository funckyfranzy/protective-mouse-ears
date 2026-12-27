#!/usr/bin/env python3
"""Bewegungs-Aufnahme für die Protective Mouse Ears.

Führt Geste für Geste durch, nimmt die Rohdaten des MPU-6050 auf (50 pro Sekunde)
und speichert jede Aufnahme als CSV in messungen/.

Start (Ohren per USB am Laptop):
    .venv/bin/python tools/aufnahme.py
    .venv/bin/python tools/aufnahme.py --sekunden 15        # längere Aufnahmen
    .venv/bin/python tools/aufnahme.py tanzen hüpfen         # eigene Gesten statt der Liste
"""

import argparse
import datetime
import pathlib
import re
import sys
import time

import serial

GESTEN = [
    ("still_sitzen", "Ganz normal still sitzen, wie in einem Vortrag."),
    ("gehen", "Normal herumgehen (oder auf der Stelle gehen)."),
    ("kopf_langsam_drehen", "Den Kopf langsam nach links und rechts drehen, wie beim Umschauen."),
    ("kopf_ruckartig_drehen", "Den Kopf ein paar Mal ruckartig zur Seite drehen, mit Pausen dazwischen."),
    ("nicken", "Ein paar Mal deutlich nicken („ja“)."),
    ("kopf_schuetteln", "Ein paar Mal den Kopf schütteln („nein“)."),
]

ORDNER = pathlib.Path(__file__).resolve().parent.parent / "messungen"
ZEILE = re.compile(r"^R,(\d+),([-\d.]+),([-\d.]+),([-\d.]+),([-\d.]+),([-\d.]+),([-\d.]+)$")


def nimm_auf(port: serial.Serial, sekunden: float) -> list[str]:
    port.reset_input_buffer()
    port.write(b"aufnahme\n")
    zeilen = []
    ende = time.time() + sekunden
    puffer = b""
    while time.time() < ende:
        puffer += port.read(4096)
        *fertig, puffer = puffer.split(b"\n")
        for z in fertig:
            m = ZEILE.match(z.decode(errors="replace").strip())
            if m:
                zeilen.append(",".join(m.groups()))
        rest = ende - time.time()
        print(f"\r  Aufnahme läuft … noch {max(0, rest):4.1f} s, {len(zeilen):4d} Messwerte", end="", flush=True)
    port.write(b"\n")  # Aufnahme in der Firmware beenden
    time.sleep(0.2)
    port.reset_input_buffer()
    print()
    return zeilen


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("gesten", nargs="*", help="eigene Gesten-Namen statt der Standardliste")
    ap.add_argument("--sekunden", type=float, default=10, help="Länge pro Aufnahme (Standard 10)")
    ap.add_argument("--port", default="/dev/ttyACM0")
    args = ap.parse_args()

    gesten = [(g, "Eigene Geste.") for g in args.gesten] if args.gesten else GESTEN
    ORDNER.mkdir(exist_ok=True)

    try:
        port = serial.Serial(args.port, 115200, timeout=0.1)
    except serial.SerialException as e:
        sys.exit(f"Kann {args.port} nicht öffnen: {e}\nSteckt die Platine? Läuft noch eine andere Konsole?")
    time.sleep(0.5)

    print("Bewegungs-Aufnahme 🐭  –  Ohren aufsetzen, USB-Kabel locker lassen.")
    print(f"Jede Aufnahme dauert {args.sekunden:g} s. Enter = los, s = überspringen, q = beenden.\n")

    for i, (name, anleitung) in enumerate(gesten, 1):
        while True:
            print(f"[{i}/{len(gesten)}] {name.replace('_', ' ').upper()}: {anleitung}")
            wahl = input("  Enter = los, s = überspringen, q = beenden: ").strip().lower()
            if wahl == "q":
                port.close()
                print("Beendet.")
                return
            if wahl == "s":
                break
            for n in (3, 2, 1):
                print(f"\r  Start in {n} …", end="", flush=True)
                time.sleep(1)
            print("\r  LOS!          ")
            zeilen = nimm_auf(port, args.sekunden)
            if len(zeilen) < args.sekunden * 20:
                print(f"  ⚠ Nur {len(zeilen)} Messwerte bekommen, da stimmt etwas nicht (Sensor angeschlossen?).")
            stempel = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
            datei = ORDNER / f"{stempel}_{name}.csv"
            datei.write_text("t_ms,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps\n" + "\n".join(zeilen) + "\n")
            print(f"  Gespeichert: {datei.relative_to(ORDNER.parent)}")
            if input("  Nochmal aufnehmen? (n = nein, weiter / w = wiederholen): ").strip().lower() != "w":
                break
        print()

    port.close()
    print("Fertig! Sag Claude Bescheid, dann werte ich die Aufnahmen aus.")


if __name__ == "__main__":
    main()
