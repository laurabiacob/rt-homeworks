# Tema 04 – Tracker personal de autobuz pe ESP32-C3

**Student:** Laura Iacob (`laura-iacob`)

Utilizatorul alege în aplicația Java linia, sensul și stația lui, plus cât îi ia
să meargă pe jos până la stație. Placa ESP32-C3 îi arată pe LED cât de aproape
este autobuzul și, mai ales, **când trebuie să plece de acasă**. Când urcă în
autobuz, apasă butonul **BOOT**, iar aplicația primește confirmarea.

## Arhitectura

```mermaid
flowchart LR
    REST["API REST CTP Cluj live<br/>/api/lines, /api/line"]
    EX(("RabbitMQ :11156<br/>exchange fanout<br/>cluj.vehicles"))
    Q[["coada proprie<br/>queue-1711-laura-iacob"]]

    subgraph JAVA["Aplicația Java (aplicatie-java)"]
        UI["TrackerApp<br/>alegerea liniei, sensului, stației"]
        VT["VehicleTracker<br/>ultima poziție a fiecărui autobuz,<br/>autobuzul cel mai apropiat"]
        T["fir periodic, 5 s"]
    end

    MQ(("Broker MQTT<br/>:11188"))

    subgraph ESP["ESP32-C3 (esp32_tracker)"]
        CMD["task aperiodic<br/>comenzi"]
        ST[("starea<br/>+ mutex")]
        LED["task periodic<br/>LED, 50 ms"]
        BTN["task sporadic<br/>buton, min 1 s"]
        ISR["ISR BOOT"]
    end

    REST -- "linii, stații (o dată, la pornire)" --> UI
    EX --> Q -- "JSON, un mesaj per poziție" --> VT
    UI --> VT --> T
    T -- "commands: BUS / NO_BUS" --> MQ --> CMD --> ST --> LED
    ISR -- "coadă" --> BTN -- "event: BOARDED" --> MQ -- "BOARDED" --> UI
    UI -- "commands: CONFIRMED" --> MQ
```

### Cine calculează ce

- **Aplicația Java** are datele grele: traseul și stațiile liniei (din API-ul REST,
  citite o singură dată) și pozițiile tuturor vehiculelor (din RabbitMQ). Ea
  calculează autobuzul cel mai apropiat care **nu a trecut** de stația aleasă:
  câte stații mai are, câți metri și în cât timp ajunge.
- **Placa** primește doar câteva numere și decide singură ce înseamnă ele pentru
  utilizator: dacă e timpul să plece (timpul până ajunge autobuzul ≤ timpul de
  mers pe jos), dacă autobuzul e în stație, dacă datele mai sunt de încredere.
  Așa placa observă și când aplicația a căzut (nu mai primește nimic), lucru pe
  care aplicația nu l-ar putea semnala.

### Calculul din aplicație

1. Pozițiile vin din exchange-ul fanout `cluj.vehicles`, printr-o **coadă proprie**
   legată de el (nu din coada comună `ctp.cluj.vehicles`, unde mesajele s-ar
   împărți între colegi). Se păstrează doar vehiculele cu `route_id`-ul liniei
   alese și, dacă au `trip_id`, doar cele de pe sensul ales.
2. Pentru fiecare vehicul se ține **doar ultima poziție** (un `ConcurrentHashMap`
   cu cheia `id`); un mesaj mai vechi sosit după unul nou nu o suprascrie.
   Vehiculele fără mesaje de 3 minute sunt șterse: sursa nu anunță retragerea lor.
3. Poziția pe traseu = stația cea mai apropiată de vehicul (stațiile sunt în
   ordinea parcurgerii). Un vehicul la peste 300 m de orice stație a sensului nu
   e pe traseu (de exemplu `trip_id` lipsă, dar e pe celălalt sens).
4. Dacă stația vehiculului e înaintea stației alese: `statii` = diferența de
   indici, distanța = până la stația lui + de la stație la stație până la a noastră,
   ETA = distanța / 5 m/s (aprox. 18 km/h cu tot cu opririle; sursa nu are orare).
5. Se alege vehiculul cu distanța cea mai mică.

