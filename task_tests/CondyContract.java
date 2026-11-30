import org.benf.cfr.reader.bytecode.analysis.parse.Expression;
import org.benf.cfr.reader.bytecode.analysis.parse.expression.DynamicConstExpression;
import org.benf.cfr.reader.bytecode.analysis.parse.rewriters.CloneHelper;
import org.benf.cfr.reader.bytecode.analysis.parse.utils.DefaultEquivalenceConstraint;
import org.benf.cfr.reader.bytecode.analysis.types.JavaTypeInstance;
import org.benf.cfr.reader.bytecode.analysis.types.RawJavaType;
import org.benf.cfr.reader.entities.ClassFile;
import org.benf.cfr.reader.entities.Method;
import org.benf.cfr.reader.entities.condy.DynamicConstantRegistry;
import org.benf.cfr.reader.entities.condy.DynamicConstantSymbol;

import java.nio.file.Path;
import java.util.List;

/**
 * Regression contract for the typed representation of CONSTANT_Dynamic_info.
 * <p/>
 * Every assertion goes through production types and the production Main / CfrDriver entry points.
 * No target class is loaded by a class loader, no bootstrap is executed, and no value is invented.
 */
public final class CondyContract {

    private CondyContract() {
    }

    /*
     * Identity and graph shape: owning class + raw constant pool index, shared nested dependency
     * graph with repeated positions kept, distinct indices never merged, no subtree duplication.
     */
    public static void graph(Path inputs) {
        ClassFile sample = CondyHarness.loadAnalyzed(inputs.resolve("CondySample.class"));
        DynamicConstantRegistry registry = sample.getDynamicConstantRegistry();
        List<DynamicConstantSymbol> symbols = registry.getSymbolsInIndexOrder();
        Contract.check(symbols.size() == 2, "CondySample declares two dynamic constants");

        DynamicConstantSymbol number = symbols.get(0);
        DynamicConstantSymbol pair = symbols.get(1);
        Contract.check(number.getIndex() < pair.getIndex(), "registry lists symbols in raw index order");
        Contract.check(number.getName().equals("number") && pair.getName().equals("pair"),
                "symbol names come from NameAndType");

        // The nested dependency graph: pair takes the same child constant at both argument slots.
        List<DynamicConstantRegistry.Argument> pairArgs = registry.getStaticArguments(pair);
        Contract.check(pairArgs.size() == 2, "pair has two ordered static arguments");
        Contract.check(pairArgs.get(0).isNestedDynamicConstant()
                        && pairArgs.get(1).isNestedDynamicConstant(),
                "both pair arguments are nested condy references");
        Contract.check(pairArgs.get(0).getPosition() == 0 && pairArgs.get(1).getPosition() == 1,
                "argument positions are ordered");
        DynamicConstantSymbol child0 = pairArgs.get(0).getNestedSymbol();
        DynamicConstantSymbol child1 = pairArgs.get(1).getNestedSymbol();
        Contract.check(child0 == number && child1 == number,
                "both slots point back to the same shared child symbol, not copied subtrees");

        // The leaf symbol has no static arguments.
        Contract.check(registry.getStaticArguments(number).isEmpty(),
                "leaf constant has no static arguments");

        // One constant read from two methods still resolves to one symbol node.
        Method numberMethod = CondyHarness.method(sample, "number");
        Method numberAgainMethod = CondyHarness.method(sample, "numberAgain");
        DynamicConstExpression firstUse = CondyHarness.singleReturnSymbol(numberMethod);
        DynamicConstExpression secondUse = CondyHarness.singleReturnSymbol(numberAgainMethod);
        Contract.check(firstUse.getSymbol() == number, "first read binds the registry symbol");
        Contract.check(secondUse.getSymbol() == number, "second read binds the same registry symbol");
        Contract.check(firstUse.getSymbol() == secondUse.getSymbol(),
                "repeated reads across methods share one identity");
        Contract.check(CondyHarness.isReturningSymbol(numberMethod)
                        && CondyHarness.isReturningSymbol(numberAgainMethod),
                "both reads remain explicit symbol references in production output");

        // Symbols survive a production rewriter pass (local variable propagation / output).
        List<DynamicConstExpression> afterPass = CondyHarness.collectAfterRewriterPass(numberMethod);
        Contract.check(afterPass.size() == 1 && afterPass.get(0).getSymbol() == number,
                "symbol identity survives expression rewriter passes");

        // Distinct indices with identical name, descriptor and bootstrap are not merged.
        ClassFile types = CondyHarness.loadAnalyzed(inputs.resolve("CondyTypes.class"));
        DynamicConstantRegistry typeRegistry = types.getDynamicConstantRegistry();
        DynamicConstantSymbol dupA = null;
        DynamicConstantSymbol dupB = null;
        for (DynamicConstantSymbol symbol : typeRegistry.getSymbolsInIndexOrder()) {
            if (symbol.getName().equals("dup")) {
                if (dupA == null) dupA = symbol;
                else dupB = symbol;
            }
        }
        Contract.check(dupA != null && dupB != null, "two dup constants are present");
        Contract.check(dupA.getIndex() != dupB.getIndex(), "dup constants have distinct raw indices");
        Contract.check(dupA.getDescriptor().equals(dupB.getDescriptor())
                        && dupA.getBootstrapMemberName().equals(dupB.getBootstrapMemberName()),
                "dup constants intentionally share name/descriptor/bootstrap");
        Contract.check(!dupA.equals(dupB), "distinct indices are not equal symbols");

        DynamicConstExpression dupAExpr = CondyHarness.singleReturnSymbol(CondyHarness.method(types, "dupA"));
        DynamicConstExpression dupBExpr = CondyHarness.singleReturnSymbol(CondyHarness.method(types, "dupB"));
        Contract.check(!dupAExpr.equals(dupBExpr), "expressions for distinct indices compare unequal");
        Contract.check(!dupAExpr.equivalentUnder(dupBExpr, DefaultEquivalenceConstraint.INSTANCE),
                "expressions for distinct indices are not equivalent");
        Contract.check(dupAExpr.equivalentUnder(
                        CondyHarness.singleReturnSymbol(CondyHarness.method(types, "dupA")),
                        DefaultEquivalenceConstraint.INSTANCE),
                "references to the same index are equivalent");

        // Cloning preserves identity and does not duplicate the shared graph.
        Expression cloned = firstUse.deepClone(new CloneHelper());
        Contract.check(cloned instanceof DynamicConstExpression
                        && ((DynamicConstExpression) cloned).getSymbol() == number,
                "deep clone keeps the same symbol identity");
    }

