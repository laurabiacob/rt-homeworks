package ssatr.tracker;

import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Properties;

/**
 * Configurația aplicației. Adresele sunt publice și stau în cod; cheia API și
 * contul RabbitMQ se citesc din secrets.properties (ignorat de git) sau din
 * variabilele de mediu CHEIE_API, RABBIT_USER, RABBIT_PASS.
 */
public final class Config {

    /** Numele studentului în topic-uri (fără spații și diacritice). */
    public static final String STUDENT = "laura-iacob";

    public static final String API_URL = "https://control.aut.utcluj.ro/publictransport";

    public static final String RABBIT_HOST = "control.aut.utcluj.ro";
    public static final int RABBIT_PORT = 11156;
    public static final String RABBIT_EXCHANGE = "cluj.vehicles";
    /** Coada proprie, creată manual în interfața RabbitMQ la laborator. */
    public static final String RABBIT_QUEUE = "queue-1711-" + STUDENT;

    public static final String MQTT_BROKER = "tcp://control.aut.utcluj.ro:11188";

    /** Placa folosită implicit (ID-ul afișat de ESP32 la pornire). */
    public static final String DEFAULT_DEVICE = "esp32-c8b1c8";

    /**
     * Topic-ul "ssatr/<STUDENT>/devices/<deviceId>/<kind>", ca în temele 02 și 03,
     * ca să putem refolosi neschimbat connection.cpp pe placă. kind este:
     *   "commands"  aplicație -> placă: BUS ..., NO_BUS, CONFIRMED
     *   "event"     placă -> aplicație: deviceId;timestamp;BOARDED
     */
    public static String topic(String deviceId, String kind) {
        return "ssatr/" + STUDENT + "/devices/" + deviceId + "/" + kind;
    }

    private static final Properties SECRETS = loadSecrets();

    private Config() {
    }

    public static String apiKey() {
        return secret("cheie_api");
    }

    public static String rabbitUser() {
        return secret("rabbit_user");
    }

    public static String rabbitPass() {
        return secret("rabbit_pass");
    }

    /** Variabila de mediu are prioritate; altfel valoarea din secrets.properties. */
    private static String secret(String name) {
        String value = System.getenv(name.toUpperCase());
        if (value == null || value.isBlank()) {
            value = SECRETS.getProperty(name, "");
        }
        if (value.isBlank()) {
            throw new IllegalStateException("Lipsește " + name
                    + ": completați secrets.properties sau variabila " + name.toUpperCase());
        }
        return value.trim();
    }

    private static Properties loadSecrets() {
        Properties p = new Properties();
        Path file = Path.of("secrets.properties");   // relativ la folderul din care se rulează
        if (Files.exists(file)) {
            try (InputStream in = Files.newInputStream(file)) {
                p.load(in);
            } catch (IOException e) {
                System.err.println("Nu pot citi " + file + ": " + e.getMessage());
            }
        }
        return p;
    }
}
