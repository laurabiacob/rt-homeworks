package ssatr.tracker;

import com.rabbitmq.client.Channel;
import com.rabbitmq.client.Connection;

import java.nio.charset.StandardCharsets;

/**
 * Test de laborator: citește mesajele din coada proprie. Mesajele trimise cât
 * timp consumatorul era oprit așteaptă în coadă și sosesc la pornire.
 *
 * Rulare: mvn -q compile exec:java -Dexec.mainClass=ssatr.tracker.RabbitConsumer
 * Oprire: Enter.
 */
public class RabbitConsumer {

    public static void main(String[] args) throws Exception {
        try (Connection connection = RabbitConnection.open("consumer");
             Channel channel = connection.createChannel()) {
            RabbitConnection.declareQueue(channel);

            // callback-ul rulează pe un fir al clientului RabbitMQ, nu pe main
            channel.basicConsume(Config.RABBIT_QUEUE, true, (tag, message) -> {
                String text = new String(message.getBody(), StandardCharsets.UTF_8);
                System.out.println("Primit din " + Config.RABBIT_QUEUE + ": " + text);
            }, tag -> System.out.println("Consumator anulat de broker"));

            System.out.println("Ascult coada " + Config.RABBIT_QUEUE + ". Enter pentru oprire.");
            System.in.read();
        }
    }
}
