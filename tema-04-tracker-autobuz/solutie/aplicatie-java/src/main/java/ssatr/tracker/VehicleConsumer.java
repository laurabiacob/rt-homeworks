package ssatr.tracker;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.rabbitmq.client.Channel;
import com.rabbitmq.client.Connection;

import java.nio.charset.StandardCharsets;

/**
 * Test de laborator: leagă coada proprie de exchange-ul fanout cluj.vehicles și
 * afișează pozițiile vehiculelor pe măsură ce sosesc. Opțional, filtrează după
 * numărul liniei (ex. -Dexec.args="24B").
 *
 * Rulare: mvn -q compile exec:java -Dexec.mainClass=ssatr.tracker.VehicleConsumer
 * Oprire: Enter. Coada rămâne legată: mesajele expiră după 60 s, iar la
 * pornire sosesc imediat pozițiile din ultimul minut.
 */
public class VehicleConsumer {

    public static void main(String[] args) throws Exception {
        String lineFilter = args.length > 0 ? args[0] : null;

        try (Connection connection = RabbitConnection.open("vehicles");
             Channel channel = connection.createChannel()) {
            // exchange-ul există deja; declarația trebuie să fie identică: fanout, nedurabil
            channel.exchangeDeclare(Config.RABBIT_EXCHANGE, "fanout");
            RabbitConnection.declareQueue(channel);
            channel.queueBind(Config.RABBIT_QUEUE, Config.RABBIT_EXCHANGE, "");

            channel.basicConsume(Config.RABBIT_QUEUE, true, (tag, message) -> {
                String json = new String(message.getBody(), StandardCharsets.UTF_8);
                try {
                    JsonObject v = JsonParser.parseString(json).getAsJsonObject();
                    String line = CtpApi.text(v, "line");
                    if (lineFilter != null && !line.equalsIgnoreCase(lineFilter)) {
                        return;
                    }
                    System.out.printf("linia %-4s vehicul %-5s spre %-25s (%.5f, %.5f) %3s km/h  %s%n",
                            line, CtpApi.text(v, "label"), CtpApi.text(v, "headsign"),
                            v.get("lat").getAsDouble(), v.get("lon").getAsDouble(),
                            CtpApi.text(v, "speed"), CtpApi.text(v, "timestamp"));
                } catch (RuntimeException e) {
                    // un mesaj stricat (sau un mesaj de test din RabbitProducer) nu oprește consumatorul
                    System.out.println("Mesaj ignorat: " + json);
                }
            }, tag -> System.out.println("Consumator anulat de broker"));

            System.out.println("Legat " + Config.RABBIT_QUEUE + " de " + Config.RABBIT_EXCHANGE
                    + (lineFilter != null ? ", doar linia " + lineFilter : "") + ". Enter pentru oprire.");
            System.in.read();
        }
    }
}
