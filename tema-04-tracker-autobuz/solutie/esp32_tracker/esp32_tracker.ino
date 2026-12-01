// Tracker personal de autobuz pe ESP32-C3 Super Mini.
//
// Aplicația Java urmărește autobuzele (RabbitMQ) și trimite plăcii, la 5 s,
// cât de departe este cel mai apropiat autobuz. Placa decide ce arată LED-ul
// și trimite confirmarea urcării din butonul BOOT. Trei taskuri și o ISR:
//
//   MQTT "commands" --> command_received --(coada comenzilor)--> task aperiodic
//                                                                   |
//                                                                   v
//                              task periodic LED (T = 50 ms) <-- [ starea ] <-- mutex
//                                                                   ^
//   ISR buton BOOT --(coada butonului)--> task sporadic -----------+--> MQTT "event": BOARDED
//
// Ce arată LED-ul:
//   stins                       niciun autobuz nu vine spre stație
//   clipește rar (1 Hz)         vine un autobuz, mai e timp
//   clipește repede (4 Hz)      PLEACĂ ACUM: autobuzul ajunge în cel mult timpul de mers pe jos
//   aprins continuu             autobuzul este în stație (0 stații distanță)
//   două sclipiri la 2 s        fără date: aplicația nu trimite nimic sau poziția e prea veche
//   aprins 2 s, apoi stins      urcarea a fost confirmată de aplicație
//
// Butonul BOOT: „am urcat în autobuz” -> placa publică BOARDED.
//
// Placa: ESP32C3 Dev Module, USB CDC On Boot: Enabled. Serial Monitor: 115200 baud.

#include "config.h"
#include "connection.h"

// STAREA tracker-ului, partajată de taskuri și protejată de un mutex.
// O scrie taskul aperiodic (din comenzi) și taskul sporadic (după BOARDED);
// o citește taskul LED-ului. Mutexul se ține doar cât se citesc sau se scriu
// câmpurile: fără Serial, mqtt_publish() sau așteptări în el.
struct TrackerState {
    bool link_ok;            // s-a primit măcar o comandă de la aplicație
    uint32_t last_cmd_ms;    // millis() la ultima comandă BUS / NO_BUS
    bool have_bus;           // ultima comandă a fost BUS
    int stops;               // stații până la stația utilizatorului
    int eta_s;               // timpul estimat până ajunge autobuzul
    int walk_s;              // timpul de mers pe jos până la stație
    int age_s;               // vechimea poziției autobuzului
    bool done;               // urcarea confirmată: urmărirea s-a terminat
    uint32_t done_ms;        // millis() la confirmare
};

TrackerState state = {};  // accesată doar cu state_mutex luat
SemaphoreHandle_t state_mutex;

// Modurile LED-ului, calculate de taskul periodic din stare.
enum LedMode { LED_OFF, LED_FAR, LED_LEAVE, LED_AT_STOP, LED_NO_DATA, LED_CONFIRMED };
const char* const LED_NAMES[] = {"STINS (niciun autobuz)", "RAR (vine un autobuz)",
                                 "REPEDE (pleacă acum)", "APRINS (autobuzul e în stație)",
                                 "DOUĂ SCLIPIRI (fără date)", "CONFIRMAT"};

// Prioritățile, între 2 și 19 (peste loopTask, sub taskurile sistemului):
// - sporadic: joburi foarte scurte, iar confirmarea trebuie să plece repede
// - periodic LED: are un termen-limită (clipirea trebuie să arate regulat)
// - aperiodic: comenzile vin la 5 s, best-effort; o întârziere mică nu contează
const UBaseType_t BUTTON_PRIORITY = 7;
const UBaseType_t LED_PRIORITY = 6;
const UBaseType_t COMMAND_PRIORITY = 5;
const uint32_t TASK_STACK = 4096;  // octeți

// ---------------------------------------------------------------------------
// TASK APERIODIC: comenzile aplicației, în ordinea sosirii.

// Elementul cozii: textul însuși, nu un pointer (coada îl copiază, iar textul
// primit în command_received() e valid doar în timpul apelului).
struct Command {
    char text[COMMAND_MAX_LEN];
};

const UBaseType_t COMMAND_QUEUE_LEN = 10;
QueueHandle_t command_queue;

