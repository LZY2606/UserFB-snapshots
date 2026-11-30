import org.benf.cfr.reader.api.CfrDriver;
import org.benf.cfr.reader.api.OutputSinkFactory;
import org.benf.cfr.reader.api.SinkReturns;
import org.benf.cfr.reader.bytecode.analysis.opgraph.Op04StructuredStatement;
import org.benf.cfr.reader.bytecode.analysis.opgraph.op4rewriters.util.MiscStatementTools;
import org.benf.cfr.reader.bytecode.analysis.parse.Expression;
import org.benf.cfr.reader.bytecode.analysis.parse.expression.DynamicConstExpression;
import org.benf.cfr.reader.bytecode.analysis.parse.rewriters.AbstractExpressionRewriter;
import org.benf.cfr.reader.bytecode.analysis.parse.rewriters.ExpressionRewriterFlags;
import org.benf.cfr.reader.bytecode.analysis.parse.utils.SSAIdentifiers;
import org.benf.cfr.reader.bytecode.analysis.structured.StructuredStatement;
import org.benf.cfr.reader.bytecode.analysis.structured.statement.StructuredReturn;
import org.benf.cfr.reader.entities.ClassFile;
import org.benf.cfr.reader.entities.Method;
import org.benf.cfr.reader.state.ClassFileSourceImpl;
import org.benf.cfr.reader.state.DCCommonState;
import org.benf.cfr.reader.state.TypeUsageCollectingDumper;
import org.benf.cfr.reader.util.bytestream.BaseByteData;
import org.benf.cfr.reader.util.getopt.Options;
import org.benf.cfr.reader.util.getopt.OptionsImpl;

import java.io.ByteArrayOutputStream;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collection;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Test support for the typed condy contract.  Only the Java standard library and CFR production
 * entry points are used.  Target classes are parsed through {@link DCCommonState} exactly as the
 * decompiler does; no target class is defined or loaded by a class loader and no bootstrap runs.
 */
final class CondyHarness {

    private CondyHarness() {
    }

    static ClassFile loadAnalyzed(Path classFile) {
        try {
            Options options = OptionsImpl.getFactory().create(new HashMap<String, String>());
            DCCommonState state = new DCCommonState(options, new ClassFileSourceImpl(options));
            // Build the ClassFile from the on-disk bytes exactly as the production loader does.  The
            // target class itself is never defined in a class loader and its bootstraps never run.
            byte[] bytes = Files.readAllBytes(classFile);
            ClassFile cf = new ClassFile(new BaseByteData(bytes), classFile.toString(), state);
            state.configureWith(cf);
            cf.analyseTop(state, new TypeUsageCollectingDumper(options, cf));
            return cf;
        } catch (Exception e) {
            throw new IllegalStateException("Could not analyze " + classFile, e);
        }
    }

    static Method method(ClassFile cf, String name) {
        for (Method method : cf.getMethods()) {
            if (method.getName().equals(name)) return method;
        }
        throw new IllegalStateException("No method " + name + " in " + cf.getClassType());
    }

    /**
     * Collect every typed condy symbol expression retained in a fully analyzed method.  The
     * collector is a normal production expression rewriter, so it exercises the same traversal
     * used by local variable propagation and the final output passes.
     */
    static List<DynamicConstExpression> collect(Method method) {
        final List<DynamicConstExpression> found = new ArrayList<DynamicConstExpression>();
        Op04StructuredStatement root = method.getAnalysis();
        List<StructuredStatement> statements = MiscStatementTools.linearise(root);
        AbstractExpressionRewriter collector = new AbstractExpressionRewriter() {
            @Override
            public Expression rewriteExpression(Expression expression, SSAIdentifiers ssaIdentifiers,
                                               org.benf.cfr.reader.bytecode.analysis.parse.StatementContainer statementContainer,
                                               ExpressionRewriterFlags flags) {
                if (expression instanceof DynamicConstExpression) {
                    found.add((DynamicConstExpression) expression);
                }
                return super.rewriteExpression(expression, ssaIdentifiers, statementContainer, flags);
            }
        };
        for (StructuredStatement statement : statements) {
            statement.rewriteExpressions(collector);
        }
        return found;
    }

