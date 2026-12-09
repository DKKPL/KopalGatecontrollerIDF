# Dubbele code opruimen (`gate_controller.cpp`)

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
- **s1** (2026-12-08): de twee foto-/koppelalarm-toestanden
  (SafetyCloseAfterClosing en SafetyOpenAfterOpening) hadden bijna dezelfde
  code. Nu is het één functie: `runSafetyStop(opening)`. Enkel de instelling
  (WaitScDc bij sluiten, WaitSoDo bij openen) en de richting verschillen; enkel
  bij sluiten blijft de voetgangersmodus behouden voor het heropenen (zoals
  voordien). De 8 toestanden en hun namen blijven. Kortere logteksten ("Retry
  max reached", "Safety: reverse", "Safety clear"). Bouwt. Nog **niet**
  getest op het board (niet aangesloten).
- **w1** (2026-12-08): `allSafetiesOkAgain()` deed twee dingen: de eerste
  keer start het de wachttijd (vlag `waitingForSafeties` zetten, oudere
  knopdrukken wissen), daarna kijkt het de veiligheden na. Het starten is nu
  een eigen functie: `startSafetyWait()`. Geen gedragsverandering. Bouwt. Nog
  **niet** getest op het board (niet aangesloten).
- **e1** (2026-12-08): 16 losse enter-/exit-functies (4 leeg, de rest
  één tot drie regels die per paar hetzelfde deden) zijn weg. Het werk staat nu
  gegroepeerd in `enterState()` en `exitState()`: stoptoestanden (motor stop,
  retry-teller op 0, uitlooptimer), veiligheidstoestanden (motor stop,
  veiligheidslijst met force stop) en bij het verlaten de timer of de
  wachtvlag. Dezelfde regels lopen bij dezelfde toestandswissel; geen
  gedragsverandering. Bouwt. Nog **niet** getest op het board (niet
  aangesloten).
- **n1** (2026-12-08): beide stoptoestanden hadden hetzelfde blok "helemaal
  open/dicht": op de eindeloop gaat de motor uit, ervoor duwt hij door met
  extra kracht; in beide gevallen wordt het koppelalarm gereset. Nu is het één
  functie: `pushToLimit(opening)`. Dezelfde oproepen in dezelfde volgorde; geen
  gedragsverandering. Bouwt. Nog **niet** getest op het board (niet
  aangesloten).
- **n2** (2026-12-08): het wachten tot de motor stilstaat na een stop (elke
  10 ms de encoder lezen) stond in beide stoptoestanden. Nu is het één functie:
  `untilStandstillAction()`. Geen gedragsverandering. Bouwt. Nog **niet**
  getest op het board (niet aangesloten).
- **n3** (2026-12-08): zodra de motor stilstaat deden beide stoptoestanden
  hetzelfde: slot en licht, de stopteller één keer opslaan en LSO opnieuw
  lezen. Nu is het één functie: `standstillAction()`. Geen
  gedragsverandering. Bouwt. Nog **niet** getest op het board (niet
  aangesloten).
- **n4** (2026-12-08): de lange auto-close-voorwaarde stond twee keer in de
  code (in een andere volgorde). Nu is het één functie: `autoCloseDue()`. Wat
  er gebeurt als Pedestrian ingedrukt blijft, blijft per toestand verschillend
  (bij open: enkel dicht tot de voetgangerspositie). De volgorde van de
  controles verandert, maar het zijn allemaal gewone leesoproepen, dus het
  resultaat is hetzelfde. Bouwt. Nog **niet** getest op het board (niet
  aangesloten).
- **n5** (2026-12-08): de knoppen na een stop (Open, Close, OSC, Pedestrian)
  stonden bijna gelijk in beide stoptoestanden. Nu is het één functie:
  `handleStopPresses(opening)`. De twee echte verschillen zijn nu zichtbare
  `if`'s: Close na sluiten beweegt enkel als de poort niet helemaal dicht is,
  en OSC gaat de andere kant op (na sluiten open, na openen dicht). Geen
  gedragsverandering. Bouwt. Nog **niet** getest op het board (niet
  aangesloten).
- **l1** (2026-12-08): de eindeloopschakelaars (LSO en LSC) worden bovenaan
  elke doorloop gelezen. De stoptoestanden lazen ze daarna nog eens
  (`standstillAction()` LSO, `handleStopPresses()` LSC bij dicht), met
  hetzelfde resultaat. Die twee extra leesoproepen zijn weg. Verandert een
  eindeloop tijdens de doorloop, dan wekt dat de poort opnieuw en leest de
  volgende doorloop het. Bouwt. Nog **niet** getest op het board (niet
  aangesloten).
- **Fix veiligheidslijst** (2026-12-08): werden tijdens het wachten na de
  veiligheidslijst twee knoppen ingedrukt (bv. Open en Close, of Open en OSC),
  dan vertrok de poort en stopte ze meteen weer, omdat de andere druk bleef
  staan. Nu wist Open ook OSC en Close, en Close ook OSC, zoals al na een
  gewone stop. **Gedragsverandering** (enkel in dit geval). Bouwt. Nog
  **niet** getest op het board (niet aangesloten).
- **m1** (2026-12-08): `runClosing()` en `runOpening()` deden dezelfde
  stappen (veiligheid, stop/eindeloop, de andere eindeloop verlaten,
  voetgangerspositie, motor starten, Pedestrian-druk, tick). Nu is het één
  functie: `runMoving(opening)`. De echte verschillen zijn zichtbare `if`'s:
  enkel stops tijdens sluiten tellen mee, enkel bij sluiten onthoudt de
  fotocel in de voetgangerszone de voetgangerspositie, en bij een
  Pedestrian-druk met de voetgangerspositie achter de poort rijdt sluiten
  terug naar die positie, openen stopt enkel (zoals voordien). Kortere
  logteksten ("Safety triggered", "Stop/limit triggered", "Pedestrian: ...").
  Geen gedragsverandering. Bouwt. Nog **niet** getest op het board (niet
  aangesloten).
- **Fix voetgangersmodus** (2026-12-08): stopte de poort tijdens het sluiten
  naar de voetgangerspositie (bv. OSC tijdens de voorwaarschuwing, nog op
  LSO), dan bleef de voetgangersmodus aan. Auto-close reed daarna eerst naar
  de voetgangerspositie en pas na een tweede wachttijd helemaal dicht, terwijl
  een Close-druk meteen helemaal dicht ging. Nu wist elke stop tijdens het
  bewegen de voetgangersmodus (bij openen deed het dat al). Auto-close sluit
  dan in één keer, en de status toont geen voetgangersmodus meer bij een
  stilstaande poort. **Gedragsverandering** (enkel in dit geval). Bouwt. Nog
  **niet** getest op het board (niet aangesloten).
- **o1** (2026-12-08): `engageLockAfterMotorStop()` en
  `passageLightOffAfterMotorStop()` werden altijd samen opgeroepen (bovenaan de
  lus en in `standstillAction()`), elk met dezelfde `holdLockAndLight()`-check.
  Nu één `updateLockAndLight()`: één check, dan slot en licht. Gedrag 1:1.
  Bouwt. Nog **niet** getest op het board (niet aangesloten).
- **Licht aan en ontgrendelen** (2026-12-08): het tegenstuk van o1. Licht
  aan en het slot los (met de zwaailamp) staan nu samen in
  `lightOnAndUnlock()`, opgeroepen vanuit `startMotor()`. Geeft `true` als het
  slot net los ging; dan start `startMotor()` de voorwaarschuwing zoals
  vroeger. Het ontgrendelen staat nu vóór de `startTimer`-check, maar die
  timer loopt alleen tijdens de voorwaarschuwing of de ontgrendelbeweging, en
  dan ontgrendelt de helper niet. Gedrag 1:1. Bouwt. Nog **niet** getest op het
  board (niet aangesloten).
- **o2** (2026-12-09): de fotocel en het koppelalarm worden nu rechtstreeks
  gelezen (`isPhotocellTriggered()` / `isTorqueLimitTriggered()` lezen het
  niveau dat de Io-taak bijhoudt). `pollPhotocell()`, `pollTorqueLimit()` en
  hun twee velden zijn weg; overal blijft alleen `pollSafetyEdge()` (die heeft
  echte logica: de vrijgavetijd van de veiligheidslijst). Kleine
  gedragsverandering: een controle ziet nu het nieuwste niveau in plaats van
  dat van het begin van de doorgang (hoogstens één doorgang vroeger). Bouwt.
  Nog **niet** getest op het board (niet aangesloten).
- **o3** (2026-12-09): tijdens het wachten op de veiligheden riep
  `allSafetiesOkAgain()` `pollSafetyInputs()` op, die de veiligheidslijst een
  tweede keer las in dezelfde doorgang. De lijst wordt bovenaan elke doorgang
  gelezen, fotocel en koppel zijn sinds o2 live. Nu wordt alleen nog een
  koppelalarm gereset (met terugrijden). Gedrag 1:1. Bouwt. Nog **niet**
  getest op het board (niet aangesloten).
- **o5** (2026-12-09): de statuslog (elke 2 s) riep `nowMs()` twee keer op:
  één keer om te vergelijken, één keer om te onthouden. Nu één keer gelezen in
  `now`. Gedrag 1:1. Bouwt. Nog **niet** getest op het board (niet
  aangesloten).
- **o6** (2026-12-09): `publishStatus()` (mutex en ~20 velden kopiëren) liep
  na elke doorgang, ook als de state net veranderde en de lus de nieuwe state
  meteen opnieuw draait. Nu pas vlak voor het slapen, als de state vaststaat.
  Kleine **gedragsverandering** (enkel de status): Modbus en de webpagina zien
  geen state meer die maar één doorgang duurt (bv. een NormalStop die meteen
  naar Closing gaat). De poort zelf doet hetzelfde. Bouwt. Nog **niet**
  getest op het board (niet aangesloten).
- **Statuslog enkel tijdens bewegen** (2026-12-09): de debuglog (elke 2 s:
  positie, koppel, toerental, POS_O) staat nu in het blok dat alleen loopt
  als de motor draait, naast `updatePositionAndRpm()`. Bij stilstand
  veranderen die waarden niet en drukte hij op willekeurige momenten (enkel
  bij een event). Enkel de debuglog verandert (`ESP_LOGD`, normaal uit); de
  poort doet hetzelfde. Bouwt. Nog **niet** getest op het board (niet
  aangesloten).
- **Encoder lezen in `runMoving()`** (2026-12-09): de motor start in de
  normale werking alleen in Opening/Closing, dus het encoder lezen, de
  max-looptijdcontrole en de voortgangslog (elke 2 s) staan nu bovenaan
  `runMoving()` in plaats van bovenaan de hoofdlus. Zo doet de lus enkel nog
  ingangen en uitgangen. De dubbele `stopAtPedestrianPosition()` (ook in
  `updatePositionAndRpm()`) valt weg; die functie gebruikt alleen teach nog.
  Nieuw veld `lastProgressLogMs`. Kleine **gedragsverandering** in de
  volgorde: (1) de encoder wordt nu na de eindeloopschakelaars gelezen, dus
  bij het bereiken van LSO is de positie één doorgang `posO` + enkele pulsen,
  de volgende doorgang zet ze terug; (2) de voetgangersstop komt nu na de
  veiligheids- en eindcontroles, dus een veiligheid die in dezelfde 10 ms
  afgaat wint. Bouwt. Nog **niet** getest op het board (niet aangesloten).
- **o7 – `getMoving()` één keer in de idle-wacht** (2026-12-09): het blok
  dat lock/licht laat wachten bij auto-close leest `motion.getMoving()` nu
  één keer in `moving`. 1:1. Bouwt. Nog **niet** getest op het board (niet
  aangesloten).
- **o8 – Vergrendelen enkel als nog niet vergrendeld** (2026-12-09):
  `updateLockAndLight()` roept `engageLock()` alleen nog op als
  `!outputs.isLocked()`. Voordien schreef elke wake bij stilstand (knop,
  fotocel, auto-close timer) de Lock- en Flash-pinnen opnieuw met dezelfde
  waarde. Daarvoor moest de pin ook bij het opstarten kloppen: alle pinnen
  starten laag, maar `locked` start op `true`. Bij een magneetslot (vergrendeld
  = hoog) zou het slot dan open blijven. Daarom zet `start()` nu meteen
  `engageLock()`. Kleine **gedragsverandering**: een magneetslot vergrendelt
  meteen bij het opstarten in plaats van na de IdleLockTimeout (standaard
  20 s). Bij een solenoïde verandert niets (laag = vergrendeld). Bouwt. Nog
  **niet** getest op het board (niet aangesloten).

# Vereenvoudigingen in de rest van de firmware

Stap per stap, gekozen uit de volledige analyse van 2026-12-09.
Het gedrag van de poort verandert niet.

- **Fabrieksinstellingen als tabel** (2026-12-09): de vier functies met de
  standaardwaarden per poortmodel (Terminus, Pretorian, Aluette, TaurusT2EVA)
  zetten elk dezelfde 22 instellingen. Nu is het één tabel in
  `factory_defaults.cpp`: één regel per instelling, één kolom per model. Zo zie
  je ook meteen waar de modellen verschillen. Dezelfde waarden en dezelfde
  logtekst; op de pc vergeleken met de oude code, voor elk model: alles gelijk.
  Bouwt. Nog **niet** getest op het board.
- **Modbus samengevoegd** (2026-12-09): FC01 en FC02 delen nu één functie,
  net als FC03 en FC04. De registers die FC03 en FC04 hetzelfde lezen
  (identificatie 101-111 en de instellingen 120-126) staan op één plek; alleen
  register 100 en 200 lezen verschillend. De firmwareversie staat nu als twee
  getallen in de code in plaats van als tekst die bij elk verzoek ontleed
  werd. De vijf logregels voor de coils zijn er één. Op de pc vergeleken met
  de oude code: 10.815 verzoeken (alle leesfuncties, schrijven, coils,
  CLI-commando's, foute verzoeken), elk antwoord, commando en logregel gelijk.
  Bouwt. Nog **niet** getest op het board.
- **Captive-portal lijst weg** (2026-12-09): de webserver had een lijst met
  test-adressen van telefoons en computers (Android, Apple, Windows, Firefox).
  Die lijst veranderde niets: elk adres buiten `/`, `/advanced` en `/trace`
  wordt toch al doorgestuurd naar de portaalpagina, en alle adressen uit de
  lijst vallen daaronder. De lijst staat nu als uitleg in een commentaar.
  Gedrag 1:1. Bouwt. Nog **niet** getest op het board.
- **Inputs in één tabel** (2026-12-09): elke input stond op drie plaatsen in
  `hal_io.cpp` (welke pin, of de pull-up aan staat, en hoe ze reageert). Nu is
  het één regel per input in de tabel. De lijst `Input` is weg: de twee pinnen
  die andere delen rechtstreeks lezen hebben elk een eigen functie
  (`getFeedbackDirectionHigh()` en `getWifiSwitchHigh()`). Op de pc vergeleken met de oude code: elke pin krijgt
  dezelfde instelling, pull-up, interrupt, wachttijd, toestand en event.
  Alleen de volgorde bij het opstarten verschuift een beetje (drie inputs
  worden vóór de outputs geopend in plaats van erna). Gedrag 1:1. Bouwt. Nog
  **niet** getest op het board; dit raakt de pinnen, dus best wel testen.
- **Slot en licht enkel bij stilstand** (2026-12-09): de idle-wacht (bij
  auto-close en SF_C geblokkeerd wachten de slot- en lichttimers) en de
  oproep `updateLockAndLight()` staan niet meer bovenaan de hoofdlus maar in
  `standstillAction()`, die beide normale stops (`ClosingNormalStop`,
  `OpeningNormalStop`) na het uitlopen van de motor doen. In alle andere
  stappen deden ze niets (motor draait, veiligheidswacht of voorwaarschuwing).
  De controles `!waitingForSafeties` en `getMoving()` vallen weg (o7 dus ook);
  `exitState()` zet `idleHeld` terug op `false` bij het verlaten van een
  normale stop. Een Timer-event wekt de poort nog altijd, dus slot en licht
  gaan op hetzelfde moment. Heel kleine **gedragsverandering**: de idle-wacht
  begint pas als de motor stilstaat; wordt de fotocel tijdens het uitlopen
  (meestal < 1 s) onderbroken en weer vrij, dan tellen de timers verder vanaf
  de stop in plaats van opnieuw vanaf het vrijkomen. Niet zichtbaar. Bouwt.
  Nog **niet** getest op het board (niet aangesloten).
