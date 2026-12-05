import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.lang.reflect.Constructor;
import java.lang.reflect.Executable;
import java.lang.reflect.Field;
import java.lang.reflect.GenericArrayType;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.lang.reflect.ParameterizedType;
import java.lang.reflect.Type;
import java.lang.reflect.TypeVariable;
import java.lang.reflect.WildcardType;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Describes the Java classes of the running system as .class files without code.
 * The compiler reads them to know what exists, so no library has to come in the package.
 */
final class Stubs {
    private final ByteArrayOutputStream poolBytes = new ByteArrayOutputStream();
    private final DataOutputStream pool = new DataOutputStream(poolBytes);
    private final Map<String, Integer> index = new HashMap<>();
    private int count = 1;

    private Stubs() {}

    static byte[] of(Class<?> c) throws IOException { return new Stubs().write(c); }

    // ---------- constants ----------

    private int utf(String s) throws IOException {
        Integer i = index.get("u" + s);
        if (i != null) return i;
        pool.writeByte(1);
        pool.writeUTF(s);
        index.put("u" + s, count);
        return count++;
    }

    private int type(Class<?> c) throws IOException {
        String n = c.getName().replace('.', '/');
        Integer i = index.get("c" + n);
        if (i != null) return i;
        int u = utf(n);
        pool.writeByte(7);
        pool.writeShort(u);
        index.put("c" + n, count);
        return count++;
    }

    private int constant(Object v) throws IOException {
        int u = v instanceof String ? utf((String) v) : 0, at;
        if (v instanceof String) {
            pool.writeByte(8);
            pool.writeShort(u);
        } else if (v instanceof Long) {
            pool.writeByte(5);
            pool.writeLong((Long) v);
        } else if (v instanceof Double) {
            pool.writeByte(6);
            pool.writeDouble((Double) v);
        } else if (v instanceof Float) {
            pool.writeByte(4);
            pool.writeFloat((Float) v);
        } else {
            pool.writeByte(3);
            pool.writeInt(v instanceof Character ? (Character) v : v instanceof Boolean ? ((Boolean) v ? 1 : 0) : ((Number) v).intValue());
        }
        at = count;
        count += v instanceof Long || v instanceof Double ? 2 : 1;
        return at;
    }

    // ---------- types ----------

    private static String descriptor(Class<?> c) {
        if (c.isArray()) return c.getName().replace('.', '/');
        if (!c.isPrimitive()) return "L" + c.getName().replace('.', '/') + ";";
        return c == void.class ? "V" : c == int.class ? "I" : c == long.class ? "J" : c == boolean.class ? "Z" : c == byte.class ? "B"
                : c == char.class ? "C" : c == short.class ? "S" : c == float.class ? "F" : "D";
    }

    private static String descriptor(Executable e) {
        StringBuilder b = new StringBuilder("(");
        for (Class<?> p : e.getParameterTypes()) b.append(descriptor(p));
        return b.append(")").append(e instanceof Method ? descriptor(((Method) e).getReturnType()) : "V").toString();
    }

    private static String signature(Type t) {
        if (t instanceof Class) return descriptor((Class<?>) t);
        if (t instanceof TypeVariable) return "T" + ((TypeVariable<?>) t).getName() + ";";
        if (t instanceof GenericArrayType) return "[" + signature(((GenericArrayType) t).getGenericComponentType());
        if (t instanceof WildcardType) {
            WildcardType w = (WildcardType) t;
            if (w.getLowerBounds().length > 0) return "-" + signature(w.getLowerBounds()[0]);
            return w.getUpperBounds().length == 0 || w.getUpperBounds()[0] == Object.class ? "*" : "+" + signature(w.getUpperBounds()[0]);
        }
        ParameterizedType p = (ParameterizedType) t;
        Class<?> raw = (Class<?>) p.getRawType();
        String s = descriptor(raw);
        if (p.getOwnerType() instanceof ParameterizedType) {
            String owner = signature(p.getOwnerType());
            s = owner.substring(0, owner.length() - 1) + "." + raw.getSimpleName() + ";";
        }
        StringBuilder b = new StringBuilder(s.substring(0, s.length() - 1));
        if (p.getActualTypeArguments().length > 0) {
            b.append("<");
            for (Type a : p.getActualTypeArguments()) b.append(signature(a));
            b.append(">");
        }
        return b.append(";").toString();
    }

