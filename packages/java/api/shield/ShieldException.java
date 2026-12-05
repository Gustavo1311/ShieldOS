package shield;

/** Shield OS refused or could not do what the program asked. */
public final class ShieldException extends RuntimeException {
    /** Negative error number, such as -2 (does not exist) or -13 (no permission). */
    public final int code;

    ShieldException(int code, String detail) {
        super(describe(code) + (detail.isEmpty() ? "" : ": " + detail));
        this.code = code;
    }

    private static String describe(int c) {
        boolean en = Shield.english();
        switch (c) {
            case -2: return en ? "does not exist" : "não existe";
            case -13: case -1: return en ? "no permission" : "sem permissão";
            case -17: return en ? "already exists" : "já existe";
            case -27: return en ? "too big" : "grande demais";
            case -113: return en ? "blocked by the firewall. Allow it in the Terminal with: sudo fw allow <site>" : "bloqueado pelo firewall. Libere no Terminal com: sudo fw allow <site>";
            default: return (en ? "error " : "erro ") + -c;
        }
    }
}