    static DynamicConstExpression singleReturnSymbol(Method method) {
        List<DynamicConstExpression> symbols = collect(method);
        if (symbols.size() != 1) {
            throw new IllegalStateException("Expected one condy symbol in " + method.getName() + ", got " + symbols.size());
        }
        return symbols.get(0);
    }

    /**
     * Re-run a production rewriter over the method and confirm the symbol nodes survive with
     * identity and type intact, modelling the local-variable propagation / output pipeline.
     */
    static List<DynamicConstExpression> collectAfterRewriterPass(Method method) {
        Op04StructuredStatement root = method.getAnalysis();
        final List<DynamicConstExpression> found = new ArrayList<DynamicConstExpression>();
        List<StructuredStatement> statements = MiscStatementTools.linearise(root);
        AbstractExpressionRewriter pass = new AbstractExpressionRewriter() {
            @Override
            public Expression rewriteExpression(Expression expression, SSAIdentifiers ssaIdentifiers,
                                               org.benf.cfr.reader.bytecode.analysis.parse.StatementContainer statementContainer,
                                               ExpressionRewriterFlags flags) {
                Expression rewritten = super.rewriteExpression(expression, ssaIdentifiers, statementContainer, flags);
                if (rewritten instanceof DynamicConstExpression) {
                    found.add((DynamicConstExpression) rewritten);
                }
                return rewritten;
            }
        };
        for (StructuredStatement statement : statements) {
            statement.rewriteExpressions(pass);
        }
        return found;
    }

    static String decompileWithDriver(Path classFile) {
        final List<String> javaOutput = new ArrayList<String>();
        OutputSinkFactory sinkFactory = new OutputSinkFactory() {
            @Override
            public List<SinkClass> getSupportedSinks(SinkType sinkType, Collection<SinkClass> available) {
                if (sinkType == SinkType.JAVA) {
                    return Arrays.asList(SinkClass.DECOMPILED, SinkClass.STRING);
                }
                return Collections.singletonList(SinkClass.STRING);
            }

            @Override
            @SuppressWarnings("unchecked")
            public <T> Sink<T> getSink(final SinkType sinkType, SinkClass sinkClass) {
                if (sinkType == SinkType.JAVA && sinkClass == SinkClass.DECOMPILED) {
                    OutputSinkFactory.Sink<SinkReturns.Decompiled> sink = new OutputSinkFactory.Sink<SinkReturns.Decompiled>() {
                        @Override
                        public void write(SinkReturns.Decompiled decompiled) {
                            javaOutput.add(decompiled.getJava());
                        }
                    };
                    return (Sink<T>) sink;
                }
                OutputSinkFactory.Sink<String> stringSink = new OutputSinkFactory.Sink<String>() {
                    @Override
                    public void write(String s) {
                        if (sinkType == SinkType.JAVA) javaOutput.add(s);
                    }
                };
                return (Sink<T>) stringSink;
            }
        };
        CfrDriver driver = new CfrDriver.Builder().withOutputSink(sinkFactory).build();
        driver.analyse(Collections.singletonList(classFile.toString()));
        StringBuilder sb = new StringBuilder();
        for (String chunk : javaOutput) sb.append(chunk);
        return sb.toString();
    }

    static String decompileWithMain(Path classFile) {
        PrintStream original = System.out;
        ByteArrayOutputStream captured = new ByteArrayOutputStream();
        try {
            System.setOut(new PrintStream(captured, true, "UTF-8"));
            org.benf.cfr.reader.Main.main(new String[]{classFile.toString(), "--silent", "true"});
        } catch (Exception e) {
            throw new IllegalStateException("Main failed for " + classFile, e);
        } finally {
            System.setOut(original);
        }
        return new String(captured.toByteArray(), StandardCharsets.UTF_8);
    }

    static boolean isReturningSymbol(Method method) {
        Op04StructuredStatement root = method.getAnalysis();
        List<StructuredStatement> statements = MiscStatementTools.linearise(root);
        for (StructuredStatement statement : statements) {
            if (statement instanceof StructuredReturn) {
                Expression value = ((StructuredReturn) statement).getValue();
                if (value instanceof DynamicConstExpression) return true;
            }
        }
        return false;
    }
}
