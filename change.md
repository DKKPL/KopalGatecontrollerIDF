# Wijzigingen

Status (2026-12-01): alles bouwt, board B start op en haalt de Modbus-test (47/47).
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

## 5. Timers in plaats van de klok vergelijken

- Elke wachttijd is nu een timer die zelf afloopt en de poort wakker maakt:
  slot, gangverlichting, autoclose, wachttijd veiligheidslijst, maximale looptijd
  en de duurtest.
- Vroeger werd de poort in stilstand elke 100 ms wakker om de klok te
  vergelijken. Nu slaapt ze tot er iets gebeurt.
- De wachttijden zelf blijven hetzelfde; ze lopen nu juist af in plaats van tot
  100 ms te laat.

## Te testen op de poort

- Open, Close, OSC en Pedestrian, tijdens het bewegen en in stilstand.
- Open ingehouden: autoclose start niet, Close en Pedestrian doen niets.
- Autoclose na de ingestelde tijd, ook na het vrijkomen van de fotocel.
- Slot na de inactiviteitstijd, met de voorwaarschuwing van het zwaailicht bij
  de volgende beweging.
- Gangverlichting gaat uit na de ingestelde tijd.
- Veiligheidslijst: pas vrij na de ingestelde wachttijd.
- Modbus coils 1-4 en 9.
- Register 21 (richting) klopt.

## Volgende stappen

1. **Bewegingstaak**: snelheid, helling en positie in een eigen taak. De poort
   hoeft dan ook tijdens het rijden niet elke 10 ms wakker te worden.
2. **Toestanden reageren op events**: één plek waar de poort wacht, elke
   toestand beslist wat hij doet met wat er gebeurd is. Geen wachtlussen meer in
   de toestanden.