**Fire de execuție în Java:** callback-ul RabbitMQ doar actualizează harta, iar
calculul și publicarea le face un fir periodic (`scheduleAtFixedRate`, 5 s; datele
se reîmprospătează la ~20 s, deci mai des n-ar aduce nimic). Mesajele MQTT primite
de la placă și Enter-ul de la tastatură ajung într-o `BlockingQueue` golită de
firul `main`, ca în tema 01.

## Mesajele MQTT

Topic-urile sunt `ssatr/laura-iacob/devices/<deviceId>/<kind>`, ca în temele 02 și
03, ca `connection.cpp` să poată fi refolosit neschimbat. Exemplu de `deviceId`:
`esp32-c8b1c8`. QoS 1.

| Topic (`kind`) | Direcție | Payload | Când |
|---|---|---|---|
| `commands` | aplicație → placă | `BUS <statii> <eta_s> <mers_s> <varsta_s>`, ex. `BUS 3 420 300 12` | la 5 s, dacă vine un autobuz |
| `commands` | aplicație → placă | `NO_BUS` | la 5 s, dacă niciun autobuz nu vine spre stație |
| `commands` | aplicație → placă | `CONFIRMED` | după ce a primit `BOARDED` |
| `event` | placă → aplicație | `deviceId;timestamp;BOARDED`, ex. `esp32-c8b1c8;1764600000000;BOARDED` | la apăsarea acceptată a butonului BOOT |

- `statii`: câte stații mai are autobuzul până la stația aleasă (0 = e în stație);
  `eta_s`: în câte secunde ajunge (estimare); `mers_s`: timpul de mers pe jos al
  utilizatorului; `varsta_s`: cât de veche e poziția autobuzului.
- Comenzile sunt scurte și fără numele stației: `connection.cpp` primește cel mult
  63 de caractere, iar placa nu are nevoie de text, doar de numere.
- Timestamp-ul este `epoch_ms()` (ms de la 1970, UTC), la fel ca
  `System.currentTimeMillis()` în Java.

## Taskurile de pe placă

| Task | Tip | Prioritate | Eliberare | Ce face |
|---|---|---|---|---|
| `button_task` | sporadic | 7 | o apăsare din coada butonului; interval minim între sosiri 1000 ms | respinge apăsările prea dese (și bounce-ul); altfel publică `BOARDED` pe `event` |
| `led_task` | periodic | 6 | T = 50 ms, `xTaskDelayUntil` (grila r_k = r_0 + kT, fără derivă) | copiază starea, alege modul LED-ului și îl aprinde/stinge |
| `command_task` | aperiodic | 5 | o comandă din coada comenzilor | interpretează `BUS` / `NO_BUS` / `CONFIRMED` și actualizează starea |
| `button_isr` | rutină de întrerupere | – | front descrescător pe GPIO 9 (BOOT) | doar pune momentul apăsării în coada butonului (`xQueueSendFromISR`) |

- **De ce aceste priorități:** taskul sporadic are joburi foarte scurte și vrem ca
  confirmarea să plece imediat; taskul LED-ului are un termen-limită (clipirea
  trebuie să fie regulată); comenzile vin la 5 s și o întârziere de câteva ms nu
  contează, deci sunt best-effort. Toate sunt între 2 și 19 (peste `loopTask`,
  sub taskurile sistemului), cu stiva de 4096 de octeți.
- **Starea** (`TrackerState`) este partajată: o scrie taskul aperiodic, o citește
  taskul LED-ului (și taskul sporadic, pentru `done`). Este protejată de un mutex,
  ținut doar cât se copiază sau se scriu câmpurile, fără `Serial`, `mqtt_publish()`
  sau așteptări în el. ISR-ul nu ia niciodată mutexul.
- **`command_received()`** rulează pe taskul clientului MQTT: doar copiază textul
  în coada comenzilor (timeout 0) și iese; textul primit e valid doar în timpul
  apelului, de aceea elementul cozii conține textul însuși, nu un pointer.
- **Ordinea din `setup()`:** Wi-Fi, ora (SNTP), mutexul și cozile, `mqtt_start()`,
  taskurile, apoi întreruperea (după ce coada și taskul care o golește există).

## LED-ul și butonul

LED-ul albastru de pe placă (GPIO 8, aprins pe LOW):