void command_task(void* param) {
    Command cmd;
    for (;;) {
        // eliberarea taskului aperiodic: sosirea unei comenzi
        xQueueReceive(command_queue, &cmd, portMAX_DELAY);

        int stops, eta, walk, age;
        uint32_t now = millis();
        if (sscanf(cmd.text, "BUS %d %d %d %d", &stops, &eta, &walk, &age) == 4) {
            xSemaphoreTake(state_mutex, portMAX_DELAY);
            state.link_ok = true;
            state.last_cmd_ms = now;
            state.have_bus = true;
            state.stops = stops;
            state.eta_s = eta;
            state.walk_s = walk;
            state.age_s = age;
            state.done = false;  // aplicația a pornit o urmărire nouă
            xSemaphoreGive(state_mutex);
            Serial.printf("[comandă] autobuz la %d stații, ~%d s (mers %d s, poziție de %d s)\n",
                          stops, eta, walk, age);
        } else if (strcmp(cmd.text, "NO_BUS") == 0) {
            xSemaphoreTake(state_mutex, portMAX_DELAY);
            state.link_ok = true;
            state.last_cmd_ms = now;
            state.have_bus = false;
            state.done = false;
            xSemaphoreGive(state_mutex);
            Serial.println("[comandă] niciun autobuz spre stație");
        } else if (strcmp(cmd.text, "CONFIRMED") == 0) {
            xSemaphoreTake(state_mutex, portMAX_DELAY);
            state.done = true;
            state.done_ms = now;
            xSemaphoreGive(state_mutex);
            Serial.println("[comandă] urcarea a fost confirmată de aplicație");
        } else {
            // o comandă greșită nu oprește taskul
            Serial.printf("[comandă] necunoscută, ignorată: %s\n", cmd.text);
        }
    }
}

// Apelată de clientul MQTT pentru fiecare comandă (vezi connection.h): doar
// pune comanda în coadă, fără să se blocheze (timeout 0).
void command_received(const char* text) {
    Command cmd;
    strncpy(cmd.text, text, sizeof(cmd.text) - 1);
    cmd.text[sizeof(cmd.text) - 1] = '\0';
    if (xQueueSend(command_queue, &cmd, 0) != pdTRUE) {
        Serial.println("[mqtt] coada comenzilor plină: comandă pierdută");
    }
}

// ---------------------------------------------------------------------------
// TASK PERIODIC: LED-ul, cu perioada LED_PERIOD_MS.

// Modul LED-ului, din copia stării. Ordinea testelor dă prioritatea situațiilor.
LedMode led_mode(const TrackerState& s, uint32_t now) {
    if (s.done) return (now - s.done_ms < CONFIRMED_SHOW_MS) ? LED_CONFIRMED : LED_OFF;
    if (!s.link_ok || now - s.last_cmd_ms > LINK_TIMEOUT_MS) return LED_NO_DATA;
    if (!s.have_bus) return LED_OFF;
    if (s.age_s > STALE_AGE_S) return LED_NO_DATA;
    if (s.stops == 0) return LED_AT_STOP;
    if (s.eta_s <= s.walk_s) return LED_LEAVE;
    return LED_FAR;
}

// Aprins sau stins la jobul k (un job = LED_PERIOD_MS = 50 ms).
bool led_on(LedMode mode, uint32_t k) {
    switch (mode) {
        case LED_FAR:       return k % 20 < 10;               // 1 Hz: 500 ms aprins, 500 ms stins
        case LED_LEAVE:     return k % 5 < 2;                 // 4 Hz: 100 ms aprins, 150 ms stins
        case LED_AT_STOP:   return true;
        case LED_NO_DATA:   return k % 40 < 2 || (k % 40 >= 4 && k % 40 < 6);  // două sclipiri la 2 s
        case LED_CONFIRMED: return true;
        default:            return false;
    }
}

void led_task(void* param) {
    LedMode last_mode = LED_OFF;
    bool first = true;
    uint32_t k = 0;
    TickType_t last_wake = xTaskGetTickCount();  // r_0
    for (;;) {
        // copia stării, cu mutexul ținut doar cât copiem câmpurile
        xSemaphoreTake(state_mutex, portMAX_DELAY);
        TrackerState s = state;
        xSemaphoreGive(state_mutex);

        LedMode mode = led_mode(s, millis());
        digitalWrite(LED_PIN, led_on(mode, k) ? LOW : HIGH);  // aprins pe LOW

        if (first || mode != last_mode) {
            Serial.printf("[led] %s\n", LED_NAMES[mode]);
            last_mode = mode;
            first = false;
        }
        k++;

        // eliberarea următoare pe grilă: r_k = r_0 + kT, fără derivă
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(LED_PERIOD_MS));
    }
}

