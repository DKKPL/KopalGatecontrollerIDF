# Wijzigingen


**Kort:** de poort pollt niet meer. Inputs, timers en de motor geven events, en
de poort slaapt tot er iets gebeurt. De poortlogica zelf (wanneer openen, sluiten,
stoppen) blijft dezelfde, behalve de punten in deel 7.

## 1. Fouten in de poortlogica opgelost

- De fouten uit het vorige document `fixes.md` werden opgelost.

## 2. Modbus wacht op data in plaats van te pollen

De Modbus-taak slaapt tot de UART meldt dat er een volledig bericht binnen is.
Ze kijkt niet meer elke paar milliseconden of er iets is.

## 3. Inputs via interrupts

- Elke input (knoppen, eindeloopschakelaars, fotocel, veiligheidslijst, ...)
  krijgt een interrupt. Na een korte wachttijd (debouncing) wordt de pin gelezen.
- Nieuwe component `signals` met twee dingen:
  - **event**: er is iets gebeurd (knop ingedrukt, fotocel veranderd, ...). Het
    event blijft staan tot de poort het verwerkt.
  - **level**: hoe een ingang nu staat (knop ingehouden, fotocel onderbroken, ...).
    Het level verandert alleen als de ingang echt verandert.
- De Modbus-registers voor de ingangen lezen nu deze levels.

## 4. Timers in plaats van de klok vergelijken

- Elke wachttijd is een timer die zelf afloopt en de poort wakker maakt:
  slot, gangverlichting, autoclose, wachttijd veiligheidslijst, maximale looptijd
  en de duurtest. Voorgaand werd de registratietijd vergeleken en dat was minder accuraat.
- Vroeger werd de poort in stilstand elke 100 ms wakker om de klok te
  vergelijken. Nu slaapt ze tot er iets gebeurt.
- De tijden blijven hetzelfde; ze lopen nu juist af in plaats van tot 100 ms te laat.

## 5. Motorbeweging in een eigen klasse (`Motion`)

- Alles wat de motor tijdens het rijden doet, zit in `Motion`: positie (encoder),
  snelheidszones, helling, koppelzone bij dicht en de trace.
- De poort zegt alleen `start` en `stop`. Tijdens het rijden geeft `Motion` elke
  10 ms een tick-event dat de poort wakker maakt om de snelheid enzo aan te passen.
- Snelheid en koppel worden exact zoals voordien berekend.

## 6. Geen wachtlussen meer in de toestanden

Vroeger stond de poort op een paar plaatsen in een wachtlus. Dan zag ze geen
knoppen en geen veiligheden. Die lussen zijn weg.

- Elke toestand heeft `enter` (één keer bij binnenkomen), `run` (bij elk event)
  en `exit` (één keer bij verlaten). `goTo(volgende, reden)` wisselt van
  toestand; de nieuwe toestand draait meteen.
- **Stoppen** (`ClosingNormalStop`, `OpeningNormalStop`): de motor stopt één keer
  in `enter`. Een timer kijkt elke 10 ms of de motor stilstaat. Slot en licht
  wachten op die stilstand, zoals voordien.
- **Veiligheden** (de vier veiligheidstoestanden): de motor stopt in `enter`. Bij
  elk event kijkt de toestand of alles weer vrij is.
- **Starten**: `startMotor` doet één stap (slot open, voorwaarschuwing,
  ontgrendelbeweging) aan de hand van timers. Stappen, volgorde en tijden
  blijven hetzelfde.
- **Rijden** (`Opening`, `Closing`): de motor start pas als niets de beweging
  tegenhoudt (veiligheid, eindeloop, stopknop, voetgangerspositie).

Nog wel wachtlussen: teach en het zoeken van de positie na opstarten, en
`SafetyActions` (terugrijden, koppelalarm resetten). Zie deel 10.

## 7. Gedrag dat verandert t.o.v. de poll verise

**Knoppen**
- De poort reageert op het **indrukken**, niet op het inhouden. Een ingehouden
  knop start de poort niet opnieuw na een stop; alleen een nieuwe druk doet dat.
- Een knop moet 40 ms stabiel zijn. Een druk komt dus
  tot 30 ms later. Pulsen korter
  dan 40 ms tellen niet, maar is irrealistisch in realiteit.
- Close tijdens het openen: stoppen, dan sluiten, ook bij een heel
  korte druk. Open tijdens het sluiten: stoppen, dan openen. Bij de poll versie moest de
  knop na de stilstand nog ingedrukt zijn. Omdat dit kort na de eerste druk gecheckt werd, was de poort al dat gedrag aan het vertonen.