| LED | Înseamnă | Condiția (în această ordine) |
|---|---|---|
| aprins 2 s, apoi stins | urcarea a fost confirmată de aplicație | s-a primit `CONFIRMED` |
| două sclipiri la 2 s | fără date: aplicația nu trimite nimic sau poziția e veche | nicio comandă de 30 s sau `varsta_s` > 90 |
| stins | niciun autobuz nu vine spre stație | `NO_BUS` |
| aprins continuu | autobuzul este în stație | `statii` = 0 |
| clipește repede (4 Hz) | **pleacă acum spre stație** | `eta_s` ≤ `mers_s` |
| clipește rar (1 Hz) | vine un autobuz, mai ai timp | altfel |

Butonul **BOOT** (GPIO 9) înseamnă „am urcat în autobuz”. Apăsarea este tratată de
o rutină de întrerupere; taskul sporadic o acceptă doar dacă a trecut cel puțin
1 s de la ultima acceptată, publică `BOARDED`, iar aplicația oprește urmărirea și
răspunde cu `CONFIRMED`.

```mermaid
sequenceDiagram
    participant U as Utilizator
    participant I as ISR BOOT
    participant B as task sporadic
    participant M as Broker MQTT
    participant J as Aplicația Java
    participant C as task aperiodic
    participant L as task LED

    U->>I: apasă BOOT
    I->>B: coada butonului (tick)
    B->>B: interval minim 1 s respectat?
    B->>M: event: esp32-c8b1c8;ts;BOARDED
    M->>J: BOARDED
    J->>J: oprește urmărirea
    J->>M: commands: CONFIRMED
    M->>C: CONFIRMED
    C->>C: starea: done = true (cu mutex)
    L->>U: LED aprins 2 s, apoi stins
```

## Cum se rulează

### 1. Aplicația Java

Necesită JDK 17+ și Maven. Cheia API și contul RabbitMQ **nu sunt în repository**:

```bash
cd tema-04-tracker-autobuz/solutie/aplicatie-java
cp secrets.example.properties secrets.properties   # completați cheie_api, rabbit_user, rabbit_pass
mvn -q compile exec:java                           # placa implicită: esp32-c8b1c8
mvn -q compile exec:java -Dexec.args="esp32-xxxxxx" # altă placă
```

Coada `queue-1711-laura-iacob` trebuie să existe pe brokerul RabbitMQ (aplicația
doar verifică existența ei, cu o declarație pasivă, și o leagă de `cluj.vehicles`).

Aplicația cere linia (de ex. `24B`; dacă numărul nu e unic, se alege din listă),
sensul, stația și minutele de mers pe jos. Apoi afișează la 5 s autobuzul cel mai
apropiat și comanda trimisă plăcii. Enter oprește aplicația.

Pentru laborator există și trei programe de test: `RabbitProducer` / `RabbitConsumer`
(mesaje text prin coada proprie) și `VehicleConsumer` (fluxul de vehicule, opțional
filtrat după linie):

```bash
mvn -q exec:java -Dexec.mainClass=ssatr.tracker.VehicleConsumer -Dexec.args="24B"
```

### 2. Placa

Arduino IDE, placa **ESP32C3 Dev Module**, **USB CDC On Boot: Enabled**. În
`esp32_tracker/config.h` puneți rețeaua Wi-Fi (2.4 GHz). Upload, apoi Serial
Monitor la 115200 baud: placa afișează `DEVICE_ID`, conectarea și fiecare schimbare
a LED-ului, comandă primită și apăsare de buton.

Fără placă, rolul ei poate fi jucat din MQTTX: abonare la
`ssatr/laura-iacob/devices/esp32-c8b1c8/commands` și publicare pe `.../event` a
textului `esp32-c8b1c8;1764600000000;BOARDED`.

## Limitări cunoscute

- ETA este o estimare cu viteză medie constantă; sursa nu oferă orare.
- Poziția pe traseu se aproximează prin stația cea mai apropiată: imediat după ce
  a plecat dintr-o stație, autobuzul pare încă „în” ea (cel mult o stație eroare).
- Coada are nume fix: două instanțe ale aplicației pornite simultan și-ar împărți
  mesajele.