    /*
     * Descriptor derived types, including primitives and arrays, survive cloning, equivalence and
     * propagation even though every bootstrap declares an Object return type.
     */
    public static void types(Path inputs) {
        ClassFile types = CondyHarness.loadAnalyzed(inputs.resolve("CondyTypes.class"));

        assertTyped(types, "longValue", RawJavaType.LONG.getRawName(), 0, false);
        assertTyped(types, "doubleValue", RawJavaType.DOUBLE.getRawName(), 0, false);
        assertTyped(types, "stringArray", "java.lang.String[]", 1, true);
        assertTyped(types, "intArray", "int[]", 1, true);

        DynamicConstExpression longExpr = CondyHarness.singleReturnSymbol(CondyHarness.method(types, "longValue"));
        JavaTypeInstance longType = longExpr.getInferredJavaType().getJavaTypeInstance();
        Contract.check(!longType.getRawName().equals("java.lang.Object")
                        && !longType.getRawName().equals("java.lang.String"),
                "primitive descriptor is not flattened to Object or String");

        // Type remains attached to the production expression after clone and rewriter passes.
        Expression clone = longExpr.deepClone(new CloneHelper());
        Contract.check(clone.getInferredJavaType().getJavaTypeInstance().equals(RawJavaType.LONG),
                "clone retains the descriptor-derived long type");
        List<DynamicConstExpression> afterPass =
                CondyHarness.collectAfterRewriterPass(CondyHarness.method(types, "longValue"));
        Contract.check(afterPass.size() == 1
                        && afterPass.get(0).getInferredJavaType().getJavaTypeInstance().equals(RawJavaType.LONG),
                "type survives local variable propagation passes");

        DynamicConstExpression arrayExpr =
                CondyHarness.singleReturnSymbol(CondyHarness.method(types, "intArray"));
        Contract.check(arrayExpr.getInferredJavaType().getJavaTypeInstance().getNumArrayDimensions() == 1,
                "array descriptor keeps array dimensionality");
    }