- OSC blijft zoals in de polling versie: één druk is één stap.

**Starten**
- Een stop of veiligheid tijdens de voorwaarschuwing stopt de start **voordat**
  de motor draait. In de polling versie wachtte de poort blind en startte de motor toch even.
- Na zo'n afgebroken start gaat het slot meteen weer dicht en het zwaailicht uit.
  De volgende start ontgrendelt opnieuw, met de ontgrendelbeweging.
- Teach stopt de ontgrendelbeweging meteen als de poort al aan de eindeloop staat.

**Veiligheden**
- Veiligheidslijst geraakt tijdens het uitlopen: de poort reageert meteen, niet
  pas na de stilstand.
- Tijdens het wachten op de veiligheden bepaalt een **nieuwe** druk wat de poort
  daarna doet. Een knop die al vóór het wachten ingehouden was, telt niet meer.
  Zonder druk volgt de poort de instellingen (verder, stoppen of omkeren).
- Koppelalarm tijdens dat wachten: één volledige reset-ronde (tot 100 pogingen,
  ongeveer 40 s). Blijft het alarm aan, dan volgt de volgende poging bij het
  volgende event (bv. de fotocel die vrijkomt). In de polling versie bleef elke 10 ms proberen.

**Modbus**
- Coils 1-4 (bewegingen) tijdens teach tellen niet. In de polling versie werden ze bewaard
  en na teach uitgevoerd; een oud Open-commando dat plots uitgevoerd wordt, is
  gevaarlijk.
- Coil 9 (autoclose aan/uit) tijdens teach telt wel, na teach. Twee keer telt
  als één keer.
- Coil 9 kan autoclose niet uitzetten als de schakelaar aan staat.
- Open ingehouden: Modbus Close, OSC en Pedestrian tellen niet (Open wint).

## 8. Te testen op de poort

**Knoppen en Modbus**
- Open, Close, OSC en Pedestrian, tijdens het rijden en in stilstand, ook via
  de afstandsbediening (elke druk telt).
- Close tijdens het openen en Open tijdens het sluiten: stoppen, dan omkeren.
  OSC tijdens het rijden: alleen stoppen.
- Open ingehouden: autoclose start niet, Close en Pedestrian doen niets.
- Modbus coils 1-4 en 9, register 21 (richting).

**Veiligheden**
- Fotocel, veiligheidslijst en koppelalarm tijdens openen en sluiten, met elke
  instelling (wachten of omkeren, hervatten of stoppen).
- Veiligheidslijst: pas vrij na de ingestelde wachttijd.
- Koppelalarm dat aan blijft: de poort probeert tot het maximum en stopt dan.
  Tijdens het wachten op een veiligheid: één reset-ronde, nieuwe poging als de
  veiligheid vrijkomt.
