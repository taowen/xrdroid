package horizonos.app;

/** No-op Horizon OS ControlBar shim. */
public class ControlBar {
    private final ControlBarMenu menu = new ControlBarMenu();
    private int displayOptions;
    private String title;

    public ControlBar() {}

    public int getDisplayOptions() {
        return displayOptions;
    }

    public void setDisplayOptions(int options) {
        this.displayOptions = options;
    }

    public ControlBarMenu getMenu() {
        return menu;
    }

    public String getTitle() {
        return title;
    }

    public void setTitle(String title) {
        this.title = title;
    }
}
