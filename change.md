# Wijzigingen


**Kort:** de poort pollt niet meer. Inputs, timers en de motor geven events, en
de poort slaapt tot er iets gebeurt. De poortlogica zelf (wanneer openen, sluiten,
stoppen) blijft dezelfde, behalve de punten in deel 7.

## 1. Fouten in de poortlogica opgelost

- De fouten uit het vorige document `fixes.md` werden opgelost.
- **Getallen op de webpagina's** (2026-12-09): de controller controleert nu zelf
  of elk getal binnen zijn grenzen ligt. Een waarde erbuiten wordt genegeerd en
  de oude waarde blijft. Vroeger deed alleen de browser dat, en een ander
  programma kon bv. EncPpr 0 opslaan (dan klopt het toerental niet meer) of een
  enorme OpsLimt (de maximale looptijd liep dan over). OpsLimt (1-3600 s) en
  SafetyWaitTime (0-600 s) hebben nu ook grenzen op de pagina.
- **Encoderpulsen** (2026-12-09): de teller werd gelezen en daarna op 0 gezet.
  Een puls die net tussen die twee stappen viel, ging verloren. Nu blijft de
  teller doortellen en wordt het verschil met de vorige keer genomen.
- **Opslaan via de webserver** (2026-12-09): elk POST-adres behalve `/advanced`
  bewaarde de gewone instellingen. Nu doet alleen `/` dat; andere adressen
  krijgen 404.
- Bouwt. Nog **niet** getest op het board.

## 2. Modbus wacht op data in plaats van te pollen

De Modbus-taak slaapt tot de UART meldt dat er een volledig bericht binnen is.
Ze kijkt niet meer elke paar milliseconden of er iets is.

De firmwareversie komt van de laatste git-tag `vMAJOR.MINOR.PATCH` (bv. `v0.9.0`).
Bij het bouwen schrijft de `CMakeLists.txt` in de projectmap ze naar het bestand
`VERSION`: één regel per veld (`MAJOR`, `MINOR`, `PATCH`, `COMMIT` = commits sinds
de tag, `HASH`). `VERSION` staat niet in git, want het verandert bij elke commit.
Modbus toont major en minor in register 102 en 103, en CLI-commando 8 toont ze.
Een nieuwe versie: een tag zetten en opnieuw bouwen. Zonder zo'n tag stopt het
bouwen met een duidelijke melding.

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
`SafetyActions` (terugrijden, koppelalarm resetten). Zie deel 11.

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
- Coil 9 (autoclose) is nu een schakelaar, zie deel 9. Hij geldt ook na teach,
  zoals de schakelaar op het board.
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

## 9. Modbus-knoppen werken zoals de echte knoppen

**Probleem:** staat Modbus coil 1 (Open) of 4 (Pedestrian) aan, dan sluit
autoclose de poort toch. Modbus gaf alleen één druk door en zag niet dat de coil
aan bleef. Een ingehouden knop op het board houdt autoclose wel tegen.

**Oplossing:** een Modbus-coil wordt een tweede contact, parallel met de knop op
het board. De ingang staat aan zolang de knop **of** de coil aan staat. Aangaan
is de druk, uitgaan is loslaten: dezelfde events als bij de knop. De poortlogica
zelf verandert niet.

Stappen:
1. **`signals`** (klaar): onthoudt per ingang of de pin en Modbus ze aan zetten,
   en geeft voor beide dezelfde events. Nog niet in gebruik, dus nog geen ander
   gedrag. Een test op de pc controleert het.
2. **Inputs op het board** (klaar): melden zich via `signals`. Welk event bij
   welke ingang hoort, staat nu op één plaats. Alleen `signals` zet nog een
   level. Het gedrag blijft hetzelfde.
3. **Modbus** (klaar): onthoudt coils 1-4. Aan = knop ingehouden, uit =
   losgelaten. Elke coil in een FC15-blok telt, ook de nullen. Dezelfde waarde
   nog eens schrijven doet niets. FC05 met een andere waarde dan 0xFF00 of 0x0000
   geeft een foutmelding (exception 03). Modbus-registers 1-22 tonen alleen de
   pinnen.
   **Gedrag:** een Modbus-master die alleen 0xFF00 stuurt, houdt de knop
   ingedrukt tot hij 0x0000 stuurt. De testscripts sturen nu aan en daarna uit.
