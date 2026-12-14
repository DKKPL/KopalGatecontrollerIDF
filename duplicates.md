# Dubbele code opruimen

Alles bouwt. Geflasht op het board en de Modbus-test gedraaid: 46 van 47 ok.
Enkel de versiecheck faalt (de test wil 0.9 of hoger, de nieuwe versie is 0.2).
Het bewegen van de poort is nog niet getest (de test zonder `--coils`).
Het gedrag van de poort blijft hetzelfde, behalve waar **Gedrag** staat.

## Pedestrian

- **Pedestrian press in één functie**: stond 4 keer in de code, nu
  `moveToPedestrianPosition()`.
- **Stop op de pedestrian position in één functie**: stond 3 keer, nu
  `stopAtPedestrianPosition()`.
- **`isInPedestrianArea()` weg**: deed hetzelfde als
  `checkPedestrianDirection() == 0`.

## Safety

- **Safety edge states samengevoegd**: twee states met dezelfde code, nu
  `runSafetyEdgeStop(opening)`. De 8 states blijven.
- **Photocell / torque alarm states samengevoegd**: idem, nu
  `runSafetyStop(opening)`.
- **Safety wait starten apart**: het starten van de safety wait is een eigen
  functie, `startSafetyWait()`.
- **Fix safety edge**: twee knoppen tijdens de safety wait (bv. Open en Close)
  lieten de poort vertrekken en meteen weer stoppen. Nu wint Open, zoals na
  een gewone stop.
- **Photocell en torque alarm live lezen**: ze lezen meteen het level van de
  Io task; de poll-functies zijn weg. Alleen de safety edge wordt nog gepolld
  (die heeft de release time). **Gedrag:** een controle ziet het nieuwste
  level
- **Safeties niet dubbel lezen**: tijdens de safety wait werd de safety edge
  twee keer per doorgang gelezen. Nu één keer.

## Stopping

- **Move step en stop step per richting**: `getMoveStep(opening)` en
  `getStopStep(opening)`.
- **Enter en exit gegroepeerd**: 16 kleine functies zijn weg; alles staat in
  `enterState()` en `exitState()`.
- **Doorduwen tot de limit switch**: stond in beide stop states, nu
  `pushToLimit(opening)`.
- **Wachten op stilstand**: stond in beide stop states, nu
  `untilStandstillAction()`.
- **Actie bij stilstand**: stond in beide stop states, nu
  `standstillAction()`.
- **Knoppen na een stop**: stonden in beide stop states, nu
  `handleStopPresses(opening)`.
- **Auto-close voorwaarde in één functie**: stond twee keer, nu
  `autoCloseDue()`.
- **Limit switches één keer lezen**: de stop states lazen LSO en LSC een
  tweede keer. Dat is weg.
- **Nutteloze `goTo()` weg**: twee oproepen naar de state waar de poort al
  stond.

## Opening and closing

- **Opening en closing samengevoegd**: `runClosing()` en `runOpening()` zijn
  nu `runMoving(opening)`. De verschillen staan als `if`.
- **Eén tijdmeting in de status log**: `nowMs()` één keer in plaats van twee.

## Lock and light

- **Lock en light na een stop**: één functie, `updateLockAndLight()`.
- **Light aan en lock los**: hetzelfde bij een start, `lightOnAndUnlock()`.
- **Lock enkel zetten als hij nog niet actief is**: de lock wordt niet meer
  bij elke wake opnieuw geschreven. Bij het opstarten wordt de lock nu meteen
  gezet. **Gedrag:** een magnet lock sluit meteen bij het opstarten in plaats
  van na 20 s. Bij een solenoid verandert niets.
- **Lock en light enkel bij stilstand**: lock, light en de wacht bij
  auto-close (photocell geblokkeerd) staan nu in `standstillAction()`, niet
  meer in de main loop.

## Status

- **Status enkel als de state vaststaat**: `publishStatus()` loopt één keer,
  vlak voor het slapen. **Gedrag:** Modbus en web zien geen state meer die
  maar één doorgang duurt.

# Vereenvoudigingen in de rest van de firmware

- **Factory defaults als tabel**: vier functies met dezelfde 22 settings zijn
  nu één tabel: één regel per setting, één kolom per model. Op de pc
  vergeleken: alles gelijk.
- **Modbus samengevoegd**: FC01/FC02 en FC03/FC04 delen elk één functie. Op
  de pc vergeleken met 10.815 verzoeken: alles gelijk.
- **Captive portal lijst weg**: de lijst met testadressen deed niets; elk
  onbekend adres gaat al naar de portal page.
- **Inputs in één tabel**: elke input staat nu op één regel in `hal_io.cpp`.
  Op de pc vergeleken: elke pin gelijk. Drie inputs worden bij het opstarten
  iets vroeger geopend. Best testen op het board, want dit raakt de pinnen.
