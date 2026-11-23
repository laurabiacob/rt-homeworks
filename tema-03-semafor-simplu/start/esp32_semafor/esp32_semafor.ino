// Semafor pentru pietoni, cu buton, pe ESP32-C3 Super Mini.
//
// Placa este controlerul semaforului; lămpile sunt desenate de dashboard, care
// le aprinde după mesajele "lights" publicate de placă. Patru activități:
//
//   ISR buton BOOT ----+
//                      +--(coada butonului)--> task sporadic
//   command_received --+   (BUTTON)                 |
//                                                   v
//                                         [ starea semaforului ] <-- mutex
//                                            ^          |
//                                            |          v
//                         task periodic de control   task periodic de ieșire
//                         (fazele, T = 100 ms)       (lămpile, T = 500 ms) --> lights
//
// Gata implementate (nu trebuie modificate):
//   config.h         setările: Wi-Fi, broker, STUDENT, pinii, perioadele, duratele fazelor
//   connection.h/cpp Wi-Fi, ora exactă (SNTP), clientul MQTT, mqtt_publish(), epoch_ms()
//
// Așa cum este, schița se conectează la Wi-Fi și la broker și afișează pe
// Serial comenzile primite. Restul îl scrieți voi: TODO 0 ... TODO 3.
//
// Placa: ESP32C3 Dev Module, USB CDC On Boot: Enabled. Serial Monitor: 115200 baud.

#include "config.h"
#include "connection.h"

// Fazele semaforului (vezi tabelul și diagrama din README.md). Numele din
// PHASE_NAMES sunt cele din mesajul "lights", în aceeași ordine ca în enum.
enum Phase { CAR_GREEN, CAR_YELLOW, ALL_RED, PED_GREEN };
const char* const PHASE_NAMES[] = {"CAR_GREEN", "CAR_YELLOW", "ALL_RED", "PED_GREEN"};

// Culorile unei lămpi, cu numele din mesajul "lights".
enum Light { RED, YELLOW, GREEN };
const char* const LIGHT_NAMES[] = {"RED", "YELLOW", "GREEN"};

// TODO 0 (c): STAREA SEMAFORULUI, partajată de taskuri și protejată de un
//   mutex (xSemaphoreCreateMutex). De exemplu un struct cu:
//   - faza curentă
//   - momentul intrării în faza curentă (millis()), din care se calculează
//     cât a durat faza și cât mai are
//   - cererea pietonului (lampa AȘTEPTAȚI): setată de taskul sporadic,
//     ștearsă de taskul de control la intrarea în PED_GREEN
//   Mutexul se ține cât mai puțin: în el doar citiți sau scrieți câmpurile
//   (eventual copiați starea într-o variabilă locală). Fără mqtt_publish(),
//   Serial sau așteptări cât timp țineți mutexul.

struct TrafficState {
    Phase phase;              // faza curentă
    uint32_t phase_start_ms;  // millis() la intrarea în faza curentă
    bool ped_request;         // cererea pietonului (lampa AȘTEPTAȚI)
};

TrafficState state = {CAR_GREEN, 0, false};  // accesată doar cu state_mutex luat
SemaphoreHandle_t state_mutex;

// Prioritățile: Rate Monotonic pentru cele două taskuri periodice (perioada
// mai mică -> prioritatea mai mare). Taskul sporadic (TODO 3) va fi cel mai
// prioritar: are joburi scurte și vrem ca lampa AȘTEPTAȚI să reacționeze repede.
const UBaseType_t BUTTON_PRIORITY = 7;   // sporadic, interval minim 1000 ms
const UBaseType_t CONTROL_PRIORITY = 6;  // T = 100 ms
const UBaseType_t OUTPUT_PRIORITY = 5;   // T = 500 ms
const uint32_t TASK_STACK = 4096;        // octeți

