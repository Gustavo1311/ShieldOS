package com.shield.app.ui.apps;

import android.graphics.Bitmap;
import android.graphics.Matrix;
import android.media.Image;

import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;

/**
 * Night photo made by Shield OS itself, for phones without a night mode of their own: several dark frames
 * (YUV) lined up by a simple shift of the whole image, added together to take the noise away, and the
 * shadows lightened by a curve. Frames are added one by one, so only the sums stay in memory.
 */
final class NightShot {
    private static final int SMALL = 8;   // the shift is measured on an image 8 times smaller
    private static final int REACH = 4;   // up to 4 small pixels (32 real ones) in each direction

    final int width, height, frames;
    private final int[] y, u, v;          // sums: full luma, chroma at half size
    private int[] first;                  // small luma of the first frame
    private int added;

    NightShot(int width, int height, int frames) {
        this.width = width & ~1;
        this.height = height & ~1;
        this.frames = frames;
        y = new int[this.width * this.height];
        u = new int[(this.width / 2) * (this.height / 2)];
        v = new int[u.length];
    }

    int added() { return added; }

    /** Adds one frame; the caller closes the image. */
    void add(Image img) {
        Image.Plane[] p = img.getPlanes();
        ByteBuffer yb = p[0].getBuffer(), ub = p[1].getBuffer(), vb = p[2].getBuffer();
        int yr = p[0].getRowStride(), yp = p[0].getPixelStride(), cr = p[1].getRowStride(), cp = p[1].getPixelStride();
        int w = Math.min(width, img.getWidth() & ~1), h = Math.min(height, img.getHeight() & ~1);
        int[] small = small(yb, yr, yp, w, h);
        int dx = 0, dy = 0;
        if (first == null) first = small;
        else {
            int[] d = shift(first, small, w / SMALL, h / SMALL);
            dx = d[0] * SMALL;
            dy = d[1] * SMALL;
        }
        byte[] row = new byte[yr];
        for (int j = 0; j < h; j++) {
            int sj = clamp(j + dy, h);
            yb.position(sj * yr);
            yb.get(row, 0, Math.min(yr, yb.remaining()));
            int base = j * width;
            for (int i = 0; i < w; i++) y[base + i] += row[clamp(i + dx, w) * yp] & 0xFF;
        }
        int cw = w / 2, ch = h / 2, cdx = dx / 2, cdy = dy / 2;
        byte[] ur = new byte[cr], vr = new byte[cr];
        for (int j = 0; j < ch; j++) {
            int sj = clamp(j + cdy, ch);
            ub.position(sj * cr);
            ub.get(ur, 0, Math.min(cr, ub.remaining()));
            vb.position(sj * cr);
            vb.get(vr, 0, Math.min(cr, vb.remaining()));
            int base = j * (width / 2);
            for (int i = 0; i < cw; i++) {
                int si = clamp(i + cdx, cw) * cp;
                if (si < ur.length) u[base + i] += ur[si] & 0xFF;
                if (si < vr.length) v[base + i] += vr[si] & 0xFF;
            }
        }
        added++;
    }

    private static int clamp(int a, int n) { return a < 0 ? 0 : a >= n ? n - 1 : a; }

    private static int[] small(ByteBuffer b, int rowStride, int pixelStride, int w, int h) {
        int sw = w / SMALL, sh = h / SMALL;
        int[] out = new int[sw * sh];
        for (int j = 0; j < sh; j++)
            for (int i = 0; i < sw; i++) {
                int at = (j * SMALL + SMALL / 2) * rowStride + (i * SMALL + SMALL / 2) * pixelStride;
                out[j * sw + i] = at < b.limit() ? b.get(at) & 0xFF : 0;
            }
        return out;
    }

    /** Shift of b against a that matches them best, in small pixels, over the middle of the image. */
    private static int[] shift(int[] a, int[] b, int w, int h) {
        long best = Long.MAX_VALUE;
        int[] out = {0, 0};
        for (int dy = -REACH; dy <= REACH; dy++)
            for (int dx = -REACH; dx <= REACH; dx++) {
                long sad = 0;
                for (int j = REACH; j < h - REACH; j += 2)
                    for (int i = REACH; i < w - REACH; i += 2) sad += Math.abs(a[j * w + i] - b[(j + dy) * w + i + dx]);
                if (sad < best) {
                    best = sad;
                    out[0] = dx;
                    out[1] = dy;
                }
            }
        return out;
    }

    /** The photo: average of the frames, shadows lightened, turned by angle degrees, as JPEG. */
    byte[] jpeg(int angle) {
        int n = Math.max(1, added);
        int[] curve = new int[256];
        for (int i = 0; i < 256; i++) curve[i] = (int) Math.min(255, Math.round(255 * Math.pow(i / 255.0, 0.72)));
        int[] px = new int[width * height];
        int cw = width / 2;
        for (int j = 0; j < height; j++)
            for (int i = 0; i < width; i++) {
                int yy = curve[Math.min(255, y[j * width + i] / n)];
                int c = (j / 2) * cw + i / 2;
                int uu = u[c] / n - 128, vv = v[c] / n - 128;
                int r = yy + (int) (1.402f * vv), g = yy - (int) (0.344f * uu + 0.714f * vv), bl = yy + (int) (1.772f * uu);
                px[j * width + i] = 0xFF000000 | (bound(r) << 16) | (bound(g) << 8) | bound(bl);
            }
        Bitmap bmp = Bitmap.createBitmap(px, width, height, Bitmap.Config.ARGB_8888);
        px = null;
        if (angle % 360 != 0) {
            Matrix m = new Matrix();
            m.postRotate(angle);
            Bitmap turned = Bitmap.createBitmap(bmp, 0, 0, width, height, m, true);
            bmp.recycle();
            bmp = turned;
        }
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        bmp.compress(Bitmap.CompressFormat.JPEG, 95, out);
        bmp.recycle();
        return out.toByteArray();
    }

    private static int bound(int x) { return x < 0 ? 0 : x > 255 ? 255 : x; }
}
