# Wijzigingen

Status (2026-12-02): alles bouwt, board B start op en haalt de Modbus-test (47/47).
Nog **niet getest op een echte poort**.

## 1. Fouten in de poortlogica opgelost

- De fouten uit het vorige document `fixes.md` werde opgelost.

## 2. Modbus wacht op data in plaats van te pollen

De Modbus-taak slaapt tot de UART meldt dat er een volledig bericht binnen is.
Ze kijkt niet meer elke paar milliseconden of er iets is. Dit is nu interrupt based

## 3. Inputs via interrupts

- Elke input (knoppen, eindeloopschakelaars, fotocel, veiligheidslijst, ...)
  krijgt een interrupt. Na een korte wachttijd (debouncing) wordt de pin gelezen.
- Nieuwe component `signals` met twee dingen:
  - **event**: er is iets gebeurd (knop ingedrukt, fotocel veranderd, ...). Dit event wordt pas gecleared wanneer uitgelezen.
  - **level**: hoe een ingang nu staat (knop ingehouden, fotocel onderbroken, ...).De staat hiervan past aan wanneer de input daadwerkelijk wijzigt. 
- De Modbus-registers voor de ingangen lezen nu deze levels.

## 4. Drukken is een event, inhouden is een level

- De poort reageert op het **indrukken** van een knop. Dus op het event en niet op het level.
- Inhouden telt alleen waar het iets betekent.

**Gedrag dat verandert:**
- Een knop die ingehouden blijft, start de poort niet opnieuw na een stop.
  Alleen een nieuwe druk doet dat.
- Na een veiligheid (fotocel, veiligheidslijst, ...) wacht de poort tot alles vrij
  is. Een knop die tijdens dat wachten wordt ingedrukt, bepaalt wat de poort daarna
  doet. Zonder druk volgt de poort de instellingen: verder rijden, stoppen of
  omkeren. Een knop die al vóór het wachten werd ingehouden, telt niet meer.

**Fout opgelost** (gevonden met de simulator): Open drukken tijdens het openen
bleef bewaard. Open, Open en dan Close liet de poort kort stoppen en daarna
opnieuw openen. Nu vergeet de poort een Open-druk tijdens het openen en een
Close-druk tijdens het sluiten, net zoals de knoppen op de oude versie (`main`).

## 5. Timers in plaats van de klok vergelijken

- Elke wachttijd is nu een timer die zelf afloopt en de poort wakker maakt:
  slot, gangverlichting, autoclose, wachttijd veiligheidslijst, maximale looptijd
  en de duurtest.
- Vroeger werd de poort in stilstand elke 100 ms wakker om de klok te
  vergelijken. Nu slaapt ze tot er iets gebeurt.
- De wachttijden zelf blijven hetzelfde; ze lopen nu juist af in plaats van tot
  100 ms te laat.

## 6. Motorbeweging in een eigen klasse (`Motion`)

- Alles wat de motor tijdens het rijden doet, zit nu in `Motion`: positie
  (encoder), snelheidszones, helling, koppelzone bij dicht en de trace.
- De poort zegt alleen nog `start` en `stop`. Tijdens het rijden geeft `Motion`
  elke 10 ms een tick-event; dat maakt de poort wakker. Er is geen vaste
  10 ms-wachttijd meer in de lus.
- De logica van snelheid en koppel is exact dezelfde als voordien.
- Bestaand gedrag, nu duidelijker zichtbaar: na een stop wacht de poort tot de
  motor stilstaat. De pulsen tijdens dat uitlopen worden **niet** bij de positie
  geteld. Na te kijken of dat zo hoort.

## 7. Toestanden met enter, run en exit (deel 1)

- Elke toestand heeft nu drie functies: `enter` (één keer bij het binnenkomen),
  `run` (bij elk event) en `exit` (één keer bij het verlaten). `enter` en `exit`
  zijn nog leeg.
- `goTo(volgende, reden)` wisselt van toestand: eerst `exit` van de oude, dan
  `enter` van de nieuwe.
- Na een wissel draait de nieuwe toestand meteen, zonder op een event te wachten.
- **Fout opgelost**: sinds stap 5 (timers) startte een druk vanuit stilstand de
  motor pas bij het volgende event. Nu start hij meteen.

## 8. Toestanden met enter, run en exit (deel 2: stoppen)

- `ClosingNormalStop` en `OpeningNormalStop` stoppen de motor nu één keer in
  `enter`, niet meer bij elk event. Ook de teller voor koppel-pogingen staat nu
  in `enter`.