// TODO 1: TASK PERIODIC DE CONTROL, cu perioada CONTROL_PERIOD_MS.
//   La fiecare job, cu mutexul luat, decide dacă faza curentă s-a terminat și
//   trece în faza următoare, după tabelul din README.md:
//     CAR_GREEN  -> CAR_YELLOW  după CAR_GREEN_MIN_MS, doar dacă există o cerere
//     CAR_YELLOW -> ALL_RED     după CAR_YELLOW_MS
//     ALL_RED    -> PED_GREEN   după ALL_RED_MS; aici se șterge cererea pietonului
//     PED_GREEN  -> CAR_GREEN   după PED_GREEN_MS
//   La fiecare schimbare de fază notați momentul intrării în faza nouă.
//   Taskul nu publică nimic: doar actualizează starea. După ce eliberează
//   mutexul, afișează pe Serial faza nouă, dacă s-a schimbat.
//   Eliberările respectă grila r_k = r_0 + kT: așteptare absolută (xTaskDelayUntil).
//   Durata unei faze se măsoară cu un timp monoton (millis()), nu cu epoch_ms().

void control_task(void* param) {
    TickType_t last_wake = xTaskGetTickCount();  // r_0
    for (;;) {
        // 1. mutexul luat doar pentru citirea și scrierea câmpurilor
        xSemaphoreTake(state_mutex, portMAX_DELAY);
        uint32_t now = millis();
        Phase old_phase = state.phase;
        uint32_t elapsed = now - state.phase_start_ms;  // 2. cât a durat faza curentă

        // 3. condiția de ieșire din faza curentă (coloana "Se termină când")
        Phase next = old_phase;
        switch (old_phase) {
            case CAR_GREEN:
                if (elapsed >= CAR_GREEN_MIN_MS && state.ped_request) next = CAR_YELLOW;
                break;
            case CAR_YELLOW:
                if (elapsed >= CAR_YELLOW_MS) next = ALL_RED;
                break;
            case ALL_RED:
                if (elapsed >= ALL_RED_MS) next = PED_GREEN;
                break;
            case PED_GREEN:
                if (elapsed >= PED_GREEN_MS) next = CAR_GREEN;
                break;
        }

        // 4. trecerea în faza nouă: notăm momentul intrării; pietonul primește
        //    ce a cerut, deci cererea se șterge la intrarea în PED_GREEN
        bool changed = (next != old_phase);
        if (changed) {
            state.phase = next;
            state.phase_start_ms = now;
            if (next == PED_GREEN) state.ped_request = false;
        }
        xSemaphoreGive(state_mutex);

        // 5. Serial doar după ce am eliberat mutexul
        if (changed) {
            Serial.printf("[control] %s -> %s (după %u ms)\n", PHASE_NAMES[old_phase],
                          PHASE_NAMES[next], (unsigned)elapsed);
        }

        // eliberarea următoare pe grilă: r_k = r_0 + kT
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CONTROL_PERIOD_MS));
    }
}

// TODO 2: TASK PERIODIC DE IEȘIRE, cu perioada OUTPUT_PERIOD_MS.
//   La fiecare job:
//   - copiază starea (cu mutexul luat, cât mai scurt)
//   - stabilește culorile celor două lămpi din faza curentă (tabelul din README.md)
//   - calculează secundele rămase din verdele pietonilor: în PED_GREEN,
//     rotunjite în sus (7,2 s rămase -> 8); 0 în celelalte faze
//   - publică: mqtt_publish("lights", "deviceId;timestamp;faza;masini;pietoni;asteptati;secunde")
//     de exemplu "esp32-a1b2c3;1727600000000;PED_GREEN;RED;GREEN;0;8"
//   - aprinde LED-ul de pe placă (LED_PIN, aprins pe LOW) cât timp lampa
//     AȘTEPTAȚI este aprinsă
//   Așteptare absolută (xTaskDelayUntil), ca și la taskul de control.