4. **Coil 9** (klaar): een tweede autoclose-schakelaar, naast de schakelaar op het
   board. Coil 9 aan = autoclose aan, uit = uit (tenzij de schakelaar op het
   board aan staat). Hij wisselt niet meer bij elke 1: een blok dat opnieuw
   geschreven wordt, verandert niets meer.
   **Gedrag:** een master die alleen 0xFF00 stuurt, zet autoclose aan en laat het
   aan tot hij 0x0000 stuurt.

- Na een herstart van de controller staan alle Modbus-coils uit. Een master die
  alleen bij een verandering schrijft (de em4), zet ze pas weer aan bij zijn
  volgende verandering.
- Stap 1 t/m 4 bouwen, de tests op de pc slagen. Nog **niet** getest op het board.
- Te testen na stap 2: alle ingangen werken zoals voordien (knoppen, eindeloop,
  fotocel, veiligheidslijst, koppelalarm, Wi-Fi-schakelaar). Een ingang die al
  aan staat bij het opstarten geeft geen druk.
- Te testen na stap 3:
  - Coil 1 aan laten: de poort opent en blijft open, ook met autoclose aan. Coil 1
    uit: autoclose telt vanaf dan.
  - Coil 4 aan laten: de poort blijft op de voetgangerspositie. Uit: autoclose.
  - Knop op het board en coil samen aan: één van de twee loslaten houdt de poort
    nog open.
  - Modbus-registers 1-4 tonen alleen de knoppen op het board.
- Te testen na stap 4:
  - Coil 9 aan: autoclose aan. Coil 9 uit: autoclose uit.
  - Coil 9 aan en daarna coil 10 of 11 veranderen: autoclose blijft aan.
  - Schakelaar op het board aan en coil 9 uit: autoclose blijft aan.
- De Modbus-mapping zegt bij coils 1-4 en 9 nog "simulate momentary pushbutton".
  Dat wordt: aan = ingehouden (schakelaar aan), uit = losgelaten (schakelaar
  uit), zoals op het board.

## 10. Positie van de poort bewaren na een stroomonderbreking

Doel: na een stroomonderbreking weet de controller waar de poort staat, en hoeft
hij niet meer traag naar de sluitpositie te rijden. De positie komt in een
ringbuffer in een eigen stuk flash (`poslog`). We doen dit in 7 kleine stappen.

1. **Plaats in de flash** (klaar): de module heeft 8 MB flash (nagelezen op de
   chip), maar de firmware stond op 2 MB. Nu staat ze op 8 MB. De indeling staat
   in het nieuwe bestand `partitions.csv`: de app krijgt 2 MB in plaats van 1 MB
   (die was voor 92% vol) en daarachter komt `poslog` van 1 MB. De instellingen
   en teach blijven op dezelfde plaats.
   **Gedrag:** niets verandert, `poslog` wordt nog niet gebruikt.
2. **Schrijven en lezen** (klaar): nieuwe klasse `PositionLog` in `config`. Ze
   schrijft een record van 16 bytes (positie, volgnummer, bewegend of stil, CRC)
   achter het vorige. Bij het opstarten kijkt ze naar het eerste record van elke
   sector. In de sector met het hoogste volgnummer (en de volgende, voor als het
   eerste record daar beschadigd is) zoekt ze het nieuwste record met een juiste CRC.
   **Gedrag:** niets verandert, de poort gebruikt de klasse nog niet.
3. **De ring afmaken** (klaar): na het laatste record gaat `write()` verder vooraan.
   Flash moet eerst gewist worden, en dat legt de hele firmware even stil. Daarom
   wist de nieuwe functie `eraseAhead()` vooraf: ze houdt 2 lege sectoren klaar,
   genoeg voor ruim 10.000 pulsen (± 22 m) rijden. Ze mag alleen lopen als de poort stilstaat.
   `begin()` slaat half geschreven plaatsen over en maakt een onderbroken wisbeurt af.
   Is er geen lege plaats meer, dan bewaart `write()` niets en blijft de oude data heel.
   **Gedrag:** niets verandert, de poort gebruikt de klasse nog niet.
4. **Uitlopen meetellen** (klaar): na het stoppen rolt de poort nog even door.
   `untilStandstillAction()` las die pulsen wel, maar telde ze niet bij de positie.
   Nu wel. De log toont de positie bij het stoppen en bij stilstand.
   **Gedrag:** de positie na een stop klopt beter. De poort rijdt en stopt zoals voorheen.
