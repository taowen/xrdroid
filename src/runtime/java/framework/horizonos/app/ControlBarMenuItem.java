package horizonos.app;

/** No-op Horizon OS ControlBar menu item shim. */
public class ControlBarMenuItem {
    private final int itemId;
    private boolean checkable;
    private boolean checked;

    public ControlBarMenuItem(int itemId) {
        this.itemId = itemId;
    }

    public int getItemId() {
        return itemId;
    }

    public boolean isCheckable() {
        return checkable;
    }

    public boolean isChecked() {
        return checked;
    }

    public ControlBarMenuItem setCheckable(boolean checkable) {
        this.checkable = checkable;
        return this;
    }

    public ControlBarMenuItem setChecked(boolean checked) {
        this.checked = checked;
        return this;
    }

    public ControlBarMenuItem setEnabled(boolean enabled) {
        return this;
    }

    public ControlBarMenuItem setSystemIcon(int icon) {
        return this;
    }

    public ControlBarMenuItem setTitle(CharSequence title) {
        return this;
    }

    public ControlBarMenuItem setVisible(boolean visible) {
        return this;
    }
}