void output_task(void* param) {
    char text[96];
    TickType_t last_wake = xTaskGetTickCount();  // r_0
    for (;;) {
        // 1. copia stării, cu mutexul ținut doar cât copiem câmpurile
        xSemaphoreTake(state_mutex, portMAX_DELAY);
        TrafficState s = state;
        xSemaphoreGive(state_mutex);

        // 2. culorile lămpilor, din faza copiată
        Light cars = RED;
        Light peds = RED;
        switch (s.phase) {
            case CAR_GREEN:  cars = GREEN;  peds = RED;   break;
            case CAR_YELLOW: cars = YELLOW; peds = RED;   break;
            case ALL_RED:    cars = RED;    peds = RED;   break;
            case PED_GREEN:  cars = RED;    peds = GREEN; break;
        }

        // 3. secundele rămase pentru pietoni, rotunjite în sus (7,2 s -> 8)
        uint32_t seconds = 0;
        if (s.phase == PED_GREEN) {
            uint32_t elapsed = millis() - s.phase_start_ms;
            uint32_t remaining = elapsed < PED_GREEN_MS ? PED_GREEN_MS - elapsed : 0;
            seconds = (remaining + 999) / 1000;
        }

        // 4. mesajul "lights" și LED-ul plăcii (aprins pe LOW) pentru AȘTEPTAȚI
        snprintf(text, sizeof(text), "%s;%lld;%s;%s;%s;%d;%u",
                 DEVICE_ID, (long long)epoch_ms(), PHASE_NAMES[s.phase],
                 LIGHT_NAMES[cars], LIGHT_NAMES[peds], s.ped_request ? 1 : 0,
                 (unsigned)seconds);
        mqtt_publish("lights", text);
        digitalWrite(LED_PIN, s.ped_request ? LOW : HIGH);

        // eliberarea următoare pe grilă: r_k = r_0 + kT
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(OUTPUT_PERIOD_MS));
    }
}

// TODO 3: TASK SPORADIC, tratează apăsările butonului pentru pietoni.
//   Apăsările vin din două surse, în aceeași coadă (coada butonului):
//   - butonul BOOT de pe placă, printr-o rutină de întrerupere (ISR, mai jos)
//   - butonul virtual din dashboard: comanda "BUTTON", pusă în coadă de
//     command_received()
//   Taskul:
//   - așteaptă o apăsare din coada butonului
//   - dacă de la ultima apăsare acceptată au trecut mai puțin de
//     MIN_INTERARRIVAL_MS, o respinge (mesaj pe Serial). Așa se filtrează și
//     contactele imperfecte ale butonului (bounce), care produc mai multe
//     întreruperi la o singură apăsare.
//   - altfel înregistrează cererea pietonului în starea semaforului (cu mutexul)
//     și afișează pe Serial că a acceptat-o
//   Momentul sosirii se ia când apăsarea intră în coadă (în ISR sau în
//   command_received()), nu când o preia taskul, și se pune în elementul cozii.

// Elementul cozii butonului: datele însele, nu pointeri (coada le copiază).
struct ButtonPress {
    TickType_t tick;      // momentul sosirii, pus de cel care trimite
    bool from_dashboard;  // true: comanda BUTTON; false: butonul BOOT (ISR)
};

const UBaseType_t BUTTON_QUEUE_LEN = 10;
QueueHandle_t button_queue;

void button_task(void* param) {
    ButtonPress press;
    TickType_t last_accepted = 0;  // momentul ultimei apăsări acceptate
    bool any_accepted = false;     // încă nicio apăsare acceptată
    for (;;) {
        // eliberarea taskului sporadic: sosirea unei apăsări în coadă
        xQueueReceive(button_queue, &press, portMAX_DELAY);
        const char* source = press.from_dashboard ? "BUTTON" : "BOOT";

        // intervalul minim între sosiri: respinge apăsările prea dese și bounce-ul
        TickType_t since = press.tick - last_accepted;
        if (any_accepted && since < pdMS_TO_TICKS(MIN_INTERARRIVAL_MS)) {
            Serial.printf("[buton] %s respinsă: la %u ms de ultima acceptată (minim %u ms)\n",
                          source, (unsigned)pdTICKS_TO_MS(since), (unsigned)MIN_INTERARRIVAL_MS);
            continue;
        }
        any_accepted = true;
        last_accepted = press.tick;

        // înregistrează cererea pietonului; mai multe apăsări = tot o singură cerere
        xSemaphoreTake(state_mutex, portMAX_DELAY);
        bool already = state.ped_request;
        state.ped_request = true;
        xSemaphoreGive(state_mutex);

        Serial.printf("[buton] %s acceptată%s\n", source,
                      already ? " (cererea exista deja)" : ": AȘTEPTAȚI aprinsă");
    }
}

