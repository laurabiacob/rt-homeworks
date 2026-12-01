package ssatr.tracker;

import java.nio.charset.StandardCharsets;
import java.util.concurrent.BlockingQueue;

import org.eclipse.paho.client.mqttv3.MqttClient;
import org.eclipse.paho.client.mqttv3.MqttConnectOptions;
import org.eclipse.paho.client.mqttv3.MqttException;
import org.eclipse.paho.client.mqttv3.MqttMessage;
import org.eclipse.paho.client.mqttv3.persist.MemoryPersistence;

/**
 * Conexiunea la brokerul MQTT, după modelul clasei din tema 01: mesajele
 * primite nu se prelucrează pe firul bibliotecii Paho, ci se pun într-o coadă.
 */
public class MqttConnection {

    private final MqttClient client;

    public MqttConnection(String clientName) throws MqttException {
        // ID-ul clientului trebuie să fie unic pe broker
        String clientId = clientName + "-" + System.currentTimeMillis();
        client = new MqttClient(Config.MQTT_BROKER, clientId, new MemoryPersistence());
    }

    public void connect() throws MqttException {
        MqttConnectOptions options = new MqttConnectOptions();
        options.setCleanSession(true);
        options.setAutomaticReconnect(true);
        client.connect(options);
        System.out.println("Conectat la " + Config.MQTT_BROKER);
    }

    /** Publică un mesaj text (QoS 1). */
    public void publish(String topic, String text) {
        try {
            MqttMessage message = new MqttMessage(text.getBytes(StandardCharsets.UTF_8));
            message.setQos(1);
            client.publish(topic, message);
        } catch (MqttException e) {
            System.out.println("Eroare la publicare pe " + topic + ": " + e.getMessage());
        }
    }

    /** Se abonează la un topic; textul fiecărui mesaj primit este pus în coada inbox. */
    public void subscribe(String topicFilter, BlockingQueue<String> inbox) throws MqttException {
        client.subscribe(topicFilter, 1,
                (topic, message) -> inbox.put(new String(message.getPayload(), StandardCharsets.UTF_8)));
        System.out.println("Abonat la " + topicFilter);
    }

    public void disconnect() throws MqttException {
        client.disconnect();
        client.close();
    }
}
