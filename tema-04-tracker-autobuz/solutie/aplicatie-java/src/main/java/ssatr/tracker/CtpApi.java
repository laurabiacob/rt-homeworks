package ssatr.tracker;

import com.google.gson.JsonArray;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;

import java.io.IOException;
import java.net.URI;
import java.net.http.HttpClient;
import java.net.http.HttpRequest;
import java.net.http.HttpResponse;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;

/**
 * Client pentru API-ul REST al aplicației CTP Cluj live. Datele de aici (linii,
 * trasee, stații) sunt statice: se citesc o singură dată, la pornire.
 */
public class CtpApi {

    /** O linie din /api/lines; route_id este identificatorul unic, line doar eticheta. */
    public record Line(int routeId, String line, String name, String type) {
    }

    public record Stop(int id, String name, double lat, double lon) {
    }

    /** Un sens al unei linii: traseul (lat, lon) și stațiile în ordinea parcurgerii. */
    public record Direction(String tripId, int directionId, String headsign,
                            List<double[]> shape, List<Stop> stops) {
    }

    private final HttpClient http = HttpClient.newBuilder()
            .connectTimeout(Duration.ofSeconds(10))
            .build();
    private final String apiKey;

    public CtpApi(String apiKey) {
        this.apiKey = apiKey;
    }

    /** Toate liniile (GET /api/lines). */
    public List<Line> lines() throws IOException, InterruptedException {
        JsonObject root = get("/api/lines");
        List<Line> result = new ArrayList<>();
        for (JsonElement e : root.getAsJsonArray("lines")) {
            JsonObject o = e.getAsJsonObject();
            result.add(new Line(o.get("route_id").getAsInt(), text(o, "line"),
                    text(o, "name"), text(o, "type")));
        }
        return result;
    }

    /** Sensurile unei linii, cu traseu și stații (GET /api/line?route_id=N). */
    public List<Direction> directions(int routeId) throws IOException, InterruptedException {
        JsonObject root = get("/api/line?route_id=" + routeId);
        List<Direction> result = new ArrayList<>();
        for (JsonElement e : root.getAsJsonArray("directions")) {
            JsonObject d = e.getAsJsonObject();

            List<double[]> shape = new ArrayList<>();
            JsonArray points = d.has("shape") && d.get("shape").isJsonArray()
                    ? d.getAsJsonArray("shape") : new JsonArray();
            for (JsonElement p : points) {
                JsonArray ll = p.getAsJsonArray();
                shape.add(new double[]{ll.get(0).getAsDouble(), ll.get(1).getAsDouble()});
            }

            List<Stop> stops = new ArrayList<>();
            for (JsonElement s : d.getAsJsonArray("stops")) {
                JsonObject so = s.getAsJsonObject();
                stops.add(new Stop(so.get("id").getAsInt(), text(so, "name"),
                        so.get("lat").getAsDouble(), so.get("lon").getAsDouble()));
            }

            result.add(new Direction(text(d, "trip_id"), d.get("direction_id").getAsInt(),
                    text(d, "headsign"), shape, stops));
        }
        return result;
    }

    private JsonObject get(String path) throws IOException, InterruptedException {
        HttpRequest request = HttpRequest.newBuilder(URI.create(Config.API_URL + path))
                .header("X-API-Key", apiKey)
                .timeout(Duration.ofSeconds(15))
                .GET()
                .build();
        HttpResponse<String> response = http.send(request, HttpResponse.BodyHandlers.ofString());
        if (response.statusCode() != 200) {
            throw new IOException("GET " + path + " -> " + response.statusCode() + ": " + response.body());
        }
        return JsonParser.parseString(response.body()).getAsJsonObject();
    }

    /** Câmp text care poate lipsi sau fi null în datele reale. */
    static String text(JsonObject o, String field) {
        JsonElement e = o.get(field);
        return e == null || e.isJsonNull() ? "" : e.getAsString();
    }
}
