import com.android.tools.r8.ByteDataView;
import com.android.tools.r8.CompilationMode;
import com.android.tools.r8.D8;
import com.android.tools.r8.D8Command;
import com.android.tools.r8.Diagnostic;
import com.android.tools.r8.DiagnosticsHandler;
import com.android.tools.r8.DexIndexedConsumer;
import com.android.tools.r8.origin.Origin;

import java.util.Collection;
import java.util.Set;

/** Turns .class files into the format Android runs. */
final class Dex {
    private Dex() {}

    static byte[] of(Collection<byte[]> classes) throws Exception {
        byte[][] out = new byte[1][];
        D8Command.Builder b = D8Command.builder(new DiagnosticsHandler() {
            @Override public void warning(Diagnostic d) {}
            @Override public void info(Diagnostic d) {}
        }).setMinApiLevel(26).setMode(CompilationMode.RELEASE);
        for (byte[] c : classes) b.addClassProgramData(c, Origin.unknown());
        b.setProgramConsumer(new DexIndexedConsumer.ForwardingConsumer(null) {
            @Override
            public void accept(int i, ByteDataView d, Set<String> names, DiagnosticsHandler h) { out[0] = d.copyByteData(); }
        });
        D8.run(b.build());
        return out[0];
    }
}