    private static String variables(TypeVariable<?>[] v) {
        if (v.length == 0) return "";
        StringBuilder b = new StringBuilder("<");
        for (TypeVariable<?> x : v) {
            b.append(x.getName());
            boolean first = true;
            for (Type t : x.getBounds()) {
                Class<?> raw = t instanceof Class ? (Class<?>) t : t instanceof ParameterizedType ? (Class<?>) ((ParameterizedType) t).getRawType() : null;
                b.append(first && raw != null && raw.isInterface() ? "::" : ":").append(signature(t));
                first = false;
            }
            if (first) b.append(":Ljava/lang/Object;");
        }
        return b.append(">").toString();
    }

    private static String signature(Executable e) {
        Type[] p = e.getGenericParameterTypes();
        if (p.length != e.getParameterTypes().length) return descriptor(e);  // hidden parameters of inner classes
        StringBuilder b = new StringBuilder(variables(e.getTypeParameters())).append("(");
        for (Type t : p) b.append(signature(t));
        b.append(")").append(e instanceof Method ? signature(((Method) e).getGenericReturnType()) : "V");
        return b.toString();
    }

    // ---------- file ----------

    private interface Body { void write(DataOutputStream o) throws IOException; }

    private final class Attributes {
        private final ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        private int n;

        void add(String name, Body body) throws IOException {
            ByteArrayOutputStream b = new ByteArrayOutputStream();
            body.write(new DataOutputStream(b));
            DataOutputStream o = new DataOutputStream(bytes);
            o.writeShort(utf(name));
            o.writeInt(b.size());
            b.writeTo(o);
            n++;
        }

        void signature(String s, String plain) throws IOException {
            if (!s.equals(plain)) add("Signature", o -> o.writeShort(utf(s)));
        }

        void writeTo(DataOutputStream o) throws IOException {
            o.writeShort(n);
            bytes.writeTo(o);
        }
    }

    private static boolean visible(int m) { return (m & (Modifier.PUBLIC | Modifier.PROTECTED)) != 0; }

    private void defaultValue(DataOutputStream o, Object v) throws IOException {
        if (v instanceof String || v instanceof Number || v instanceof Boolean || v instanceof Character) {
            o.writeByte(v instanceof String ? 's' : v instanceof Boolean ? 'Z' : v instanceof Character ? 'C' : v instanceof Long ? 'J' : v instanceof Double ? 'D' : v instanceof Float ? 'F' : 'I');
            o.writeShort(v instanceof String ? utf((String) v) : constant(v));
        } else if (v instanceof Enum) {
            o.writeByte('e');
            o.writeShort(utf(descriptor(((Enum<?>) v).getDeclaringClass())));
            o.writeShort(utf(((Enum<?>) v).name()));
        } else {  // only having a default matters
            o.writeByte('[');
            o.writeShort(0);
        }
    }

    private void method(DataOutputStream o, Executable e, String name) throws IOException {
        int m = e.getModifiers() & (Modifier.PUBLIC | Modifier.PROTECTED | Modifier.STATIC | Modifier.FINAL | Modifier.ABSTRACT);
        o.writeShort(m | (e.isVarArgs() ? 0x80 : 0));
        o.writeShort(utf(name));
        o.writeShort(utf(descriptor(e)));
        Attributes a = new Attributes();
        a.signature(signature(e), descriptor(e));
        Class<?>[] ex = e.getExceptionTypes();
        if (ex.length > 0) a.add("Exceptions", x -> {
            x.writeShort(ex.length);
            for (Class<?> c : ex) x.writeShort(type(c));
        });
        Object def = e instanceof Method ? ((Method) e).getDefaultValue() : null;
        if (def != null) a.add("AnnotationDefault", x -> defaultValue(x, def));
        a.writeTo(o);
    }

