package com.shield.app.ui.apps;

import android.graphics.ImageFormat;
import android.graphics.SurfaceTexture;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CameraMetadata;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.os.Build;
import android.util.Range;
import android.util.SizeF;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Objects;
import java.util.Set;

/** One lens of the phone. Android may show it as a camera, inside another camera, or only as a zoom of it. */
final class Lens {
    final String id, physical;  // physical: camera inside "id" to take the image from, or null
    final int side;
    final float zoom;  // where this lens starts in the zoom of its camera
    final CameraCharacteristics info, optics;
    private final double view;  // focal length for the size of the sensor: the larger, the closer
    private float factor;
    String label;

    private Lens(String id, String physical, float zoom, CameraCharacteristics info, CameraCharacteristics optics) {
        this.id = id;
        this.physical = physical;
        this.zoom = zoom;
        this.info = info;
        this.optics = optics;
        Integer f = info.get(CameraCharacteristics.LENS_FACING);
        side = f == null ? CameraMetadata.LENS_FACING_EXTERNAL : f;
        view = view(optics);
    }

    private static double view(CameraCharacteristics i) {
        float[] f = i.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS);
        SizeF s = i.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE);
        return f == null || f.length == 0 || s == null || s.getWidth() <= 0 ? 0 : f[0] / Math.hypot(s.getWidth(), s.getHeight());
    }

    private static boolean takesPhotos(CameraCharacteristics i) {
        StreamConfigurationMap m = i.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
        int[] can = i.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES);
        boolean normal = false;  // others only measure depth or unlock the phone
        if (can != null) for (int k : can) normal |= k == CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE;
        if (!normal || m == null) return false;
        android.util.Size[] jpeg = m.getOutputSizes(ImageFormat.JPEG), live = m.getOutputSizes(SurfaceTexture.class);
        return jpeg != null && jpeg.length > 0 && live != null && live.length > 0;
    }

    private static CameraCharacteristics look(CameraManager m, String id) {
        try {
            CameraCharacteristics i = m.getCameraCharacteristics(id);
            return takesPhotos(i) ? i : null;
        } catch (CameraAccessException | RuntimeException e) {
            return null;  // there is no such camera, or the maker does not let apps see it
        }
    }

    private static boolean repeated(List<Lens> all, Lens n) {
        for (Lens l : all) if (l.side == n.side && (n.view == 0 || Math.abs(l.view / n.view - 1) < 0.08)) return true;
        return false;
    }

    private static Range<Float> zooms(CameraCharacteristics i) {
        return Build.VERSION.SDK_INT >= 30 ? i.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE) : null;
    }

    static List<Lens> all(CameraManager m) throws CameraAccessException {
        List<String> ids = Arrays.asList(m.getCameraIdList());
        List<Lens> all = new ArrayList<>();
        Set<String> inside = new LinkedHashSet<>();
        for (String id : ids) {
            CameraCharacteristics i = look(m, id);
            if (i != null) all.add(new Lens(id, null, 1, i, i));
        }
        for (Lens l : new ArrayList<>(all)) {
            Range<Float> z = zooms(l.info);
            for (String p : Build.VERSION.SDK_INT >= 28 ? l.info.getPhysicalCameraIds() : Collections.<String>emptySet()) {
                CameraCharacteristics i = look(m, p);
                inside.add(p);
                if (i == null || ids.contains(p)) continue;
                float f = l.view > 0 ? (float) (view(i) / l.view) : 1;
                // with the zoom, Android itself moves between these lenses
                Lens n = z != null && z.contains(f) ? new Lens(l.id, null, f, l.info, i) : new Lens(l.id, p, 1, l.info, i);
                if (!repeated(all, n)) all.add(n);
            }
            boolean wide = false;
            for (Lens o : all) wide |= o.side == l.side && l.view > 0 && o.view / l.view < 0.95;
            if (z != null && z.getLower() < 0.95f && !wide) all.add(new Lens(l.id, null, z.getLower(), l.info, l.optics));
        }
        // some makers leave lenses out of the list that still open by their number
        for (int k = 0; k < 10; k++) {
            String id = String.valueOf(k);
            CameraCharacteristics i = ids.contains(id) || inside.contains(id) ? null : look(m, id);
            if (i == null) continue;
            Lens n = new Lens(id, null, 1, i, i);
            if (!repeated(all, n)) all.add(n);
        }
        for (Lens l : all) {
            Lens first = side(all, l.side).get(0);
            l.factor = l.zoom != 1 ? l.zoom : first.view > 0 && l.view > 0 ? (float) (l.view / first.view) : 1;
            String s = String.format(Locale.ROOT, "%.1f", l.factor);
            l.label = (s.endsWith(".0") ? s.substring(0, s.length() - 2) : s) + "×";
        }
        for (Lens l : all) {
            int same = 0;
            for (Lens o : all) {
                if (o == l) break;
                if (o.side == l.side && o.label.split(" ")[0].equals(l.label)) same++;
            }
            if (same > 0) l.label += " (" + (same + 1) + ")";
        }
        return all;
    }

    /** The main one first. */
    static List<Lens> side(List<Lens> all, int side) {
        List<Lens> r = new ArrayList<>();
        for (Lens l : all) if (l.side == side) r.add(l);
        return r;
    }

    /** From the widest to the closest, for the buttons. */
    static List<Lens> ordered(List<Lens> all, int side) {
        List<Lens> r = side(all, side);
        Collections.sort(r, (a, b) -> Float.compare(a.factor, b.factor));
        return r;
    }

    boolean sameCamera(Lens o) { return o != null && id.equals(o.id) && Objects.equals(physical, o.physical); }
}