- De controle na teach ("Pedestrian ingehouden bij opstarten") blijft in `run`.
  In `enter` werd het Pedestrian-event bij opstarten meteen weer gewist, omdat
  `enter` dan nog tijdens teach loopt. **Fout opgelost** (gevonden met de
  simulator).
- De wachtlus "wacht tot de motor stilstaat" is weg. Een timer maakt de poort
  elke 10 ms wakker tot de motor stilstaat; daarna gaat de toestand verder zoals
  voordien. Een knop die tijdens het uitlopen wordt ingedrukt, telt daarna nog.
- Slot en gangverlichting wachten ook tot de motor stilstaat, zoals voordien.

**Gedrag dat verandert (klein):**

Na een stop loopt de motor nog even uit. Vroeger stond de poort tijdens dat
uitlopen in een wachtlus en deed ze niets anders. Nu werkt ze gewoon door.

- **Veiligheidslijst geraakt tijdens het uitlopen.**
  - Vroeger: de poort reageerde pas als de motor stilstond (bv. kort
    terugrijden).
  - Nu: ze reageert meteen, nog tijdens het uitlopen.
- **Eindeloop dicht bereikt tijdens het uitlopen.**
  - Vroeger: de poort merkte "volledig dicht" pas bij het volgende event (een
    knop, een timer, ...). Tot dan deed ze niet wat bij "dicht" hoort: het
    koppelalarm resetten, de wifi-timer starten, de duurtest verder zetten, de
    voorwaarschuwing bij de volgende start klaarzetten.
  - Nu: ze merkt het meteen zodra de motor stilstaat.

## 9. Toestanden met enter, run en exit (deel 3: veiligheden)

- De vier veiligheidstoestanden stoppen de motor nu één keer in `enter`.
- De wachtlus "wacht tot alle veiligheden vrij zijn" is weg. De toestand kijkt
  bij elk event opnieuw; de fotocel, de veiligheidslijst, het koppelalarm en de
  wachttijd van de veiligheidslijst maken de poort wakker.
- Zoals voordien telt alleen een knop die tijdens het wachten wordt ingedrukt.
- Tijdens het wachten rijdt de poort niet terug als de veiligheidslijst opnieuw
  geraakt wordt, zoals voordien.
- Tijdens het wachten blijft het slot open en de gangverlichting aan, ook als
  hun tijd om is, zoals voordien. De poort staat dan half open en rijdt meestal
  verder zodra alles vrij is.

## 10. Toestanden met enter, run en exit (deel 4: openen en sluiten)

- `Opening` en `Closing` blijven zoals ze zijn. Ze hadden geen wachtlussen.
- De motor start in `run`, niet in `enter`. Eerst kijkt de toestand naar de
  veiligheden, de eindeloopschakelaars, een stopknop en de voetgangerspositie.
  Pas als niets de beweging tegenhoudt, start de motor. In `enter` zou de motor
  eerst starten (licht aan, ontgrendelen) en meteen weer stoppen.
- `startMotor` doet niets meer zodra de motor draait, dus hij start toch maar
  één keer.
- Hiermee is stap "toestanden reageren op events" klaar.

## 11. Motor starten zonder te wachten

- Vroeger wachtte de poort bij het starten: eerst de voorwaarschuwing van het
  zwaailicht (bv. 7 s), dan de ontgrendelbeweging. Tijdens dat wachten zag ze
  geen knoppen en geen veiligheden.
- Nu doet `startMotor` één stap, start een timer en gaat terug. Als de timer
  afloopt, gaat hij verder met de volgende stap. De stappen, de volgorde en de
  tijden blijven hetzelfde.
- Een stop (bv. OSC) of een veiligheid tijdens de voorwaarschuwing stopt de
  start nu **voordat** de motor draait. Daarna lopen de tijden voor slot,
  gangverlichting en autoclose zoals na een gewone stop.
- Slot en gangverlichting blijven zoals ze zijn tijdens het starten.

**Gedrag dat verandert:**
- Vroeger startte de motor toch even en stopte dan meteen. Nu start hij niet.
- Teach stopt de ontgrendelbeweging meteen als de poort al aan de eindeloop
  staat (te zien op de testbank).

## 12. Motion-tick in de rijdende toestanden

- `Opening` en `Closing` roepen nu zelf `motion.tick()` op (snelheidszones,
  helling, trace), op het einde van hun `run`. Vroeger deed de hoofdlus dat voor
  elke toestand.
- Alleen in die twee toestanden rijdt `Motion`. De volgorde blijft dezelfde:
  eerst de toestand, dan de tick. Geen gedragswijziging.

## 13. Vergelijking met `main`: fouten opgelost

De firmware is vergeleken met de laatste versie op `main`. Waar ze slechter
werkte, wordt het hier opgelost.