// ---------------------------------------------------------------------------
// TASK SPORADIC: butonul BOOT („am urcat”), cu interval minim între sosiri.

// Elementul cozii butonului: momentul sosirii, pus de ISR.
struct ButtonPress {
    TickType_t tick;
};

const UBaseType_t BUTTON_QUEUE_LEN = 10;
QueueHandle_t button_queue;

void button_task(void* param) {
    ButtonPress press;
    char text[64];
    TickType_t last_accepted = 0;
    bool any_accepted = false;
    for (;;) {
        // eliberarea taskului sporadic: sosirea unei apăsări în coadă
        xQueueReceive(button_queue, &press, portMAX_DELAY);

        // intervalul minim între sosiri: respinge apăsările prea dese și bounce-ul
        TickType_t since = press.tick - last_accepted;
        if (any_accepted && since < pdMS_TO_TICKS(MIN_INTERARRIVAL_MS)) {
            Serial.printf("[buton] respinsă: la %u ms de ultima acceptată (minim %u ms)\n",
                          (unsigned)pdTICKS_TO_MS(since), (unsigned)MIN_INTERARRIVAL_MS);
            continue;
        }
        any_accepted = true;
        last_accepted = press.tick;

        xSemaphoreTake(state_mutex, portMAX_DELAY);
        bool done = state.done;
        xSemaphoreGive(state_mutex);

        if (done) {
            Serial.println("[buton] urcarea e deja confirmată: ignorată");
            continue;
        }
        // publicarea în afara mutexului
        snprintf(text, sizeof(text), "%s;%lld;BOARDED", DEVICE_ID, (long long)epoch_ms());
        bool ok = mqtt_publish("event", text);
        Serial.printf("[buton] acceptată: %s %s\n", text, ok ? "trimis" : "NETRIMIS");
    }
}

// Rutina de întrerupere a butonului BOOT: scurtă, doar pune apăsarea în coadă.
// Fără Serial, fără mqtt_publish(), fără mutex.
void IRAM_ATTR button_isr(void) {
    ButtonPress press = {xTaskGetTickCountFromISR()};
    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(button_queue, &press, &woken);  // coada plină: apăsarea se pierde
    portYIELD_FROM_ISR(woken);  // dacă a fost trezit un task mai prioritar, rulează imediat
}

// ---------------------------------------------------------------------------

void setup() {
    Serial.begin(115200);
    // Fără așteptare la scriere: fără Serial Monitor deschis, Serial.printf()
    // ar întârzia taskul care scrie.
    Serial.setTxTimeoutMs(0);
    uint32_t t = millis();
    while (!Serial && millis() - t < 3000) delay(10);  // așteptăm Serial Monitor, cel mult 3 s
    delay(200);
    Serial.println();
    Serial.printf("=== tema 04: STUDENT %s, DEVICE_ID %s ===\n", STUDENT, DEVICE_ID);

    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, HIGH);  // LED stins
    pinMode(BUTTON_PIN, INPUT_PULLUP);

    wifi_connect();
    time_sync();

    // mutexul și cozile înainte de mqtt_start(): de acolo încolo pot sosi comenzi
    state_mutex = xSemaphoreCreateMutex();
    command_queue = xQueueCreate(COMMAND_QUEUE_LEN, sizeof(Command));
    button_queue = xQueueCreate(BUTTON_QUEUE_LEN, sizeof(ButtonPress));

    mqtt_start();

    xTaskCreate(command_task, "command", TASK_STACK, NULL, COMMAND_PRIORITY, NULL);
    xTaskCreate(led_task, "led", TASK_STACK, NULL, LED_PRIORITY, NULL);
    xTaskCreate(button_task, "button", TASK_STACK, NULL, BUTTON_PRIORITY, NULL);
    // întreruperea după ce coada și taskul există: la apăsarea BOOT (front descrescător)
    attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), button_isr, FALLING);
}

void loop() {
    // Totul se face în taskuri: loop() nu are nimic de făcut.
    delay(1000);
}
