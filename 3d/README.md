# 3D-Modell: Haarreif mit Ohren

`cat-ears.scad` stammt unverändert aus
[zebreus/parametric-cat-ears](https://github.com/zebreus/parametric-cat-ears)
und steht unter der **GNU AGPL-3.0** (siehe [LICENSE](LICENSE)).
Die Lizenz gilt für die Dateien in diesem Ordner.

Öffnen und anpassen mit [OpenSCAD](https://openscad.org/) (Customizer-Parameter oben in der Datei).
Die Form soll später auch die Grundlage für den Muster-Editor sein (siehe PLAN.md).

## Haarreif mit Elektronik-Box: `cat-ears-box.scad`

Kopie von `cat-ears.scad` mit zusätzlichem Abschnitt **„Elektronik-Box“** (ebenfalls AGPL-3.0).
In OpenSCAD: *Fenster → Customizer* öffnen, dann lassen sich alle Werte mit Reglern ändern.

- **Position:** `boxBogen` (oben / mitte / unten), `boxWinkel`, `boxSeite`
- **Innenmaße:** `boxInnenLaenge` (entlang Haarreif), `boxInnenHoehe` (senkrecht zur Druckplatte),
  `boxInnenTiefe` (vom Kopf weg), Wand- und Bodenstärke
- **Öffnungen:** USB-C am Ende Richtung Haarreif-Ende, Kabelloch für den LED-Streifen Richtung Scheitel
- **Deckel:** liegt neben der Box, Rand wird eingesteckt, `deckelSpiel` für stramm/locker
- Blau/lila durchsichtig: ESP32-C3 und MPU-6050 als Vorschau (werden nicht gedruckt)

Gedruckt wird alles flach, ohne Stützmaterial: Die Box steht auf der Druckplatte und ist oben offen.
Beim Tragen zeigt die Box also nach hinten oder vorne, je nachdem wie herum man den Reif aufsetzt.