    private static void assertTyped(ClassFile cf, String methodName, String expectedRawName,
                                    int expectedDims, boolean array) {
        DynamicConstExpression expression =
                CondyHarness.singleReturnSymbol(CondyHarness.method(cf, methodName));
        JavaTypeInstance type = expression.getInferredJavaType().getJavaTypeInstance();
        Contract.check(type.getRawName().equals(expectedRawName),
                methodName + " keeps descriptor type " + expectedRawName + " but was " + type.getRawName());
        Contract.check(type.getNumArrayDimensions() == expectedDims,
                methodName + " has expected array dimensionality");
        Contract.check(expression.getSymbol().getJavaType().equals(type),
                "symbol type and production expression type agree");
        if (!array) {
            Contract.check(type instanceof RawJavaType, methodName + " stays a primitive type");
        }
    }

    /*
     * Consumers: fixed and varargs bootstrap arguments, StringConcatFactory rewrite gating, the
     * ordinary lambda control, and parity between Main and CfrDriver output.
     */
    public static void consumers(Path inputs) {
        checkBootstrapArguments(inputs);
        checkStringConcat(inputs);
        checkLambdaControl(inputs);
        checkKnownReductionFallback(inputs);
        checkEntryPointsAndDescription(inputs);
    }

    private static void checkBootstrapArguments(Path inputs) {
        ClassFile args = CondyHarness.loadAnalyzed(inputs.resolve("CondyArgs.class"));
        DynamicConstantRegistry registry = args.getDynamicConstantRegistry();

        DynamicConstantSymbol fixed = findSymbol(registry, "fixedConstant");
        DynamicConstantSymbol vararg = findSymbol(registry, "varargConstant");
        DynamicConstantSymbol stringArg = findSymbol(registry, "textCondy");
        DynamicConstantSymbol longArg = findSymbol(registry, "longCondy");

        // Fixed argument path: an ordinary literal stays literal, the condy stays symbolic.
        List<DynamicConstantRegistry.Argument> fixedArgs = registry.getStaticArguments(fixed);
        Contract.check(fixedArgs.size() == 2, "fixed constant has two static arguments");
        Contract.check(!fixedArgs.get(0).isNestedDynamicConstant(), "fixed arg 0 is a plain integer literal");
        Contract.check(fixedArgs.get(1).isNestedDynamicConstant()
                        && fixedArgs.get(1).getNestedSymbol() == stringArg,
                "fixed arg 1 keeps the string condy symbol");

        // Varargs path: order preserved and both condy symbols retained positionally.
        List<DynamicConstantRegistry.Argument> varargs = registry.getStaticArguments(vararg);
        Contract.check(varargs.size() == 3, "vararg constant has three static arguments");
        Contract.check(!varargs.get(0).isNestedDynamicConstant(), "vararg arg 0 is the plain integer");
        Contract.check(varargs.get(1).getNestedSymbol() == stringArg, "vararg arg 1 keeps the string condy");
        Contract.check(varargs.get(2).getNestedSymbol() == longArg, "vararg arg 2 keeps the long condy");

        // The production expressions read via ldc remain typed symbols.
        Contract.check(CondyHarness.singleReturnSymbol(CondyHarness.method(args, "fixedConstant"))
                        .getSymbol() == fixed,
                "fixed constant ldc keeps its symbol in production");
        Contract.check(CondyHarness.singleReturnSymbol(CondyHarness.method(args, "varargConstant"))
                        .getSymbol() == vararg,
                "vararg constant ldc keeps its symbol in production");
    }

    private static void checkStringConcat(Path inputs) {
        ClassFile concat = CondyHarness.loadAnalyzed(inputs.resolve("CondyConcat.class"));
        String driverText = CondyHarness.decompileWithDriver(inputs.resolve("CondyConcat.class"));

        // Known recipe with real arguments keeps the existing sugar behaviour.
        Method known = CondyHarness.method(concat, "knownConcat");
        Contract.check(CondyHarness.collect(known).isEmpty(),
                "fully known StringConcatFactory recipe is still sugar rewritten");
        Contract.check(driverText.contains("\"\" + 5") || driverText.contains("5 + \"\""),
                "known concatenation renders as ordinary string concatenation");

        // Condy operand: the invocation and real argument order are retained, not folded.
        String operandSymbol = findSymbol(concat.getDynamicConstantRegistry(), "concatLong").referenceText();
        Contract.check(driverText.contains("makeConcatWithConstants"),
                "unknown concatenation keeps the StringConcatFactory invocation");
        Contract.check(driverText.contains(operandSymbol), "condy operand stays a symbol, not string content");
        // The symbol's printed text must never appear inside a Java string literal.
        Contract.check(!driverText.contains("\"" + operandSymbol + "\"")
                        && !driverText.contains("\"" + operandSymbol),
                "symbol printed text is not turned into string literal content");

        // Condy recipe constant: recipe not statically known, call retained with the symbol.
        String recipeSymbol = findSymbol(concat.getDynamicConstantRegistry(), "recipeText").referenceText();
        Contract.check(driverText.contains(recipeSymbol), "condy recipe constant stays symbolic");
    }

