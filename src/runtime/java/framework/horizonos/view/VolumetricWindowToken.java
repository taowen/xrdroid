package horizonos.view;

import android.os.Parcel;
import android.os.Parcelable;

/** Minimal Parcelable token contract for Horizon OS volumetric windows. */
public final class VolumetricWindowToken implements Parcelable {
    public static final Parcelable.Creator<VolumetricWindowToken> CREATOR =
            new Parcelable.Creator<VolumetricWindowToken>() {
                @Override
                public VolumetricWindowToken createFromParcel(Parcel in) {
                    return new VolumetricWindowToken();
                }

                @Override
                public VolumetricWindowToken[] newArray(int size) {
                    return new VolumetricWindowToken[size];
                }
            };

    public VolumetricWindowToken() {}

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel dest, int flags) {}

    @Override
    public String toString() {
        return "VolumetricWindowToken{}";
    }
}
