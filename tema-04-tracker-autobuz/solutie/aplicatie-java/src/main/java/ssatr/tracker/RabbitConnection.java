package ssatr.tracker;

import com.rabbitmq.client.Channel;
import com.rabbitmq.client.Connection;
import com.rabbitmq.client.ConnectionFactory;

import java.io.IOException;
import java.util.concurrent.TimeoutException;

/** Conexiunea la brokerul RabbitMQ al cursului, folosită de toate clasele. */
public final class RabbitConnection {

    private RabbitConnection() {
    }

    public static Connection open(String name) throws IOException, TimeoutException {
        ConnectionFactory factory = new ConnectionFactory();
        factory.setHost(Config.RABBIT_HOST);
        factory.setPort(Config.RABBIT_PORT);
        factory.setUsername(Config.rabbitUser());
        factory.setPassword(Config.rabbitPass());
        factory.setAutomaticRecoveryEnabled(true);   // se reconectează singur dacă pică rețeaua
        // numele apare în interfața de administrare RabbitMQ, la Connections
        return factory.newConnection(name + "-" + Config.STUDENT);
    }

    /**
     * Verifică faptul că există coada proprie, creată manual în interfața RabbitMQ.
     * Declarația pasivă nu compară parametrii (durabilă sau nu), deci nu poate da
     * PRECONDITION_FAILED; dacă lipsește coada, brokerul răspunde NOT_FOUND.
     */
    public static void declareQueue(Channel channel) throws IOException {
        channel.queueDeclarePassive(Config.RABBIT_QUEUE);
    }
}