**A. Stilstand na een stop te vroeg gezien**
- Na een stop kijkt de poort of de motor stilstaat door encoderpulsen te tellen.
- Fout: ze telde ook bij andere events (knop, Modbus). Dan was het tijdvenster
  soms maar 1 ms, met 0 pulsen, dus "stilstand" terwijl de motor nog uitliep.
  Bij de eerste controle na de stop was het venster bijna altijd te kort.
- Nu: ze telt alleen als de 10 ms-timer afloopt, zoals `main` (eerste keer
  10 ms na de stop, daarna elke 10 ms).

**B. Slot sloot niet meteen na volledig dicht**
- Fout: de poort keek naar het slot bovenaan de lus, toen de motor nog
  uitliep. Na de stilstand kwam er geen event meer, dus het slot sloot pas bij
  het volgende event (lichttimer, slottimer, knop). Wie snel opnieuw opende,
  kreeg geen voorwaarschuwing en geen ontgrendelbeweging.
- Nu: zodra de motor stilstaat, kijkt de poort meteen naar het slot (en dan
  naar het licht), zoals `main`.

**C. Koppelalarm bleef hangen in een veiligheidstoestand**
- Na een koppelalarm probeert de poort het alarm te resetten, tot het maximum
  aantal pogingen. Daarna gaat ze naar stop.
- Fout: na één poging sliep de poort. Bleef het alarm aan zonder dat de pin
  veranderde, dan kwam er geen event en geen nieuwe poging. De poort bleef in
  de veiligheidstoestand staan (motor stil).
- Nu: na elke poging draait de toestand meteen opnieuw, zoals `main`, tot het
  alarm weg is of het maximum bereikt is.

**D. Een druk kon verloren gaan (zelden)**
- Voor het slapen kijkt de poort welke drukken (Open, Close, OSC, Pedestrian)
  nog wachten. Die maken haar niet opnieuw wakker.
- Fout: een druk die net binnenkwam ná de toestand, maar vóór die controle,
  telde ook als "wacht al". Hij maakte de poort niet wakker. In stilstand bleef
  hij liggen tot het volgende event.
- Nu: alleen drukken die de toestand al gezien heeft, tellen als wachtend. Een
  druk die tijdens de doorgang binnenkomt, maakt de poort altijd wakker.

**E. Knoppen: bewust 40 ms (niet veranderd)**
- OSC, Close, Open en Pedestrian worden pas na 40 ms stabiel gelezen. `main`
  las de pin elke 10 ms, dus een druk komt nu tot 30 ms later. Dat merkt
  niemand: de poort rijdt in 30 ms hooguit 1 à 1,5 cm verder bij een stop.
- Een puls korter dan 40 ms telt niet. Afstandsbedieningen, parlofoons en
  toegangscontroles geven pulsen van 100 ms tot 1 s; die werken.
- 40 ms houdt storingen en contactdender op lange kabels tegen. Een valse
  OSC-druk is erger dan 30 ms vertraging.
- Veiligheden en eindeloopschakelaars blijven op 5 ms. Modbus-coils gaan niet
  via deze vertraging.

**F. Slot weer dicht na een afgebroken start**
- Bij een start gaat het slot eerst open, dan volgt de voorwaarschuwing en (bij
  openen met een elektromagneetslot) de ontgrendelbeweging.
- Fout: een stop tijdens de voorwaarschuwing liet het slot open, zonder dat de
  ontgrendelbeweging gedaan was. De volgende start zag "niet op slot" en sloeg
  de ontgrendelbeweging over.
- Nu: wordt de start afgebroken, dan gaat het slot meteen weer dicht en het
  zwaailicht uit. De volgende start ontgrendelt opnieuw, met de
  ontgrendelbeweging.
- Op `main` kon een start niet afgebroken worden (de poort wachtte blind); de
  ontgrendelbeweging werd dus altijd gedaan.

**G. Open of Close tijdens het rijden in de andere richting: stoppen en omkeren**
- `main`: Close tijdens het openen stopte de poort. Na de stilstand las ze de
  knop opnieuw; die was meestal nog ingedrukt, dus de poort sloot. Zo ook Open
  tijdens het sluiten. Een heel korte druk stopte alleen.
- Fout (sinds de events): de druk werd gewist bij de stop. De poort stopte
  alleen; voor omkeren was een tweede druk nodig.
- Nu: de druk blijft bewaard. Na de stilstand keert de poort om, hoe kort de
  druk ook was. Ook Modbus Open/Close doet dit (op `main` reed de poort eerst
  volledig open en sloot dan).