5. **Bewaren, nog niet gebruiken** (klaar): de poort bewaart haar positie bij de start
   van een beweging, daarna elke 20 pulsen (± 4 cm), en bij stilstand. Per pulsen en
   niet per seconde, want dan is de fout bij elke snelheid even klein. Na een
   veiligheidsstop is het record "bewegend", want de poort kan nog uitlopen of
   terugrijden. Tijdens teach en homing wordt niets bewaard: de positie is dan nog niet
   gekend. Wissen gebeurt bij stilstand, na het bewaren. Bij het opstarten toont de log
   hoeveel de bewaarde positie afwijkt van de echte.
   **Gedrag:** de poort rijdt zoals voorheen, ook na het opstarten (homing). Enkel als er
   gewist moet worden, reageert ze bij stilstand ± 40 ms later.
6. **Positie gebruiken na "gestopt"** (klaar): stond de poort stil tussen de twee
   eindeschakelaars, dan vertrekt ze bij het opstarten van de bewaarde positie en sluit
   ze gewoon, zonder homing. In alle andere gevallen blijft het zoals voorheen:
   - een eindeschakelaar is actief: die positie geldt.
   - geen record, of het laatste is "bewegend": traag sluiten (homing).
   - het record zegt "volledig open" of "volledig dicht", maar die eindeschakelaar is
     niet actief: de poort is verplaatst zonder stroom, dus homing.
   De log toont nu ook de positie waarop de sluitschakelaar bereikt wordt. Hoe dichter
   bij 0, hoe beter de positie klopte.
   **Gedrag:** na een stroomonderbreking bij stilstand sluit de poort op normale snelheid
   en met de normale veiligheden: een fotocel laat ze nu terug openen (volgens de
   instelling), terwijl homing wachtte. Is de poort met de hand verplaatst van en naar een
   plaats tussen de eindeschakelaars, dan merkt de controller dat niet.

- Stap 1 is geflasht en start op (2026-12-22): de opstartlog toont 8 MB en de
  partitie `poslog` van 1 MB, en de instellingen worden nog gelezen. Nog **niet**
  getest met een echte poort.
- Stap 2 is getest op het board met een tijdelijke test (weer verwijderd): 3 records
  schrijven, herstarten, het laatste record komt terug. Zoeken duurt 20 ms bij
  het opstarten, schrijven 0,2 tot 0,4 ms. De test op de pc
  (`components/config/test`) slaagt, ook met een rondgelopen ring en beschadigde records.
- Stap 3 is getest op de pc met nagebootste flash: 3 keer rond, en 269 keer de stroom
  weg op een willekeurig moment, ook midden in het schrijven of wissen. Op het board
  (tijdelijke test, weer verwijderd): 66.000 records, dus een volle ronde, en na een
  herstart komt het laatste terug. Een sector wissen duurt ongeveer 40 ms, schrijven
  0,26 ms (hoogstens 1,4 ms). Nog **niet** getest: de stroom echt uittrekken tijdens
  het schrijven of wissen.
- Stap 4 bouwt en start op het board, maar is **niet** getest met een echte poort. Te
  testen: stoppen op volle snelheid, open en dicht. Bij openen moet de positie bij
  stilstand gelijk of hoger zijn dan bij de stop, bij sluiten gelijk of lager.
  In de opname van 18-12 kwamen er na een trage stop geen pulsen meer bij.
- Stap 5 is getest op het board met een nagebootste poort (tijdelijke test, weer
  verwijderd): 100 pulsen per seconde, met een herstart tijdens openen, tijdens sluiten
  en bij stilstand. De bewaarde positie week 6, 7 en 0 pulsen af. Nog **niet** getest
  met een echte poort of door de stroom echt uit te trekken.
- Stap 6 is getest op het board met de nagebootste poort: 5 keer opstarten, waarvan 1 keer
  met een bruikbare positie (353 bewaard, sluitschakelaar bereikt op 0) en 4 keer homing
  zoals het hoort. Nog **niet** getest met een echte poort.
- Flashen **zonder** de hele chip te wissen, anders zijn de instellingen en teach weg.

## 11. Volgende stappen
Bewust nog **niet** gedaan:
   - Teach en het zoeken van de positie blijven wachtlussen. Ze lopen alleen bij
     het opstarten, als er nog niets anders te doen is.
   - `SafetyActions` (terugrijden, koppelalarm resetten) blijft wachten: kort, en
     te riskant om zonder poort te veranderen.
