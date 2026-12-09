// Pictures for the image decoders of Véu (test_web): each one is written by Java's ImageIO and read back by it,
// and its pixels go to NAME.rgba (width, height, then RGBA bytes) for the C++ decoders to compare against.
import java.awt.Color;
import java.awt.Graphics2D;
import java.awt.image.BufferedImage;
import java.awt.image.IndexColorModel;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.Iterator;

import javax.imageio.IIOImage;
import javax.imageio.ImageIO;
import javax.imageio.ImageWriteParam;
import javax.imageio.ImageWriter;
import javax.imageio.stream.ImageOutputStream;

public final class WebImages {
    static File dir;

    static BufferedImage scene(int w, int h, int type) {
        BufferedImage b = new BufferedImage(w, h, type);
        Graphics2D g = b.createGraphics();
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int r = x * 255 / Math.max(1, w - 1), gg = y * 255 / Math.max(1, h - 1), bl = (x ^ y) & 0xff;
                b.setRGB(x, y, (type == BufferedImage.TYPE_INT_ARGB ? ((x + y) % 7 == 0 ? 0 : 200 + (x % 56)) << 24 : 0xff << 24) | r << 16 | gg << 8 | bl);
            }
        g.setColor(Color.RED);
        g.fillRect(w / 4, h / 4, w / 2, h / 2);
        g.setColor(Color.BLUE);
        g.fillOval(w / 3, h / 3, w / 3, h / 3);
        g.dispose();
        return b;
    }

    static void save(String name, String format, BufferedImage img, boolean progressive, float quality) throws IOException {
        File f = new File(dir, name);
        Iterator<ImageWriter> it = ImageIO.getImageWritersByFormatName(format);
        ImageWriter w = it.next();
        ImageWriteParam p = w.getDefaultWriteParam();
        if (progressive && p.canWriteProgressive()) p.setProgressiveMode(ImageWriteParam.MODE_DEFAULT);
        if (quality > 0) {
            p.setCompressionMode(ImageWriteParam.MODE_EXPLICIT);
            p.setCompressionQuality(quality);
        }
        f.delete();
        try (ImageOutputStream o = ImageIO.createImageOutputStream(f)) {
            w.setOutput(o);
            w.write(null, new IIOImage(img, null, null), p);
        }
        w.dispose();
        BufferedImage back = ImageIO.read(f);
        try (DataOutputStream o = new DataOutputStream(new FileOutputStream(new File(dir, name + ".rgba")))) {
            o.writeInt(back.getWidth());
            o.writeInt(back.getHeight());
            // gray pictures: the stored values (getRGB would convert them from linear gray)
            boolean gray = back.getType() == BufferedImage.TYPE_BYTE_GRAY || back.getType() == BufferedImage.TYPE_USHORT_GRAY;
            int bits = back.getColorModel().getComponentSize(0);
            for (int y = 0; y < back.getHeight(); y++)
                for (int x = 0; x < back.getWidth(); x++) {
                    if (gray) {
                        int v = back.getRaster().getSample(x, y, 0) >> (bits - 8);
                        o.write(v);
                        o.write(v);
                        o.write(v);
                        o.write(255);
                        continue;
                    }
                    int c = back.getRGB(x, y);
                    o.write(c >> 16 & 0xff);
                    o.write(c >> 8 & 0xff);
                    o.write(c & 0xff);
                    o.write(back.getColorModel().hasAlpha() ? c >>> 24 : 255);
                }
        }
    }

    public static void main(String[] a) throws IOException {
        dir = new File(a[0]);
        dir.mkdirs();
        save("rgb.png", "png", scene(37, 23, BufferedImage.TYPE_INT_RGB), false, 0);
        save("rgba.png", "png", scene(40, 30, BufferedImage.TYPE_INT_ARGB), false, 0);
        save("gray.png", "png", scene(33, 17, BufferedImage.TYPE_BYTE_GRAY), false, 0);
        save("gray16.png", "png", scene(20, 20, BufferedImage.TYPE_USHORT_GRAY), false, 0);
        save("interlaced.png", "png", scene(41, 29, BufferedImage.TYPE_INT_ARGB), true, 0);
        byte[] r = new byte[4], g = new byte[4], b = new byte[4];
        for (int i = 0; i < 4; i++) {
            r[i] = (byte) (i * 80);
            g[i] = (byte) (255 - i * 60);
            b[i] = (byte) (i * 30);
        }
        save("palette2.png", "png", scene(19, 11, BufferedImage.TYPE_BYTE_BINARY), false, 0);
        BufferedImage pal = new BufferedImage(25, 9, BufferedImage.TYPE_BYTE_BINARY, new IndexColorModel(2, 4, r, g, b));
        for (int y = 0; y < 9; y++)
            for (int x = 0; x < 25; x++) pal.getRaster().setSample(x, y, 0, (x + y) % 4);
        save("palette4.png", "png", pal, false, 0);
        save("indexed.png", "png", scene(30, 30, BufferedImage.TYPE_BYTE_INDEXED), false, 0);
        save("baseline.jpg", "jpeg", scene(61, 45, BufferedImage.TYPE_INT_RGB), false, 0.9f);
        save("progressive.jpg", "jpeg", scene(70, 52, BufferedImage.TYPE_INT_RGB), true, 0.85f);
        save("gray.jpg", "jpeg", scene(33, 27, BufferedImage.TYPE_BYTE_GRAY), false, 0.9f);
        save("grayprog.jpg", "jpeg", scene(48, 40, BufferedImage.TYPE_BYTE_GRAY), true, 0.9f);
        save("picture.gif", "gif", scene(45, 31, BufferedImage.TYPE_BYTE_INDEXED), false, 0);
        save("interlaced.gif", "gif", scene(23, 19, BufferedImage.TYPE_BYTE_INDEXED), true, 0);
    }
}
