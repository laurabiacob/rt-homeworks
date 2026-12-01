package ssatr.tracker;

import com.rabbitmq.client.Channel;
import com.rabbitmq.client.Connection;

import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.Optional;
import java.util.Scanner;
import java.util.concurrent.BlockingQueue;
import java.util.concurrent.Executors;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

/**
 * Aplicația Java a tracker-ului. Pasul 1: utilizatorul alege linia, sensul și
 * stația din datele reale (API REST), plus timpul de mers pe jos până la stație.
 * Pasul 2: urmărește pozițiile din RabbitMQ și calculează autobuzul cel mai apropiat.
 * Pasul 3: îl trimite plăcii prin MQTT și așteaptă confirmarea urcării (BOARDED).
 *
 * Rulare: mvn -q compile exec:java -Dexec.args="esp32-xxxxxx" (implicit Config.DEFAULT_DEVICE)
 */
public class TrackerApp {

    /** Ce urmărește utilizatorul. */
    public record Selection(CtpApi.Line line, CtpApi.Direction direction,
                            int stopIndex, int walkMinutes) {
        public CtpApi.Stop stop() {
            return direction.stops().get(stopIndex);
        }
    }

    public static void main(String[] args) throws Exception {
        String deviceId = args.length > 0 ? args[0] : Config.DEFAULT_DEVICE;
        CtpApi api = new CtpApi(Config.apiKey());
        Scanner in = new Scanner(System.in);

        Selection sel = choose(api, in);
        System.out.printf("%nUrmăresc linia %s spre %s, stația %s (%d min de mers pe jos), placa %s.%n",
                sel.line().line(), sel.direction().headsign(), sel.stop().name(), sel.walkMinutes(), deviceId);

        VehicleTracker tracker = new VehicleTracker(sel);

        // Pasul 3: MQTT spre placă. Evenimentele plăcii (BOARDED) și Enter-ul de la
        // tastatură ajung în aceeași coadă, pe care o golește firul main.
        BlockingQueue<String> events = new LinkedBlockingQueue<>();
        MqttConnection mqtt = new MqttConnection("tracker-" + Config.STUDENT);
        mqtt.connect();
        mqtt.subscribe(Config.topic(deviceId, "event"), events);
        String commands = Config.topic(deviceId, "commands");

        // Pasul 2: pozițiile vin din RabbitMQ, prin coada proprie legată de cluj.vehicles.
        // Callback-ul doar actualizează harta; calculul îl face firul periodic de mai jos.
        try (Connection connection = RabbitConnection.open("tracker");
             Channel channel = connection.createChannel()) {
            channel.exchangeDeclare(Config.RABBIT_EXCHANGE, "fanout");
            RabbitConnection.declareQueue(channel);
            channel.queueBind(Config.RABBIT_QUEUE, Config.RABBIT_EXCHANGE, "");
            channel.basicConsume(Config.RABBIT_QUEUE, true,
                    (tag, message) -> tracker.onMessage(new String(message.getBody(), StandardCharsets.UTF_8)),
                    tag -> System.out.println("Consumator anulat de broker"));

            // raport periodic la 5 s: datele vin cam la 20 s, deci nu are rost mai des;
            // placa consideră legătura pierdută dacă nu primește nimic mai mult timp
            ScheduledExecutorService timer = Executors.newSingleThreadScheduledExecutor();
            timer.scheduleAtFixedRate(() -> report(tracker, mqtt, commands), 5, 5, TimeUnit.SECONDS);

            Thread keyboard = new Thread(() -> {
                in.nextLine();
                events.add("QUIT");
            });
            keyboard.setDaemon(true);
            keyboard.start();

            System.out.println("Aștept pozițiile (prima imagine a flotei se adună în ~1 min).");
            System.out.println("Confirmarea vine din butonul BOOT al plăcii; Enter pentru oprire.");
            while (true) {
                String event = events.take();
                if (event.equals("QUIT")) {
                    break;
                }
                if (event.endsWith(";BOARDED")) {
                    // utilizatorul a urcat: oprim urmărirea și îi confirmăm plăcii
                    timer.shutdownNow();
                    mqtt.publish(commands, "CONFIRMED");
                    Optional<VehicleTracker.Approach> a = tracker.closest();
                    System.out.printf("%nUrcare confirmată de %s%s.%n", event.split(";")[0],
                            a.map(x -> ", cel mai probabil în autobuzul " + x.vehicle().label()).orElse(""));
                    break;
                }
                System.out.println("Eveniment necunoscut de la placă: " + event);
            }
            timer.shutdownNow();
        } finally {
            mqtt.disconnect();
        }
    }

