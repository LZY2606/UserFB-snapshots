import java.io.*;
import java.nio.file.*;
import java.util.*;

import javax.tools.*;

/**
 * Writes benign class-file data only. Neither defines classes nor invokes bootstraps.
 * <p/>
 * The raw-byte classes exercise CONSTANT_Dynamic_info and invokedynamic shape directly; the
 * ordinary lambda control class is produced through the in-process Java compiler so that a real
 * LambdaMetafactory call site is available as a non-condy reference.  Only the Java standard
 * library is used.
 */
public final class SyntheticCondy {
    private final List<byte[]> entries = new ArrayList<byte[]>();
    private final List<int[]> bootstraps = new ArrayList<int[]>();
    private final List<byte[]> methods = new ArrayList<byte[]>();

    private int add(int tag, int... words) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        DataOutputStream out = new DataOutputStream(bytes);
        out.writeByte(tag);
        for (int word : words) out.writeShort(word);
        entries.add(bytes.toByteArray());
        return entries.size();
    }
    private int utf(String text) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        DataOutputStream out = new DataOutputStream(bytes);
        out.writeByte(1); out.writeUTF(text); entries.add(bytes.toByteArray());
        return entries.size();
    }
    private int clazz(String text) throws IOException { return add(7, utf(text)); }
    private int nt(String name, String desc) throws IOException { return add(12, utf(name), utf(desc)); }
    private int handle(int owner, String name, String desc) throws IOException {
        int ref = add(10, owner, nt(name, desc));
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        DataOutputStream out = new DataOutputStream(bytes);
        out.writeByte(15); out.writeByte(6); out.writeShort(ref);
        entries.add(bytes.toByteArray()); return entries.size();
    }
    private int dynamic(int bootstrap, String name, String desc) throws IOException {
        return add(17, bootstrap, nt(name, desc));
    }
    private int invokeDynamic(int bootstrap, String name, String desc) throws IOException {
        return add(18, bootstrap, nt(name, desc));
    }
    private int integer(int value) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        DataOutputStream out = new DataOutputStream(bytes);
        out.writeByte(3); out.writeInt(value);
        entries.add(bytes.toByteArray());
        return entries.size();
    }
    private int string(String value) throws IOException { return add(8, utf(value)); }
    private void method(String name, String desc, int stack, int locals, int... code) throws IOException {
        int n = utf(name), d = utf(desc), codeName = utf("Code");
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        DataOutputStream out = new DataOutputStream(bytes);
        out.writeShort(0x0009); out.writeShort(n); out.writeShort(d); out.writeShort(1);
        out.writeShort(codeName); out.writeInt(12 + code.length);
        out.writeShort(stack); out.writeShort(locals); out.writeInt(code.length);
        for (int op : code) out.writeByte(op);
        out.writeShort(0); out.writeShort(0); methods.add(bytes.toByteArray());
    }
    private void write(Path path, int owner, int parent) throws IOException {
        int attr = utf("BootstrapMethods");
        ByteArrayOutputStream bb = new ByteArrayOutputStream();
        DataOutputStream b = new DataOutputStream(bb);
        b.writeShort(bootstraps.size());
        for (int[] row : bootstraps) {
            b.writeShort(row[0]); b.writeShort(row.length - 1);
            for (int i = 1; i < row.length; i++) b.writeShort(row[i]);
        }
        try (DataOutputStream out = new DataOutputStream(Files.newOutputStream(path))) {
            out.writeInt(0xcafebabe); out.writeShort(0); out.writeShort(55);
            out.writeShort(entries.size() + 1);
            for (byte[] entry : entries) out.write(entry);
            out.writeShort(0x0021); out.writeShort(owner); out.writeShort(parent);
            out.writeShort(0); out.writeShort(0); out.writeShort(methods.size());
            for (byte[] m : methods) out.write(m);
            out.writeShort(1); out.writeShort(attr); out.writeInt(bb.size()); out.write(bb.toByteArray());
        }
    }

    private static final String LUT = "Ljava/lang/invoke/MethodHandles$Lookup;";
    private static final String OBJECT = "Ljava/lang/Object;";

    /*
     * Shared nested dependency graph, long identity, repeated argument position and an ordinary
     * constant control method.
     */
    private static void writeSharedGraph(Path dir) throws IOException {
        SyntheticCondy s = new SyntheticCondy();
        int owner = s.clazz("CondySample"), parent = s.clazz("java/lang/Object");
        String head = "(" + LUT + "Ljava/lang/String;Ljava/lang/Class;";
        int leaf = s.handle(owner, "leaf", head + ")" + OBJECT);
        int outer = s.handle(owner, "outer", head + "JJ)" + OBJECT);
        s.bootstraps.add(new int[]{leaf});
        int number = s.dynamic(0, "number", "J");
        s.bootstraps.add(new int[]{outer, number, number});
        int pair = s.dynamic(1, "pair", "J");
        int box = s.add(10, s.clazz("java/lang/Long"), s.nt("valueOf", "(J)Ljava/lang/Long;"));
        s.method("leaf", head + ")" + OBJECT, 2, 3, 10, 184, box >>> 8, box, 176);
        s.method("outer", head + "JJ)" + OBJECT, 4, 7, 33, 22, 5, 97, 184, box >>> 8, box, 176);
        s.method("ordinary", "()I", 1, 0, 16, 7, 172);
        s.method("number", "()J", 2, 0, 20, number >>> 8, number, 173);
        // A second method reading the same dynamic entry: both usages must share one symbol node.
        s.method("numberAgain", "()J", 2, 0, 20, number >>> 8, number, 173);
        s.method("pair", "()J", 2, 0, 20, pair >>> 8, pair, 173);
        s.write(dir.resolve("CondySample.class"), owner, parent);
        System.out.println("SYNTHETIC_CONDY number=#" + number + " pair=#" + pair + " shared-arg-slots=2");
    }

    /*
     * Descriptor derived types: long, double and array types must survive even though every
     * bootstrap declares Object.  Two indices with identical name, descriptor and bootstrap must
     * remain distinct identities.
     */
    private static void writeTypes(Path dir) throws IOException {
        SyntheticCondy s = new SyntheticCondy();
        int owner = s.clazz("CondyTypes"), parent = s.clazz("java/lang/Object");
        int gen = s.handle(owner, "gen", "(" + LUT + "Ljava/lang/String;Ljava/lang/Class;)" + OBJECT);
        s.bootstraps.add(new int[]{gen});
        int longC = s.dynamic(0, "longValue", "J");
        int doubleC = s.dynamic(0, "doubleValue", "D");
        int strArrayC = s.dynamic(0, "stringArray", "[Ljava/lang/String;");
        int intArrayC = s.dynamic(0, "intArray", "[I");
        int dupA = s.dynamic(0, "dup", "J");
        int dupB = s.dynamic(0, "dup", "J");
        s.method("gen", "(" + LUT + "Ljava/lang/String;Ljava/lang/Class;)" + OBJECT, 2, 3, 1, 176);
        s.method("longValue", "()J", 2, 0, 20, longC >>> 8, longC, 173);
        s.method("doubleValue", "()D", 2, 0, 20, doubleC >>> 8, doubleC, 175);
        s.method("stringArray", "()[Ljava/lang/String;", 1, 0, 19, strArrayC >>> 8, strArrayC, 176);
        s.method("intArray", "()[I", 1, 0, 19, intArrayC >>> 8, intArrayC, 176);
        s.method("dupA", "()J", 2, 0, 20, dupA >>> 8, dupA, 173);
        s.method("dupB", "()J", 2, 0, 20, dupB >>> 8, dupB, 173);
        s.write(dir.resolve("CondyTypes.class"), owner, parent);
        System.out.println("SYNTHETIC_CONDY_TYPES long=#" + longC + " double=#" + doubleC
                + " strArray=#" + strArrayC + " intArray=#" + intArrayC + " dupA=#" + dupA + " dupB=#" + dupB);
    }

    /*
     * Both the fixed-argument and varargs bootstrap paths carry condy symbols positionally.
     */
    private static void writeArguments(Path dir) throws IOException {
        SyntheticCondy s = new SyntheticCondy();
        int owner = s.clazz("CondyArgs"), parent = s.clazz("java/lang/Object");
        int fixedBoot = s.handle(owner, "fixedBoot",
                "(" + LUT + "Ljava/lang/String;Ljava/lang/Class;ILjava/lang/String;)" + OBJECT);
        int varargBoot = s.handle(owner, "varargBoot",
                "(" + LUT + "Ljava/lang/String;Ljava/lang/Class;[Ljava/lang/Object;)" + OBJECT);
        int answer = s.integer(42);
        int text = s.string("hi");
        s.bootstraps.add(new int[]{fixedBoot});
        // A string typed condy used as a fixed bootstrap argument.
        int stringCondy = s.dynamic(0, "textCondy", "Ljava/lang/String;");
        s.bootstraps.add(new int[]{varargBoot});
        int longCondy = s.dynamic(1, "longCondy", "J");
        s.bootstraps.add(new int[]{fixedBoot, answer, stringCondy});
        int fixedC = s.dynamic(2, "fixedConstant", "Ljava/lang/String;");
        // Three static arguments against an Object[] tail forces the varargs decomposition.
        s.bootstraps.add(new int[]{varargBoot, answer, stringCondy, longCondy});
        int varargC = s.dynamic(3, "varargConstant", "J");
        s.method("fixedBoot", "(" + LUT + "Ljava/lang/String;Ljava/lang/Class;ILjava/lang/String;)" + OBJECT,
                2, 5, 1, 176);
        s.method("varargBoot", "(" + LUT + "Ljava/lang/String;Ljava/lang/Class;[Ljava/lang/Object;)" + OBJECT,
                2, 5, 1, 176);
        s.method("fixedConstant", "()Ljava/lang/String;", 1, 0, 19, fixedC >>> 8, fixedC, 176);
        s.method("varargConstant", "()J", 2, 0, 20, varargC >>> 8, varargC, 173);
        s.write(dir.resolve("CondyArgs.class"), owner, parent);
        System.out.println("SYNTHETIC_CONDY_ARGS fixed=#" + fixedC + " vararg=#" + varargC
                + " stringArg=#" + stringCondy + " longArg=#" + longCondy);
    }

    /*
     * StringConcatFactory rewrites only succeed with real known arguments.  Condy operands and
     * condy recipe constants retain the invocation; a fully known recipe still gets rewritten.
     */
    private static void writeConcat(Path dir) throws IOException {
        SyntheticCondy s = new SyntheticCondy();
        int owner = s.clazz("CondyConcat"), parent = s.clazz("java/lang/Object");
        int gen = s.handle(owner, "gen", "(" + LUT + "Ljava/lang/String;Ljava/lang/Class;)" + OBJECT);
        int scf = s.handle(s.clazz("java/lang/invoke/StringConcatFactory"), "makeConcatWithConstants",
                "(" + LUT + "Ljava/lang/String;Ljava/lang/invoke/MethodType;Ljava/lang/String;[Ljava/lang/Object;)"
                        + "Ljava/lang/invoke/CallSite;");
        s.bootstraps.add(new int[]{gen});
        int longCondy = s.dynamic(0, "concatLong", "J");
        int recipeCondy = s.dynamic(0, "recipeText", "Ljava/lang/String;");
        int plainRecipe = s.string("\u0001");
        s.bootstraps.add(new int[]{scf, plainRecipe});
        int knownIndy = s.invokeDynamic(1, "makeConcatWithConstants", "(I)Ljava/lang/String;");
        s.bootstraps.add(new int[]{scf, plainRecipe});
        int operandIndy = s.invokeDynamic(2, "makeConcatWithConstants", "(J)Ljava/lang/String;");
        s.bootstraps.add(new int[]{scf, recipeCondy});
        int recipeIndy = s.invokeDynamic(3, "makeConcatWithConstants", "()Ljava/lang/String;");
        s.method("gen", "(" + LUT + "Ljava/lang/String;Ljava/lang/Class;)" + OBJECT, 2, 3, 1, 176);
        // Known recipe: bipush 5 then invokedynamic, expected to be sugar rewritten.
        s.method("knownConcat", "()Ljava/lang/String;", 2, 0, 16, 5, 186, knownIndy >>> 8, knownIndy, 0, 176);
        // Condy as the dynamic concatenation operand: invocation and arg order are retained.
        s.method("withCondyOperand", "()Ljava/lang/String;", 3, 0,
                20, longCondy >>> 8, longCondy, 186, operandIndy >>> 8, operandIndy, 0, 176);
        // Condy as the recipe constant: the recipe is not statically known.
        s.method("withCondyRecipe", "()Ljava/lang/String;", 2, 0,
                186, recipeIndy >>> 8, recipeIndy, 0, 176);
        s.write(dir.resolve("CondyConcat.class"), owner, parent);
        System.out.println("SYNTHETIC_CONDY_CONCAT operand=#" + longCondy + " recipe=#" + recipeCondy
                + " knownIndy=#" + knownIndy);
    }

    /*
     * Ordinary LambdaMetafactory control, produced with the platform compiler so it contains no
     * condy and must keep its normal sugared output.
     */
    private static void writeLambdaControl(Path dir) throws IOException, InterruptedException {
        // Keep the compiler workspace inside the (sandbox writable) output directory rather than
        // the platform default temporary location.
        Path work = Files.createTempDirectory(dir, "y1074-lambda");
        try {
            Path src = work.resolve("LambdaControl.java");
            Files.write(src, (
                    "import java.util.function.Supplier;\n" +
                    "public class LambdaControl {\n" +
                    "    public static String go() {\n" +
                    "        Supplier<String> supplier = () -> \"lambda-control\";\n" +
                    "        return supplier.get();\n" +
                    "    }\n" +
                    "}\n").getBytes("UTF-8"));
            JavaCompiler compiler = ToolProvider.getSystemJavaCompiler();
            int rc = compiler.run(null, null, null, "-d", work.toString(), src.toString());
            if (rc != 0) throw new IllegalStateException("JavaCompiler failed: " + rc);
            Files.copy(work.resolve("LambdaControl.class"), dir.resolve("LambdaControl.class"),
                    StandardCopyOption.REPLACE_EXISTING);
        } finally {
            deleteRecursively(work);
        }
        System.out.println("SYNTHETIC_LAMBDA_CONTROL LambdaControl.class");
    }

    private static void deleteRecursively(Path root) throws IOException {
        if (!Files.exists(root)) return;
        List<Path> all = new ArrayList<Path>();
        Files.walk(root).forEach(all::add);
        Collections.reverse(all);
        for (Path p : all) Files.deleteIfExists(p);
    }

    public static void main(String[] args) throws Exception {
        Path dir = Paths.get(args[0]); Files.createDirectories(dir);
        writeSharedGraph(dir);
        writeTypes(dir);
        writeArguments(dir);
        writeConcat(dir);
        writeKnownReduction(dir);
        writeLambdaControl(dir);
    }

    /*
     * A condy whose bootstrap is the platform ConstantBootstraps.primitiveClass with a concrete
     * String static argument.  This is the pre-existing known-bootstrap static reduction path,
     * which must keep producing a Class literal rather than an opaque symbol.
     */
    private static void writeKnownReduction(Path dir) throws IOException {
        SyntheticCondy s = new SyntheticCondy();
        int owner = s.clazz("CondyKnown"), parent = s.clazz("java/lang/Object");
        int cbs = s.clazz("java/lang/invoke/ConstantBootstraps");
        int primitiveHandle = s.handle(cbs, "primitiveClass",
                "(" + LUT + "Ljava/lang/String;Ljava/lang/Class;Ljava/lang/Class;)"
                        + "Ljava/lang/Object;");
        int typeName = s.string("int");
        s.bootstraps.add(new int[]{primitiveHandle, typeName});
        int classCondy = s.dynamic(0, "intClass", "Ljava/lang/Class;");
        s.method("intClass", "()Ljava/lang/Class;", 1, 0, 19,
                classCondy >>> 8, classCondy, 176);
        s.write(dir.resolve("CondyKnown.class"), owner, parent);
        System.out.println("SYNTHETIC_CONDY_KNOWN classCondy=#" + classCondy);
    }
}