    private byte[] write(Class<?> c) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        DataOutputStream o = new DataOutputStream(bytes);
        int flags = c.getModifiers() & (Modifier.PUBLIC | Modifier.FINAL | Modifier.INTERFACE | Modifier.ABSTRACT | 0x2000 | 0x4000);
        if (!c.isInterface()) flags |= 0x20;
        if ((c.getModifiers() & Modifier.PROTECTED) != 0) flags |= Modifier.PUBLIC;
        o.writeShort(flags);
        o.writeShort(type(c));
        o.writeShort(c.isInterface() ? type(Object.class) : c.getSuperclass() == null ? 0 : type(c.getSuperclass()));
        o.writeShort(c.getInterfaces().length);
        for (Class<?> i : c.getInterfaces()) o.writeShort(type(i));

        List<Field> fields = new ArrayList<>();
        for (Field f : c.getDeclaredFields()) if (visible(f.getModifiers()) && !f.isSynthetic()) fields.add(f);
        o.writeShort(fields.size());
        for (Field f : fields) {
            int m = f.getModifiers();
            o.writeShort(m & 0x40df);
            o.writeShort(utf(f.getName()));
            o.writeShort(utf(descriptor(f.getType())));
            Attributes a = new Attributes();
            a.signature(signature(f.getGenericType()), descriptor(f.getType()));
            if (Modifier.isStatic(m) && Modifier.isFinal(m) && Modifier.isPublic(m) && Modifier.isPublic(c.getModifiers()) && (f.getType().isPrimitive() || f.getType() == String.class)) {
                Object v = null;
                try {
                    v = f.get(null);
                } catch (IllegalAccessException | LinkageError e) {
                    // not a constant for other programs
                }
                Object k = v;
                if (k != null) a.add("ConstantValue", x -> x.writeShort(constant(k)));
            }
            a.writeTo(o);
        }

        List<Method> methods = new ArrayList<>();
        for (Method m : c.getDeclaredMethods()) if (visible(m.getModifiers()) && !m.isSynthetic()) methods.add(m);
        List<Constructor<?>> makers = new ArrayList<>();
        for (Constructor<?> k : c.getDeclaredConstructors()) if (visible(k.getModifiers()) && !k.isSynthetic()) makers.add(k);
        o.writeShort(methods.size() + makers.size());
        for (Constructor<?> k : makers) method(o, k, "<init>");
        for (Method m : methods) method(o, m, m.getName());

        Attributes a = new Attributes();
        StringBuilder plain = new StringBuilder(descriptor(c.getSuperclass() == null ? Object.class : c.getSuperclass()));
        StringBuilder full = new StringBuilder(variables(c.getTypeParameters())).append(signature(c.getGenericSuperclass() == null ? Object.class : c.getGenericSuperclass()));
        for (Class<?> i : c.getInterfaces()) plain.append(descriptor(i));
        for (Type i : c.getGenericInterfaces()) full.append(signature(i));
        a.signature(full.toString(), plain.toString());
        List<Class<?>> inner = new ArrayList<>();
        for (Class<?> x = c; x != null && x.getDeclaringClass() != null; x = x.getDeclaringClass()) inner.add(0, x);
        for (Class<?> x : c.getDeclaredClasses()) if (visible(x.getModifiers())) inner.add(x);
        if (!inner.isEmpty()) a.add("InnerClasses", x -> {
            x.writeShort(inner.size());
            for (Class<?> k : inner) {
                x.writeShort(type(k));
                x.writeShort(type(k.getDeclaringClass()));
                x.writeShort(utf(k.getSimpleName()));
                x.writeShort(k.getModifiers() & 0x761f);
            }
        });
        a.writeTo(o);

        ByteArrayOutputStream file = new ByteArrayOutputStream();
        DataOutputStream f = new DataOutputStream(file);
        f.writeInt(0xCAFEBABE);
        f.writeInt(52);
        f.writeShort(count);
        poolBytes.writeTo(f);
        bytes.writeTo(f);
        return file.toByteArray();
    }
}