// TODO 3: RUTINA DE ÎNTRERUPERE a butonului BOOT, înregistrată în setup() cu
//   attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), button_isr, FALLING).
//   Scurtă: pune o apăsare în coada butonului cu xQueueSendFromISR() și atât.
//   Fără Serial, fără mqtt_publish(), fără mutex. Se declară cu IRAM_ATTR:
//
//   void IRAM_ATTR button_isr(void) { ... }

void IRAM_ATTR button_isr(void) {
    ButtonPress press = {xTaskGetTickCountFromISR(), false};
    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(button_queue, &press, &woken);  // coada plină: apăsarea se pierde
    portYIELD_FROM_ISR(woken);  // dacă a fost trezit un task mai prioritar, rulează imediat
}

// Apelată de clientul MQTT pentru fiecare comandă primită (vezi connection.h).
void command_received(const char* text) {
    Serial.printf("[mqtt] comandă primită: %s\n", text);
    // TODO 3: "BUTTON" merge în coada butonului (o apăsare, la fel ca cea din
    //   ISR), fără să vă blocați (timeout 0). Celelalte comenzi se ignoră:
    //   în această temă placa nu are alte comenzi.
    if (strcmp(text, "BUTTON") != 0) return;
    ButtonPress press = {xTaskGetTickCount(), true};
    if (xQueueSend(button_queue, &press, 0) != pdTRUE) {
        Serial.println("[mqtt] coada butonului plină: BUTTON pierdut");
    }
}

void setup() {
    Serial.begin(115200);
    // Fără așteptare la scriere: cu placa la USB, dar fără Serial Monitor deschis,
    // fiecare Serial.printf() ar aștepta până la 2 s să fie citit și ar întârzia
    // taskul care scrie. Așa, textul pe care nu-l citește nimeni se pierde.
    Serial.setTxTimeoutMs(0);
    uint32_t t = millis();
    while (!Serial && millis() - t < 3000) delay(10);  // așteptăm Serial Monitor, cel mult 3 s
    delay(200);
    Serial.println();
    Serial.printf("=== tema 03: STUDENT %s, DEVICE_ID %s ===\n", STUDENT, DEVICE_ID);

    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, HIGH);  // LED stins
    pinMode(BUTTON_PIN, INPUT_PULLUP);

    wifi_connect();
    time_sync();

    // TODO 0 (a): creați mutexul stării (xSemaphoreCreateMutex) și coada
    //   butonului (xQueueCreate). Înainte de mqtt_start(): de acolo încolo pot
    //   sosi comenzi, iar command_received() pune "BUTTON" în coadă.
    //   Notați și momentul intrării în faza inițială (CAR_GREEN).
    state_mutex = xSemaphoreCreateMutex();
    button_queue = xQueueCreate(BUTTON_QUEUE_LEN, sizeof(ButtonPress));
    state.phase_start_ms = millis();  // încă nu rulează niciun task: fără mutex

    mqtt_start();

    // TODO 0 (b): porniți cele trei taskuri (xTaskCreate), apoi înregistrați
    //   întreruperea butonului (attachInterrupt). Alegeți prioritățile între
    //   2 și 19 (peste loopTask, sub taskurile sistemului); pentru cele două
    //   taskuri periodice, după regula Rate Monotonic. Stiva, în octeți: cel puțin 4096.
    xTaskCreate(control_task, "control", TASK_STACK, NULL, CONTROL_PRIORITY, NULL);
    xTaskCreate(output_task, "output", TASK_STACK, NULL, OUTPUT_PRIORITY, NULL);
    xTaskCreate(button_task, "button", TASK_STACK, NULL, BUTTON_PRIORITY, NULL);
    // întreruperea după ce coada și taskul există: la apăsarea BOOT (front descrescător)
    attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), button_isr, FALLING);
}

void loop() {
    // Totul se face în taskuri: loop() nu are nimic de făcut.
    delay(1000);
}
