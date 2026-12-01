package ssatr.tracker;

import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;

import java.time.Duration;
import java.time.Instant;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Ține ultima poziție a fiecărui vehicul de pe linia aleasă și calculează care
 * autobuz este cel mai aproape de stația utilizatorului (dintre cele care nu au
 * trecut încă de ea).
 *
 * Fire de execuție: onMessage() este apelat de firul clientului RabbitMQ, iar
 * closest() de firul periodic al aplicației; de aceea harta este ConcurrentHashMap.
 */
public class VehicleTracker {

    /** O poziție raportată de un vehicul. */
    public record Vehicle(int id, String label, double lat, double lon,
                          double speed, Instant timestamp) {
    }

    /** Rezultatul calculului: autobuzul cel mai apropiat și cât mai are până la stație. */
    public record Approach(Vehicle vehicle, int stopsAway, int distanceM, int etaS, int ageS) {
    }

    /** Un vehicul fără mesaje de atâta timp e considerat retras din circulație. */
    static final Duration STALE = Duration.ofMinutes(3);
    /** Un vehicul mai departe de atât de orice stație a sensului nu e pe traseul ales. */
    static final double MAX_OFF_ROUTE_M = 300;
    /** Viteză medie în oraș, cu tot cu opriri (aprox. 18 km/h); sursa nu oferă estimări. */
    static final double AVG_SPEED_MPS = 5.0;

    private final TrackerApp.Selection sel;
    private final Map<Integer, Vehicle> vehicles = new ConcurrentHashMap<>();

    public VehicleTracker(TrackerApp.Selection sel) {
        this.sel = sel;
    }

    /** Un mesaj JSON din cluj.vehicles. Mesajele care nu privesc linia aleasă se ignoră. */
    public void onMessage(String json) {
        try {
            JsonObject v = JsonParser.parseString(json).getAsJsonObject();
            if (!v.has("route_id") || v.get("route_id").getAsInt() != sel.line().routeId()) {
                return;   // altă linie
            }
            // trip_id poate lipsi; dacă există și e al celuilalt sens, vehiculul nu ne interesează
            String trip = CtpApi.text(v, "trip_id");
            if (!trip.isEmpty() && !trip.equals(sel.direction().tripId())) {
                vehicles.remove(v.get("id").getAsInt());   // poate a întors la capăt
                return;
            }
            Vehicle vehicle = new Vehicle(v.get("id").getAsInt(), CtpApi.text(v, "label"),
                    v.get("lat").getAsDouble(), v.get("lon").getAsDouble(),
                    number(v, "speed"), Instant.parse(CtpApi.text(v, "timestamp")));
            // păstrăm doar poziția cea mai nouă (mesajele pot sosi și în altă ordine)
            vehicles.merge(vehicle.id(), vehicle,
                    (old, neu) -> neu.timestamp().isAfter(old.timestamp()) ? neu : old);
        } catch (RuntimeException e) {
            // date reale cu câmpuri lipsă sau stricate: mesajul se ignoră, firul continuă
            System.err.println("Mesaj ignorat: " + e.getMessage());
        }
    }

    /** Timpul de mers pe jos până la stație, în secunde. */
    public int walkSeconds() {
        return sel.walkMinutes() * 60;
    }

    /** Câte vehicule de pe sensul ales sunt cunoscute acum. */
    public int count() {
        return vehicles.size();
    }

    /** Autobuzul care ajunge primul în stația aleasă, dacă există unul. */
    public Optional<Approach> closest() {
        Instant now = Instant.now();
        vehicles.values().removeIf(v -> Duration.between(v.timestamp(), now).compareTo(STALE) > 0);

        List<CtpApi.Stop> stops = sel.direction().stops();
        Approach best = null;
        for (Vehicle v : vehicles.values()) {
            // stația cea mai apropiată de vehicul = unde se află pe traseu
            int at = -1;
            double atDist = Double.MAX_VALUE;
            for (int i = 0; i < stops.size(); i++) {
                double d = Geo.distanceM(v.lat(), v.lon(), stops.get(i).lat(), stops.get(i).lon());
                if (d < atDist) {
                    atDist = d;
                    at = i;
                }
            }
            if (atDist > MAX_OFF_ROUTE_M || at > sel.stopIndex()) {
                continue;   // nu e pe traseu sau a trecut deja de stația noastră
            }
            // distanța: până la stația „at”, apoi de la stație la stație până la a noastră
            double dist = atDist;
            for (int i = at; i < sel.stopIndex(); i++) {
                dist += Geo.distanceM(stops.get(i).lat(), stops.get(i).lon(),
                        stops.get(i + 1).lat(), stops.get(i + 1).lon());
            }
            Approach a = new Approach(v, sel.stopIndex() - at, (int) Math.round(dist),
                    (int) Math.round(dist / AVG_SPEED_MPS),
                    (int) Duration.between(v.timestamp(), now).toSeconds());
            if (best == null || a.distanceM() < best.distanceM()) {
                best = a;
            }
        }
        return Optional.ofNullable(best);
    }

    private static double number(JsonObject o, String field) {
        JsonElement e = o.get(field);
        return e == null || e.isJsonNull() ? 0 : e.getAsDouble();
    }
}