- Open wint: Close en dan nog Open tijdens het uitlopen geeft openen.
- OSC blijft zoals op `main`: één druk is één stap (stoppen, pas bij de
  volgende druk de andere kant op).

**H. Modbus tijdens teach en opstarten**
- `main`: Modbus-commando's tijdens teach of het zoeken van de positie werden
  bewaard en daarna uitgevoerd.
- Nu: bewegingen (coils 1-4) tijdens teach tellen niet. Een Open van een minuut
  geleden die na teach plots uitgevoerd wordt, is gevaarlijk. Bewust zo.
- Coil 9 (autoclose aan/uit) is een instelling, geen beweging. Die blijft nu
  bewaard en telt na teach. Twee keer coil 9 tijdens teach telt als één keer.

**I. Fotocel in de voetgangerszone: terug naar de voetgangerspositie**
- `main`: de poort sluit vanuit de voetgangerspositie en de fotocel wordt
  onderbroken in de voetgangerszone. De poort onthoudt dan zelf een
  Pedestrian. Na het wachten op de veiligheden gaat de poort terug naar de
  voetgangerspositie.
- Fout: het wachten wiste alle drukken, ook die Pedestrian. De poort sloot
  dan helemaal (alleen met "wachten op veiligheden" aan).
- Nu: Pedestrian blijft bewaard bij de start van het wachten, zoals op `main`.
  Open, Close en OSC van vóór het wachten tellen nog altijd niet.

## Te testen op de poort

- Open, Close, OSC en Pedestrian, tijdens het bewegen en in stilstand.
- Sluiten vanuit de voetgangerspositie, fotocel in de voetgangerszone (met
  "wachten op veiligheden" aan): na vrijgave terug naar de voetgangerspositie.
- Open ingehouden: autoclose start niet, Close en Pedestrian doen niets.
- Autoclose na de ingestelde tijd, ook na het vrijkomen van de fotocel.
- Slot na de inactiviteitstijd, met de voorwaarschuwing van het zwaailicht bij
  de volgende beweging.
- Een stopknop of de fotocel tijdens de voorwaarschuwing: de motor start niet,
  het slot sluit meteen weer en het zwaailicht gaat uit. Daarna openen: weer
  ontgrendelen, met de ontgrendelbeweging.
- Openen met een elektromagneetslot: de korte ontgrendelbeweging naar dicht.
- Gangverlichting gaat uit na de ingestelde tijd.
- Veiligheidslijst: pas vrij na de ingestelde wachttijd.
- Fotocel, veiligheidslijst en koppelalarm tijdens openen en sluiten, met elke
  instelling (wachten of omkeren, hervatten of stoppen).
- Modbus coils 1-4 en 9.
- Register 21 (richting) klopt.
- Volledig openen en sluiten: vertragen bij het einde, zacht duwen in de
  koppelzone bij dicht, positie klopt na elke beweging.
- Pedestrian: stopt op de voetgangerspositie, ook als Pedestrian tijdens het
  rijden wordt ingedrukt.
- Teach en het zoeken van de positie na opstarten.
- De trace-pagina toont de beweging.
- Stop tijdens het rijden (OSC): slot, licht en een volgende knop wachten tot
  de motor echt stilstaat.
- Volledig dicht: het slot sluit meteen. Meteen weer openen geeft de
  voorwaarschuwing en (bij een elektromagneetslot) de ontgrendelbeweging.
- Koppelalarm dat aan blijft: de poort probeert tot het maximum en stopt dan.
- Knoppen en afstandsbediening: elke druk telt (pulsen van minstens 40 ms).
- Close tijdens het openen: stoppen, uitlopen, dan sluiten. Open tijdens het
  sluiten: stoppen, dan openen. OSC tijdens het rijden: alleen stoppen.

## Open punten

- **Koppelzone bij dicht**: de 1,5 s volle kracht bij het starten in de zone
  komt alleen als de vorige beweging geen sluiting was. Sluiten → stop → sluiten
  krijgt die extra kracht dus niet. Mogelijk blijft de poort dan staan of geeft
  ze een koppelalarm. Na te kijken op de poort.
- **Pulsen tijdens uitlopen** worden niet geteld (zie punt 6).

## Volgende stappen

1. **Testen op een echte poort** (zie "Te testen op de poort").
2. Bewust **niet** gedaan:
   - Teach en het zoeken van de positie blijven wachtlussen. Ze lopen alleen bij
     het opstarten, als er nog niets anders te doen is. Als toestand zou de
     hoofdlus er uitzonderingen voor nodig hebben.
   - `SafetyActions` (terugrijden, koppelalarm resetten) blijft wachten: kort, en
     te riskant om zonder poort te testen.