    /**
     * Calculează autobuzul cel mai apropiat și îl trimite plăcii:
     *   BUS <statii> <eta_s> <mers_s> <varsta_s>   sau   NO_BUS
     * Placa decide singură ce arată LED-ul (de ex. „pleacă acum” dacă eta_s <= mers_s).
     */
    static void report(VehicleTracker tracker, MqttConnection mqtt, String commands) {
        try {
            Optional<VehicleTracker.Approach> a = tracker.closest();
            int walkS = tracker.walkSeconds();
            if (a.isEmpty()) {
                mqtt.publish(commands, "NO_BUS");
                System.out.printf("%d vehicule pe sens, niciunul nu vine spre stație -> NO_BUS%n", tracker.count());
                return;
            }
            VehicleTracker.Approach x = a.get();
            String cmd = String.format("BUS %d %d %d %d", x.stopsAway(), x.etaS(), walkS, x.ageS());
            mqtt.publish(commands, cmd);
            System.out.printf("Autobuzul %s: %d stații, %d m, ~%d min (poziție veche de %d s) -> %s%n",
                    x.vehicle().label(), x.stopsAway(), x.distanceM(), (x.etaS() + 59) / 60, x.ageS(), cmd);
        } catch (RuntimeException e) {
            // o excepție necaptată ar opri definitiv scheduleAtFixedRate
            System.err.println("Eroare la calcul: " + e);
        }
    }

    static Selection choose(CtpApi api, Scanner in) throws Exception {
        List<CtpApi.Line> lines = api.lines();

        // 1. linia: numărul afișat nu e unic (există două linii "12"), deci se alege din listă
        CtpApi.Line line;
        while (true) {
            System.out.print("Linia (ex. 24B): ");
            String wanted = in.nextLine().trim();
            List<CtpApi.Line> matches = lines.stream()
                    .filter(l -> l.line().equalsIgnoreCase(wanted))
                    .toList();
            if (matches.isEmpty()) {
                System.out.println("Nu există linia " + wanted + ".");
                continue;
            }
            line = matches.size() == 1 ? matches.get(0)
                    : matches.get(pick(in, matches.stream()
                    .map(l -> l.line() + "  " + l.name() + " (" + l.type() + ")").toList()));
            break;
        }

        // 2. sensul
        List<CtpApi.Direction> directions = api.directions(line.routeId());
        CtpApi.Direction direction = directions.get(pick(in, directions.stream()
                .map(d -> "spre " + d.headsign() + " (" + d.stops().size() + " stații)").toList()));

        // 3. stația, în ordinea parcurgerii
        int stopIndex = pick(in, direction.stops().stream().map(CtpApi.Stop::name).toList());

        // 4. timpul de mers pe jos până la stație
        int walk = readInt(in, "Minute de mers pe jos până la stație: ", 0, 60);

        return new Selection(line, direction, stopIndex, walk);
    }

    /** Afișează o listă numerotată și întoarce indexul ales. */
    static int pick(Scanner in, List<String> options) {
        for (int i = 0; i < options.size(); i++) {
            System.out.printf("%3d. %s%n", i + 1, options.get(i));
        }
        return readInt(in, "Alegeți (1-" + options.size() + "): ", 1, options.size()) - 1;
    }

    static int readInt(Scanner in, String prompt, int min, int max) {
        while (true) {
            System.out.print(prompt);
            try {
                int v = Integer.parseInt(in.nextLine().trim());
                if (v >= min && v <= max) {
                    return v;
                }
            } catch (NumberFormatException ignored) {
                // se cere din nou
            }
            System.out.println("Valoare între " + min + " și " + max + ".");
        }
    }
}
