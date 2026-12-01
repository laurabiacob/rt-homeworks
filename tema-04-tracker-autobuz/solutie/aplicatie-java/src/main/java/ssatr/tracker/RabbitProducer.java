package ssatr.tracker;

import com.rabbitmq.client.Channel;
import com.rabbitmq.client.Connection;

import java.nio.charset.StandardCharsets;

/**
 * Test de laborator: trimite câteva mesaje în coada proprie, prin exchange-ul
 * implicit (""), unde cheia de rutare este chiar numele cozii.
 *
 * Rulare: mvn -q compile exec:java -Dexec.mainClass=ssatr.tracker.RabbitProducer -Dexec.args="10"
 */
public class RabbitProducer {

    public static void main(String[] args) throws Exception {
        int count = args.length > 0 ? Integer.parseInt(args[0]) : 10;

        try (Connection connection = RabbitConnection.open("producer");
             Channel channel = connection.createChannel()) {
            RabbitConnection.declareQueue(channel);

            for (int i = 1; i <= count; i++) {
                String msg = Config.STUDENT + ";" + System.currentTimeMillis() + ";mesaj " + i;
                channel.basicPublish("", Config.RABBIT_QUEUE, null, msg.getBytes(StandardCharsets.UTF_8));
                System.out.println("Trimis în " + Config.RABBIT_QUEUE + ": " + msg);
                Thread.sleep(1000);
            }
        }   // try-with-resources închide canalul și conexiunea
    }
}