- Sluiten vanuit de voetgangerspositie, fotocel in de voetgangerszone ("wachten
  op veiligheden" aan): na vrijgave terug naar de voetgangerspositie.

**Slot, zwaailicht en licht**
- Volledig dicht: het slot sluit meteen. Meteen weer openen geeft de
  voorwaarschuwing en (elektromagneetslot) de ontgrendelbeweging.
- Slot na de inactiviteitstijd, met voorwaarschuwing bij de volgende beweging.
- Stop of fotocel tijdens de voorwaarschuwing: de motor start niet, het slot
  sluit weer, het zwaailicht gaat uit. Daarna openen: weer ontgrendelen.
- Na een stop tijdens het rijden wachten slot, licht en een volgende knop tot de
  motor echt stilstaat.
- Gangverlichting gaat uit na de ingestelde tijd.

**Beweging**
- Volledig openen en sluiten: vertragen bij het einde, zacht duwen in de
  koppelzone bij dicht, positie klopt na elke beweging.
- Autoclose na de ingestelde tijd, ook na het vrijkomen van de fotocel.
- Pedestrian: stopt op de voetgangerspositie, ook als Pedestrian tijdens het
  rijden wordt ingedrukt.
- Teach en het zoeken van de positie na opstarten.
- Maximale looptijd.
- De trace-pagina toont de beweging.

## 9. Open punten

- **Koppelzone bij dicht**: de 1,5 s volle kracht bij het starten in de zone komt
  alleen als de vorige beweging geen sluiting was. Sluiten → stop → sluiten krijgt
  die extra kracht niet. Mogelijk blijft de poort staan of geeft ze een
  koppelalarm. Bestaand gedrag, na te kijken op de poort.
- **Pulsen tijdens het uitlopen** na een stop worden niet bij de positie geteld.
  Bestaand gedrag, na te kijken of dat zo hoort.

## 10. Volgende stappen

1. **Testen op een echte poort** (deel 8).
2. `gate_controller.cpp` opruimen: openen en sluiten (en hun stop- en
   veiligheidstoestanden) hebben bijna dezelfde code. Samenvoegen met één
   `opening`-bool, zonder gedragswijziging.
3. Bewust nog **niet** gedaan:
   - Teach en het zoeken van de positie blijven wachtlussen. Ze lopen alleen bij
     het opstarten, als er nog niets anders te doen is.
   - `SafetyActions` (terugrijden, koppelalarm resetten) blijft wachten: kort, en
     te riskant om zonder poort te veranderen.

## 11. Opruimen `gate_controller.cpp` (dubbele code)

Stap per stap, zoals gekozen op de reviewpagina "Gate Controller Cleanup".
Het gedrag van de poort verandert niet.

- **p1** (2026-12-07): de keuze bij een Pedestrian-druk (naar de
  voetgangerspositie, of helemaal dicht als de poort er al staat) stond 4 keer
  in de code. Nu is het één functie: `moveToPedestrianPosition()`. In de twee
  veiligheidslijst-toestanden is de logtekst korter ("after safety" valt weg).
  Bouwt. Nog **niet** getest op het board (niet aangesloten).
- **p2** (2026-12-07): de controle "voetgangersmodus en de voetgangerspositie
  bereikt: stoppen" stond 3 keer in de code (openen, sluiten en bij het lezen
  van de encoder). Nu is het één functie: `stopAtPedestrianPosition()`. De drie
  logteksten worden één ("Pedestrian position reached"). Bouwt. Nog **niet**
  getest op het board (niet aangesloten).
- **p3** (2026-12-07): `isInPedestrianArea()` deed hetzelfde als
  `checkPedestrianDirection() == 0` (de poort staat op de voetgangerspositie,
  binnen de marge van 0,1 m). De functie is weg; `updatePedestrianMode()`
  gebruikt nu `checkPedestrianDirection()`. Bouwt. Nog **niet** getest op het
  board (niet aangesloten).
- **p4** (2026-12-07): twee `goTo()`-oproepen naar de toestand waarin de poort
  al stond (Closing in `runClosing()`, Opening in `runOpening()`) deden niets.
  Ze zijn weg. Bouwt. Nog **niet** getest op het board (niet aangesloten).
- **b1** (2026-12-07): nieuwe functies `getMoveStep(opening)` (Opening of
  Closing) en `getStopStep(opening)` (OpeningNormalStop of ClosingNormalStop).
  Nog niet gebruikt; de volgende stappen (s1, s2, n5, m1) gebruiken ze. Bouwt.
- **s2** (2026-12-07): de twee veiligheidslijst-toestanden
  (SafetyOpenCloseAfterClosing en SafetyOpenCloseAfterOpening) hadden dezelfde
  code. Nu is het één functie: `runSafetyEdgeStop(opening)`. Enkel de
  instelling (WaitSocDc bij sluiten, WaitSocDo bij openen) en de richting
  verschillen. De 8 toestanden blijven. De logteksten zonder knopdruk zijn
  korter ("Safety edge: reverse", "Safety edge clear"). Bouwt. Nog **niet**
  getest op het board (niet aangesloten).
- **Namen** (2026-12-08): de nieuwe namen ClosingEdgeHit/OpeningEdgeHit en
  ClosingBlocked/OpeningBlocked zijn teruggedraaid: de klant wil de namen van
  de toestanden niet veranderd. Alle toestanden en hun functies heten weer
  zoals voordien. Bouwt.
- **s1** (2026-12-08): de twee foto-/koppelalarm-toestanden
  (SafetyCloseAfterClosing en SafetyOpenAfterOpening) hadden bijna dezelfde
  code. Nu is het één functie: `runSafetyStop(opening)`. Enkel de instelling
  (WaitScDc bij sluiten, WaitSoDo bij openen) en de richting verschillen; enkel
  bij sluiten blijft de voetgangersmodus behouden voor het heropenen (zoals
  voordien). De 8 toestanden en hun namen blijven. Kortere logteksten ("Retry
  max reached", "Safety: reverse", "Safety clear"). Bouwt. Nog **niet**
  getest op het board (niet aangesloten).
