package horizonos.supplement.hzplatformclientcore;

/** Top-level Message type referenced by newer Horizon OS Platform client wrappers. */
public class Message {
    public final long requestId;
    public final int statusCode;
    public final int cookie;
    public final String statusMessage;
    public final String data;

    public Message(long requestId, int statusCode, int cookie, String statusMessage, String data) {
        this.requestId = requestId;
        this.statusCode = statusCode;
        this.cookie = cookie;
        this.statusMessage = statusMessage;
        this.data = data;
    }
}
