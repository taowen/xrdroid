package horizonos.app;

/** No-op Horizon OS ControlBar menu shim. */
public class ControlBarMenu {
    public ControlBarMenu() {}

    public ControlBarMenuItem add(int groupId, int itemId, int order, CharSequence title) {
        return new ControlBarMenuItem(itemId);
    }

    public void clear() {}
}