    private static void checkLambdaControl(Path inputs) {
        ClassFile lambda = CondyHarness.loadAnalyzed(inputs.resolve("LambdaControl.class"));
        Contract.check(!lambda.getConstantPool().isDynamicConstants(),
                "ordinary lambda class has no dynamic constants");
        Contract.check(lambda.getDynamicConstantRegistry().getSymbolsInIndexOrder().isEmpty(),
                "lambda control class builds an empty condy registry");
        String text = CondyHarness.decompileWithDriver(inputs.resolve("LambdaControl.class"));
        Contract.check(text.contains("lambda-control"), "ordinary lambda keeps its sugared body");
        Contract.check(!text.contains("/* condy */"), "lambda output contains no condy symbols");
        Contract.check(!text.contains("Dynamic constants (pseudocode"),
                "lambda output contains no condy description block");
    }

    private static void checkKnownReductionFallback(Path inputs) {
        // A ConstantBootstraps shape the legacy reduction cannot model must degrade to a typed
        // symbol instead of throwing or inventing a value.  The class is still benign and valid.
        ClassFile known = CondyHarness.loadAnalyzed(inputs.resolve("CondyKnown.class"));
        Method intClass = CondyHarness.method(known, "intClass");
        DynamicConstExpression symbol = CondyHarness.singleReturnSymbol(intClass);
        Contract.check(symbol.getSymbol().getName().equals("intClass"),
                "unresolvable known-bootstrap condy still carries its own symbol");
        Contract.check(symbol.getInferredJavaType().getJavaTypeInstance().getRawName()
                        .equals("java.lang.Class"),
                "unresolvable condy keeps its Class descriptor type");
        String text = CondyHarness.decompileWithDriver(inputs.resolve("CondyKnown.class"));
        Contract.check(text.contains("CondyKnown#"),
                "unresolvable condy renders as a symbol through the driver");
        Contract.check(!text.contains("Exception decompiling"),
                "unknown condy never produces a decompilation exception");
    }

    private static void checkEntryPointsAndDescription(Path inputs) {        Path sample = inputs.resolve("CondySample.class");
        String mainText = CondyHarness.decompileWithMain(sample);
        String driverText = CondyHarness.decompileWithDriver(sample);

        for (String text : new String[]{mainText, driverText}) {
            Contract.check(text.contains("/* condy */ CondySample#"),
                    "every unresolved usage shows an explicit condy symbol reference");
            Contract.check(text.contains("Dynamic constants (pseudocode"),
                    "class level condy description is emitted");
            Contract.check(text.contains("bootstrap handle: kind=6 (INVOKE_STATIC)"),
                    "description lists bootstrap handle kind, owner, member and descriptor");
            Contract.check(text.contains("condy CondySample#"),
                    "nested condy arguments cross reference the symbol in the description");
            Contract.check(!text.contains("static {") && !text.contains("static{"),
                    "no static initializer that would resolve constants is generated");
        }
        Contract.check(mainText.contains("CondySample#18") && driverText.contains("CondySample#18"),
                "usage and description locate each other by raw index through both entry points");
        Contract.check(mainText.contains("CondySample#22") && driverText.contains("CondySample#22"),
                "both symbols are reachable through Main and CfrDriver");
    }

    private static DynamicConstantSymbol findSymbol(DynamicConstantRegistry registry, String name) {
        for (DynamicConstantSymbol symbol : registry.getSymbolsInIndexOrder()) {
            if (symbol.getName().equals(name)) return symbol;
        }
        throw new IllegalStateException("No dynamic constant named " + name);
    }
}
