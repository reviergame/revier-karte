# revier-karte

Karte für das Handyspiel REVIER. Jeden Dienstag berechnet GitHub sie neu aus OpenStreetMap-Daten und legt sie als fertige Dateien auf Cloudflare: https://revier-karte.reviergame-app.workers.dev

- `karte.cpp` wählt Straßen, Flächen, Gewässer, Orte, Sehenswürdigkeiten und Häuser aus und teilt sie in Pakete von etwa 7 x 7 km. Der Aufbau steht oben in der Datei.
- `pruefen.mjs` prüft das Ergebnis. Schlägt etwas fehl, bleibt die alte Karte online und GitHub schickt eine E-Mail.
- `.github/workflows/karte.yml` ist der Ablauf. Von Hand starten: Actions, „Karte berechnen“, „Run workflow“. Sachsen ist nur zum Testen da und ersetzt die Karte von Deutschland.
- `STAND.md` zeigt den letzten Lauf.

Einmalig nötig: Geheimnis `CLOUDFLARE_API_TOKEN` (Berechtigung „Workers-Skripts: Bearbeiten“) und Variable `CLOUDFLARE_ACCOUNT_ID`.

## Lizenz der Kartendaten

© [OpenStreetMap-Mitwirkende](https://www.openstreetmap.org/copyright), [Open Database License 1.0](https://opendatacommons.org/licenses/odbl/1-0/). Auszüge von der [Geofabrik](https://download.geofabrik.de/). Die berechneten Dateien stehen unter derselben Lizenz.
